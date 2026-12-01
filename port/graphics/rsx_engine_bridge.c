/* Port-local diagnostic copy of SDK rsx_draw_engine.c. SDK remains unchanged. */
/*
 * ps3recomp - platform-neutral RSX draw engine (see rsx_draw_engine.h)
 *
 * The orchestration carried across from libs/video/rsx_live_draw.c, the
 * NV4097 -> D3D12 engine a title has shipped on. Line numbers in the comments
 * below are that file's, so the two can be read side by side; the file itself
 * is vendored and stays exactly as it is.
 *
 * What is deliberately left out, because it is not renderer behaviour a title
 * needs: the shader disk cache, movie mode and its compositor, the a010
 * probe, and every YZ_PERF_PROFILE block.
 */
#include "rsx_draw_engine.h"

#include "rsx_fp_decompiler.h"
#include "rsx_primitives.h"
#include "rsx_restart_cuts.h"
#include "rsx_vertex_formats.h"
#include "rsx_vp_decompiler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ps3emu/log_first.h"

/* Guest memory and the RSX offset resolvers, declared the way every backend
 * that reads guest data declares them (rsx_vertex_fetch.h). */
extern u8* vm_base;
u32 cellGcmResolveLocated(int local, u32 offset);
/* cellGcmSys.c: the display buffers registered before the engine came up. */
void cellGcm_replay_display_buffers_to_engine(void);
/* Non-zero only when the offset's page is in the IO table, so a caller can
 * tell IO-mapped main memory from "assume VRAM". */
u32 cellGcmResolveIO(u32 offset);
/* The guest VM's OOB guard: the size a host backed, or 0 for "the whole 32-bit
 * space is backed and no check is needed" (runtime/memory/vm.h). */
extern u32 ppu_vm_size;

/* ------------------------------------------------------------------------- */

#define ENG_MAX_SURFACES   64
#define ENG_SURFACE_VARIANTS 2   /* colour targets kept per guest address */
#define ENG_MAX_ZDEPTHS    64
#define ENG_MAX_TEXTURES   RSX_DRAW_ENGINE_TEXTURE_CACHE
#define ENG_MAX_VTEXTURES  64
#define ENG_MAX_PIPELINES  8192
#define ENG_MAX_BATCHES    256
#define ENG_VERT_STRIDE    (RSX_DSP_NUM_VERTEX_ATTR * 16u)
#define ENG_INVALID        0xFFFFFFFFu
/* Guest textures larger than this are a misdecoded register, not an image;
 * rsx_live_draw.c rejects the same 4096 bound (2033). */
#define ENG_MAX_TEX_DIM    4096u
/* A surface declaration beyond this is a guest pointer read as clip
 * dimensions. rsx_live_draw.c's surface-guard (2625) preserves the existing
 * target rather than destroying a live one. */
#define ENG_MAX_SURFACE_DIM 8192u

#define ENG_VP_CB_BYTES    ((RSX_DSP_NUM_CONSTANTS + 2) * 16u)
#define ENG_FP_MAX_BYTES   0x10000u

#define M_ALPHA_TEST_ENABLE   0x0304
#define M_ALPHA_FUNC          0x0308
#define M_ALPHA_REF           0x030C
#define M_BLEND_ENABLE        0x0310
#define M_BLEND_SFACTOR       0x0314
#define M_BLEND_DFACTOR       0x0318
#define M_BLEND_EQUATION      0x0320
#define M_COLOR_MASK          0x0324
#define M_STENCIL_TEST_ENABLE 0x0328
#define M_STENCIL_MASK        0x032C
#define M_STENCIL_FUNC        0x0330
#define M_STENCIL_FUNC_REF    0x0334
#define M_STENCIL_FUNC_MASK   0x0338
#define M_STENCIL_OP_FAIL     0x033C
#define M_STENCIL_OP_ZFAIL    0x0340
#define M_STENCIL_OP_ZPASS    0x0344
#define M_TWO_SIDED_STENCIL   0x0348
#define M_BACK_STENCIL_FUNC   0x0350
#define M_BACK_STENCIL_OP_FAIL  0x035C
#define M_BACK_STENCIL_OP_ZFAIL 0x0360
#define M_BACK_STENCIL_OP_ZPASS 0x0364
#define M_DEPTH_BOUNDS_ENABLE 0x0380
#define M_DEPTH_BOUNDS_MIN    0x0384
#define M_DEPTH_BOUNDS_MAX    0x0388
#define M_SCISSOR_HORIZONTAL  0x08C0
#define M_SCISSOR_VERTICAL    0x08C4
#define M_DEPTH_FUNC          0x0A6C
#define M_DEPTH_WRITE         0x0A70
#define M_DEPTH_TEST_ENABLE   0x0A74
#define M_ZSTENCIL_CLEAR      0x1D8C

/* ---- module state -------------------------------------------------------- */

typedef struct {
    u32 location, offset;
    u32 w, h;
    u32 pitch;              /* guest bytes per row, from SET_SURFACE_PITCH */
    rsx_be_format fmt;
    u32 handle;
    u32 feedback;          /* last immutable own-target copy, engine-owned */
    u64 color_serial;       /* g.write_serial of the last colour write, or 0 */
    int guest_dirty;        /* rendered since guest memory last got a copy   */
} eng_surface;

typedef struct {
    u32 location, offset;
    u32 w, h;
    u32 handle;
    u32 snapshot;          /* sampleable copy, or 0                        */
    int cleared;
    int had_write;
    int snapshot_valid;
    u32 snapshot_w, snapshot_h; /* the region the snapshot holds */
    u64 depth_serial;      /* g.write_serial of the last depth write or clear */
    int guest_dirty;       /* written since guest memory last got a copy     */
    u32 zfmt, pitch;       /* SURFACE_FORMAT depth field and zeta pitch then */
    u32 used_w, used_h;    /* the clip that write went through              */
} eng_zdepth;

typedef struct {
    u32 location, offset, format, width, height, pitch, remap, cubemap;
    u32 handle;
    u64 content_hash;
    u64 sparse_hash;            /* eng_texture_sparse_hash, the per-frame check */
    u32 last_full_frame;        /* g.frames of the last full content hash */
    u32 last_hash_frame;
    u64 last_use_serial;
    u32 depth;                  /* slices of a 3D texture, else 1 */
} eng_texture;

typedef struct {
    u64 key;
    u32 handle;
    u8 fixed;
    u16 tex_used;           /* units the pixel program samples */
    u64 fp_hash;            /* eng_fp_debug_hash of the guest fragment program */
    u64 vp_hash;            /* the guest vertex program's, as in the dump; 0 = none */
    u16 native;             /* 1 + its kEngNativePrograms index, 0 = by translation */
    u16 native_vs;          /* 1 + its kEngNativeVertexPrograms index, 0 = by translation */
} eng_pipeline;

typedef struct { u32 first, count; } eng_batch;

typedef struct {
    u32 location, offset, pitch, width, height;
    int valid;
} eng_display_buffer;

static struct {
    const rsx_draw_backend* be;
    int ready;
    int default_on;
    u32 width, height;

    rsx_dispatch rsx;

    eng_surface surfaces[ENG_MAX_SURFACES];
    u32 n_surfaces;
    eng_zdepth zdepths[ENG_MAX_ZDEPTHS];
    u32 n_zdepths;
    eng_texture textures[ENG_MAX_TEXTURES];
    u32 n_textures;
    eng_pipeline pipelines[ENG_MAX_PIPELINES];
    u32 n_pipelines;
    eng_display_buffer display_buffers[8];

    u32 frames;
    u64 texture_use_serial;
    u32 guest_draws;
    u32 last_guest_draws;
    u32 last_present_surface;
    u32 last_flip_buffer;
    u64 write_serial;       /* orders colour and depth writes to one address */

    /* staging: decoded texture levels, the constant blocks, the index list */
    u8* tex_staging;
    u32 tex_staging_cap;
    u8* vp_cb;
    u8* fp_cb;
    u32 fp_cb_cap;
    u32* indices;
    u32 index_cap;

    rsx_fp_constant_block fp_constants;
} g;

/* The decompilers' HLSL. The VP decompiler builds bodies up to 192 KB. */
static char s_vs_hlsl[256 * 1024];
static char s_ps_hlsl[256 * 1024];

/* The draw accumulator: one BEGIN_END group's batches, references and cuts. */
static struct {
    eng_batch arr[ENG_MAX_BATCHES];
    u32 n_arr;
    eng_batch idx[ENG_MAX_BATCHES];
    u32 n_idx;
    u32 n_packets;

    rsx_vertex_ref* refs;
    u32 n_refs, cap_refs, n_source_refs;
    int refs_remapped;
    rsx_vertex_remap ref_remap;

    u32* cuts;
    u32 n_cuts, cap_cuts;

    u8* verts;
    u64 verts_cap;
    u32 n_verts;

    /* Canonical ATTR0..15 float4 snapshots for register-based vertices.
     * Bounded separately from compact GPU staging; never fetch stale arrays. */
    float (*immediate)[RSX_DSP_NUM_VERTEX_ATTR][4];
    u32 n_immediate, cap_immediate;

    rsx_vertex_layout_plan layout;
    rsx_vertex_fetch_plan fetch_plan;
    int fetch_ok;

    /* INLINE_ARRAY stream for this group, when the vertices came down the
     * FIFO rather than from a vertex array. */
    const u8* inl;
    u32 inl_bytes;
    u32 inline_dropped_at_begin;
} dc;

/* ---- guest memory -------------------------------------------------------- */

/* rsx_dsp_* locations are RSX_LOCATION_LOCAL = 0 / _MAIN = 1;
 * cellGcmResolveLocated's argument is the opposite sense (1 = local), and
 * getting that backwards resolves every VRAM object through the IO table. */
static rsx_vertex_guest_ptr_fn s_guest_reader;
static void* s_guest_user;

void rsx_draw_engine_set_guest_memory(rsx_vertex_guest_ptr_fn reader, void* user)
{
    s_guest_reader = reader;
    s_guest_user = user;
}

static const u8* eng_guest_ptr(void* user, u32 location, u32 offset,
                               u32 min_bytes)
{
    (void)user;
    if (!min_bytes || min_bytes > (256u << 20)) return NULL;
    if (s_guest_reader) return s_guest_reader(s_guest_user, location, offset, min_bytes);
    if (!vm_base) return NULL;
    const u32 ea = cellGcmResolveLocated(location == RSX_LOCATION_LOCAL, offset);
    if (!ea) return NULL;
    if (ppu_vm_size && (u64)ea + min_bytes > ppu_vm_size) return NULL;
    return vm_base + ea;
}

static u64 eng_fnv1a(const void* data, u32 n, u64 hash)
{
    const u8* p = (const u8*)data;
    for (u32 i = 0; i < n; i++) { hash ^= p[i]; hash *= 1099511628211ull; }
    return hash;
}

/* The same role for long inputs, eight bytes a step: a vertex program is
 * up to 8 KB and was hashed byte by byte for every draw (~800 a frame in
 * combat). Only an in-memory pipeline identity, never stored. */
static u64 eng_hash_words(const void* data, u32 n, u64 hash)
{
    const u8* p = (const u8*)data;
    for (; n >= 8; n -= 8, p += 8) {
        u64 w;
        memcpy(&w, p, 8);
        hash = (hash ^ w) * 0x9E3779B97F4A7C15ull;
        hash ^= hash >> 29;
    }
    return eng_fnv1a(p, n, hash);
}

/* ---- render state -------------------------------------------------------- */

void rsx_draw_engine_decode_render_state(const rsx_dispatch* rsx,
                                         rsx_be_render_state* rs)
{
    memset(rs, 0, sizeof(*rs));
    rs->alpha_test_enable = rsx_dsp_reg(rsx, M_ALPHA_TEST_ENABLE) & 1;
    rs->alpha_func   = rsx_dsp_reg(rsx, M_ALPHA_FUNC);
    rs->alpha_ref_raw = rsx_dsp_reg(rsx, M_ALPHA_REF);
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(rsx, &sf);
    rs->alpha_ref_format = sf.color_format;
    rs->rt_fp16 = sf.color_format == RSX_SURFACE_FMT_F_W16Z16Y16X16;
    rs->blend_enable = rsx_dsp_reg(rsx, M_BLEND_ENABLE) & 1;
    const u32 sfac = rsx_dsp_reg(rsx, M_BLEND_SFACTOR);
    const u32 dfac = rsx_dsp_reg(rsx, M_BLEND_DFACTOR);
    const u32 eq   = rsx_dsp_reg(rsx, M_BLEND_EQUATION);
    rs->sf_rgb = sfac & 0xFFFF; rs->sf_a = sfac >> 16;
    rs->df_rgb = dfac & 0xFFFF; rs->df_a = dfac >> 16;
    rs->eq_rgb = eq & 0xFFFF;   rs->eq_a = eq >> 16;
    rs->depth_test  = rsx_dsp_reg(rsx, M_DEPTH_TEST_ENABLE) & 1;
    rs->depth_write = rsx_dsp_reg(rsx, M_DEPTH_WRITE) & 1;
    rs->depth_func  = rsx_dsp_reg(rsx, M_DEPTH_FUNC);
    rs->cull_enable = rsx_dsp_reg(rsx, 0x183C) & 1;
    rs->cull_face   = rsx_dsp_reg(rsx, 0x1830);
    rs->front_face  = rsx_dsp_reg(rsx, 0x1834);
    /* The RAW register: a game-written 0 is a real "write no colour channel"
     * (a depth-prime pass), and rsx_dispatch_init seeds the nv40 reset value
     * so never-written reads as all-on. */
    rs->color_mask  = rsx_dsp_reg(rsx, M_COLOR_MASK);
    rs->color_mask_mrt = rsx_dsp_reg(rsx, 0x0370) & 0xFFF0u;
    rs->blend_mrt      = rsx_dsp_reg(rsx, 0x036C) & 0xEu;
    rs->stencil_enable    = rsx_dsp_reg(rsx, M_STENCIL_TEST_ENABLE) & 1;
    rs->stencil_two_sided = rsx_dsp_reg(rsx, M_TWO_SIDED_STENCIL) & 1;
    rs->s_func       = rsx_dsp_reg(rsx, M_STENCIL_FUNC);
    rs->s_func_mask  = rsx_dsp_reg(rsx, M_STENCIL_FUNC_MASK) & 0xFF;
    rs->s_write_mask = rsx_dsp_reg(rsx, M_STENCIL_MASK) & 0xFF;
    rs->s_fail       = rsx_dsp_reg(rsx, M_STENCIL_OP_FAIL);
    rs->s_zfail      = rsx_dsp_reg(rsx, M_STENCIL_OP_ZFAIL);
    rs->s_zpass      = rsx_dsp_reg(rsx, M_STENCIL_OP_ZPASS);
    rs->bs_func      = rsx_dsp_reg(rsx, M_BACK_STENCIL_FUNC);
    rs->bs_fail      = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_FAIL);
    rs->bs_zfail     = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_ZFAIL);
    rs->bs_zpass     = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_ZPASS);
    rs->depth_bounds_test = rsx_dsp_reg(rsx, M_DEPTH_BOUNDS_ENABLE) & 1;
}

u64 rsx_draw_engine_hash_render_state(const rsx_be_render_state* rs, u64 hash)
{
#define ENG_HASH_FIELD(name) hash = eng_fnv1a(&rs->name, sizeof(rs->name), hash)
    /* The alpha REFERENCE is deliberately absent: it lives in the fragment
     * constant block, so a title animating a fade must not compile a new
     * pipeline per frame. Enable and compare mode still select a variant.
     * Every field is listed by name so struct padding can never be identity
     * (rsx_live_draw.c:3151-3185). */
    ENG_HASH_FIELD(alpha_test_enable);
    ENG_HASH_FIELD(alpha_func);
    ENG_HASH_FIELD(blend_enable);
    ENG_HASH_FIELD(sf_rgb);
    ENG_HASH_FIELD(df_rgb);
    ENG_HASH_FIELD(sf_a);
    ENG_HASH_FIELD(df_a);
    ENG_HASH_FIELD(eq_rgb);
    ENG_HASH_FIELD(eq_a);
    ENG_HASH_FIELD(depth_test);
    ENG_HASH_FIELD(depth_write);
    ENG_HASH_FIELD(depth_func);
    ENG_HASH_FIELD(cull_enable);
    ENG_HASH_FIELD(cull_face);
    ENG_HASH_FIELD(front_face);
    ENG_HASH_FIELD(color_mask);
    ENG_HASH_FIELD(color_mask_mrt);
    ENG_HASH_FIELD(blend_mrt);
    ENG_HASH_FIELD(rt_fp16);
    ENG_HASH_FIELD(stencil_enable);
    ENG_HASH_FIELD(stencil_two_sided);
    ENG_HASH_FIELD(s_func);
    ENG_HASH_FIELD(s_func_mask);
    ENG_HASH_FIELD(s_write_mask);
    ENG_HASH_FIELD(s_fail);
    ENG_HASH_FIELD(s_zfail);
    ENG_HASH_FIELD(s_zpass);
    ENG_HASH_FIELD(bs_func);
    ENG_HASH_FIELD(bs_fail);
    ENG_HASH_FIELD(bs_zfail);
    ENG_HASH_FIELD(bs_zpass);
    ENG_HASH_FIELD(depth_bounds_test);
#undef ENG_HASH_FIELD
    return hash;
}

/* ---- topology expansion -------------------------------------------------- */

/* Every expansion is bounded by the restart cuts, so a strip that the guest
 * broke with the sentinel index gets no connecting triangle across the break.
 * Missing that decode is what upstream's aa7fb63 records as "the exploded
 * spiky mesh that occluded the scene". */
u32 rsx_draw_engine_topology_index_count(u32 primitive, u32 source_refs,
                                         const u32* cuts, u32 cut_count)
{
    const u32 segments = cut_count + 1;
    switch (primitive) {
    case RSX_PRIMITIVE_TRIANGLES:
        return source_refs - source_refs % 3u;
    case RSX_PRIMITIVE_TRIANGLE_STRIP:
    case RSX_PRIMITIVE_TRIANGLE_FAN:
    case RSX_PRIMITIVE_POLYGON: {
        u32 total = 0;
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            (void)begin;
            if (count >= 3) total += (count - 2) * 3;
        }
        return total;
    }
    case RSX_PRIMITIVE_QUAD_STRIP: {
        /* Two vertices per quad after the first pair, so a segment of n
         * carries (n - 2) / 2 quads and an odd trailing vertex is dropped. */
        u32 total = 0;
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            (void)begin;
            if (count >= 4) total += ((count - 2u) / 2u) * 6u;
        }
        return total;
    }
    case RSX_PRIMITIVE_QUADS:
        return (source_refs / 4u) * 6u;
    default:
        return 0;
    }
}

static u32 eng_topology_vertex(const u32* occurrence_to_unique, u32 occurrence)
{
    return occurrence_to_unique ? occurrence_to_unique[occurrence] : occurrence;
}

void rsx_draw_engine_write_topology_indices(u32 primitive, u32 source_refs,
                                            const u32* cuts, u32 cut_count,
                                            const u32* occurrence_to_unique,
                                            u32* indices)
{
    u32 write = 0;
    const u32 segments = cut_count + 1;
    switch (primitive) {
    case RSX_PRIMITIVE_TRIANGLES: {
        const u32 count = source_refs - source_refs % 3u;
        for (u32 o = 0; o < count; o++)
            indices[write++] = eng_topology_vertex(occurrence_to_unique, o);
        break;
    }
    case RSX_PRIMITIVE_TRIANGLE_STRIP:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 3) continue;
            /* Odd triangles swap their first two vertices, so the whole strip
             * keeps one winding. */
            for (u32 i = 0; i + 2 < count; i++) {
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + (i & 1u));
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + 1u - (i & 1u));
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + 2u);
            }
        }
        break;
    /* A polygon is a convex fan around its own first vertex, which is what
     * both of this tree's other renderers make of one. */
    case RSX_PRIMITIVE_TRIANGLE_FAN:
    case RSX_PRIMITIVE_POLYGON:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 3) continue;
            for (u32 i = 1; i + 1 < count; i++) {
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + i);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + i + 1u);
            }
        }
        break;
    case RSX_PRIMITIVE_QUAD_STRIP:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 4) continue;
            /* Every quad is split along the diagonal between the two pairs,
             * so each one keeps the strip's winding without alternating the
             * way a triangle strip has to; a cut simply starts the pairing
             * again from the segment's own first vertex. This is the
             * expansion the vtable path's emit_vertices performs. */
            for (u32 q = 0; q + 3 < count; q += 2) {
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 1u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 2u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 1u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 3u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 2u);
            }
        }
        break;
    case RSX_PRIMITIVE_QUADS:
        for (u32 q = 0; q < source_refs / 4u; q++) {
            const u32 base = q * 4u;
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 1u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 2u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 2u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 3u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base);
        }
        break;
    default:
        break;
    }
}

/* Does this primitive become an indexed triangle list, and is the index buffer
 * needed at all? rsx_vertex_topology_plan answers that for the reference
 * engine, whose own expansion stops at quads. Quad strips and polygons are
 * this engine's, so their two cases are decided here rather than in the
 * shared helper, which the vendored rsx_live_draw.c also calls. */
static int eng_topology_rebuild(u32 primitive, int refs_remapped, int* indexed)
{
    if (primitive == RSX_PRIMITIVE_QUAD_STRIP ||
        primitive == RSX_PRIMITIVE_POLYGON) {
        (void)refs_remapped;
        *indexed = 1;
        return 1;
    }
    return rsx_vertex_topology_plan(primitive, refs_remapped, indexed);
}

/* ---- surfaces ------------------------------------------------------------ */

static rsx_be_format eng_surface_format(u32 color_format)
{
    switch (color_format & 0x1Fu) {
    case RSX_SURFACE_FMT_F_W16Z16Y16X16: return RSX_BE_FMT_R16G16B16A16F;
    case 0x0C: return RSX_BE_FMT_R32G32B32A32F;
    case 0x0D: return RSX_BE_FMT_R32F;
    default:   return RSX_BE_FMT_R8G8B8A8;
    }
}

/* Decode the guest's own bytes behind a colour surface into host R,G,B,A rows
 * so a freshly created target starts with what the title CPU-initialised it
 * to. Returns the staging pointer, or NULL when the bytes are unreadable or
 * the format is not one the decoder handles. */
static const void* eng_surface_seed(u32 location, u32 offset, u32 w, u32 h,
                                    rsx_be_format fmt, u32* out_row_bytes)
{
    *out_row_bytes = 0;
    if (fmt != RSX_BE_FMT_R8G8B8A8) return NULL;
    /* Only a surface in IO-mapped MAIN memory is seeded. RSX local memory is
     * reserved and not backed by this tree's guest VM -- runtime/memory/vm.h
     * maps the whole space PROT_NONE and commits main memory and the stacks,
     * leaving a runner to commit what its own title needs -- so reading a VRAM
     * surface's backing would fault long before it could help. Both halves are
     * checked: the DMA context says which space the offset is in, and the IO
     * table says the page is really mapped. */
    if (location != RSX_LOCATION_MAIN ||
        (!s_guest_reader && !cellGcmResolveIO(offset))) return NULL;
    rsx_tex_layout tl;
    /* A8R8G8B8 with the LN bit: a surface is linear, never swizzled. */
    rsx_texture_layout(0x85u | 0x20u, w, h, &tl);
    if (!tl.face_bytes || !tl.dst_row_bytes) return NULL;
    const u8* src = eng_guest_ptr(NULL, location, offset, tl.face_bytes);
    if (!src) return NULL;
    const u32 bytes = tl.dst_row_bytes * tl.rows;
    if (g.tex_staging_cap < bytes) {
        u8* n = (u8*)realloc(g.tex_staging, bytes);
        if (!n) return NULL;
        g.tex_staging = n;
        g.tex_staging_cap = bytes;
    }
    rsx_texture_decode(g.tex_staging, tl.dst_row_bytes, src, w, h, &tl,
                       rsx_texture_argb_is_rgba());
    *out_row_bytes = tl.dst_row_bytes;
    return g.tex_staging;
}

/* The colour target for this (location, offset), created or reallocated when
 * the size or format moved. Returns a slot index, or ENG_INVALID.
 * rsx_live_draw.c's surface_get (2605-2690).
 *
 * A smaller clip on the same rows is the same memory, not a new surface: with
 * the same format and pitch, RSX draws into the top-left of what is already
 * there. God of War: Ascension renders its scene into a 1280x720 target, then
 * runs a 640x360 pass at the same address and pitch and copies the full
 * 1280x720 out for its SPU anti-aliasing; recreating the target at 640x360
 * lost the scene and left that quarter of the frame black. */
static u32 eng_surface_get(u32 location, u32 offset, u32 want_w, u32 want_h,
                          rsx_be_format want_fmt, u32 pitch)
{
    if (!want_w) want_w = g.width;
    if (!want_h) want_h = g.height;

    /* Up to ENG_SURFACE_VARIANTS targets per address. Battride War's shadow
     * pass names address 0 as a 1024x1024 colour target and the scene then a
     * 1280x720 one, every frame; with one target per address both were
     * destroyed and created again each frame (two image allocations a frame,
     * ~10% of the FIFO walker's time in combat). A second variant keeps both;
     * past the limit the least recently written one is reused. Lookups by
     * address take the newest variant (eng_surface_newest). */
    u32 slot = ENG_MAX_SURFACES, variants = 0;
    for (u32 i = 0; i < g.n_surfaces; i++)
        if (g.surfaces[i].location == location && g.surfaces[i].offset == offset) {
            const eng_surface* s = &g.surfaces[i];
            if (s->fmt == want_fmt &&
                ((s->w == want_w && s->h == want_h) ||
                 (pitch && s->pitch == pitch && s->w >= want_w && s->h >= want_h)))
                return i;
            if (slot == ENG_MAX_SURFACES || s->color_serial < g.surfaces[slot].color_serial) slot = i;
            variants++;
        }
    if (slot != ENG_MAX_SURFACES && variants < ENG_SURFACE_VARIANTS && g.n_surfaces < ENG_MAX_SURFACES)
        slot = ENG_MAX_SURFACES;         /* room for another variant: keep the existing one */

    /* Never destroy a usable render target because one malformed command
     * decoded a guest pointer as clip dimensions. */
    if (want_w > ENG_MAX_SURFACE_DIM || want_h > ENG_MAX_SURFACE_DIM) {
        static u32 logs = 0;
        if (PS3_LOG_FIRST(logs, 8))
            fprintf(stderr, "[rsx engine] rejected implausible surface 0x%X %ux%u;"
                            " keeping the %s target\n", offset, want_w, want_h,
                    slot < ENG_MAX_SURFACES ? "existing" : "absent");
        return slot < ENG_MAX_SURFACES ? slot : ENG_INVALID;
    }
    if (slot == ENG_MAX_SURFACES) {
        if (g.n_surfaces >= ENG_MAX_SURFACES) return ENG_INVALID;
        slot = g.n_surfaces;
    }

    /* PORT_SURFACE_LOG=1: every target created, and what it replaced. */
    { static int on = -1;
      if (on < 0) on = getenv("PORT_SURFACE_LOG") ? 1 : 0;
      if (on) {
          const eng_surface* old = slot < g.n_surfaces ? &g.surfaces[slot] : NULL;
          fprintf(stderr, "[surface-new] %u:0x%08X %ux%u fmt %d pitch %u, was %ux%u fmt %d\n",
                  location, offset, want_w, want_h, (int)want_fmt, pitch,
                  old ? old->w : 0, old ? old->h : 0, old ? (int)old->fmt : -1);
      } }
    u32 seed_row = 0;
    const void* seed = eng_surface_seed(location, offset, want_w, want_h,
                                        want_fmt, &seed_row);
    const u32 handle = g.be->color_target_create(g.be->user, want_fmt,
                                                 want_w, want_h, seed, seed_row);
    if (!handle)
        return (slot < g.n_surfaces && g.surfaces[slot].handle) ? slot : ENG_INVALID;

    eng_surface* s = &g.surfaces[slot];
    if (s->feedback) { g.be->texture_release(g.be->user, s->feedback); s->feedback = 0; }
    if (s->handle) g.be->color_target_release(g.be->user, s->handle);
    s->location = location; s->offset = offset;
    s->w = want_w; s->h = want_h; s->fmt = want_fmt;
    s->handle = handle;
    s->color_serial = 0;
    s->guest_dirty = 0;
    if (slot == g.n_surfaces) g.n_surfaces++;
    { static u32 logs = 0; if (PS3_LOG_FIRST(logs, 16))
        fprintf(stderr, "[rsx engine] surface %u:0x%08X %ux%u fmt %d%s\n",
                location, offset, want_w, want_h, (int)want_fmt,
                seed ? " (seeded from guest memory)" : ""); }
    return slot;
}

/* The colour target holding what is at (location, offset) now: of the
 * variants at that address, the one written last. ENG_INVALID if none. */
static u32 eng_surface_newest(u32 location, u32 offset)
{
    u32 best = ENG_INVALID;
    for (u32 i = 0; i < g.n_surfaces; i++)
        if (g.surfaces[i].handle && g.surfaces[i].location == location && g.surfaces[i].offset == offset &&
            (best == ENG_INVALID || g.surfaces[i].color_serial > g.surfaces[best].color_serial))
            best = i;
    return best;
}

/* The colour targets SET_SURFACE_COLOR_TARGET names, as slots into
 * g.surfaces, with A first. One for an ordinary draw; an MRT set adds B, C
 * and D, each created at target A's size and format, which is the rule the
 * vtable path's target_for binds by. Resolution stops at the first member
 * that cannot be created, as that path stops at the first gap. Returns how
 * many were resolved, or 0. */
static u32 eng_current_target_set(u32 slots[RSX_BE_MAX_COLOR_TARGETS])
{
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    /* SET_SURFACE_COLOR_TARGET 2 selects B alone; every other value starts at
     * A, and the MRT selectors add B, C and D on top of it. */
    const u32 sel = (sf.color_target == CELL_GCM_SURFACE_TARGET_1) ? 1u : 0u;
    const rsx_be_format fmt = eng_surface_format(sf.color_format);
    const u32 first = eng_surface_get(sf.color_location[sel], sf.color_offset[sel],
                                      sf.clip_w, sf.clip_h, fmt, sf.color_pitch[sel]);
    if (first == ENG_INVALID) return 0;
    g.surfaces[first].pitch = sf.color_pitch[sel];
    slots[0] = first;
    u32 n = 1;

    static const u32 mrt_from[3] = {
        CELL_GCM_SURFACE_TARGET_MRT1, CELL_GCM_SURFACE_TARGET_MRT2,
        CELL_GCM_SURFACE_TARGET_MRT3
    };
    for (u32 i = 0; i < 3; i++) {
        if (sf.color_target < mrt_from[i]) break;
        /* At A's size, which may be larger than the clip (see above): the
         * framebuffer takes A's extent, and every attachment must cover it. */
        const u32 slot = eng_surface_get(sf.color_location[i + 1],
                                         sf.color_offset[i + 1],
                                         g.surfaces[first].w, g.surfaces[first].h, fmt,
                                         sf.color_pitch[i + 1]);
        if (slot == ENG_INVALID) break;
        g.surfaces[slot].pitch = sf.color_pitch[i + 1];
        /* A set naming one buffer twice would attach the same target twice,
         * which no host API allows. */
        int seen = 0;
        for (u32 k = 0; k < n; k++) if (slots[k] == slot) seen = 1;
        if (seen) break;
        slots[n++] = slot;
    }
    return n;
}

/* ---- coherence with guest memory around 2D transfers ------------------- */

/* Bytes per pixel of a surface a 2D transfer can touch: A8R8G8B8, and the
 * FP16 RGBA target an HDR pass renders into (Twisted Metal copies its bloom
 * out of one for the SPU post-FX). 0 for any other format. */
static u32 eng_transfer_bpp(rsx_be_format fmt)
{
    switch (fmt) {
    case RSX_BE_FMT_R8G8B8A8:      return 4u;
    case RSX_BE_FMT_R16G16B16A16F: return 8u;
    default:                       return 0u;
    }
}

/* The surface holding guest bytes [offset, offset + pitch * h), with the byte
 * position of `offset` inside its row (*xb) and its row (*y). Only a surface
 * laid out with the transfer's own pitch qualifies: another pitch puts the
 * rows elsewhere. The CLOSEST base at or below the address wins: surfaces'
 * guest ranges overlap, and an FP16 target right after an RGBA8 one must not
 * resolve into the RGBA8 one's rows (rsx_live_draw.c's resolve takes the same
 * rule, and its comment records copying out of a stale surface at 0x0 before
 * it did). */
static u32 eng_surface_at(u32 location, u32 offset, u32 pitch, u32* xb, u32* y)
{
    u32 best = ENG_INVALID;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        const eng_surface* s = &g.surfaces[i];
        if (!s->handle || s->location != location || offset < s->offset) continue;
        const u32 bpp = eng_transfer_bpp(s->fmt);
        if (!bpp || s->pitch != pitch) continue;
        const u32 d = offset - s->offset;
        if (d / pitch >= s->h || d % pitch >= s->w * bpp) continue;
        if (best != ENG_INVALID && (g.surfaces[best].offset > s->offset ||
                                    (g.surfaces[best].offset == s->offset &&
                                     g.surfaces[best].color_serial >= s->color_serial))) continue;
        best = i;
        *xb = d % pitch;
        *y = d / pitch;
    }
    return best;
}

static u8* s_coherence_rows;
static u32 s_coherence_cap;

/* RSX_ENGINE_COHERENCE_LOG=<n>: log the first n transfers the engine syncs,
 * with how many non-zero pixels moved -- the question when a composite comes
 * out black is whether the GPU surface had anything in it. */
static int eng_coherence_log(void)
{
    static int left = -1;
    if (left < 0) { const char* e = getenv("RSX_ENGINE_COHERENCE_LOG"); left = e ? atoi(e) : 0; }
    return left > 0 ? left-- : 0;
}

/* Pixels of `bpp` bytes whose colour (the first three quarters: R,G,B) is
 * not all zero. */
static u32 eng_nonzero_pixels(const u8* rows, u32 n, u32 bpp)
{
    u32 k = 0;
    for (u32 i = 0; i < n; i++, rows += bpp) {
        u8 any = 0;
        for (u32 b = 0; b < bpp * 3u / 4u; b++) any |= rows[b];
        k += any != 0;
    }
    return k;
}

static u8* eng_coherence_buffer(u32 bytes)
{
    if (s_coherence_cap < bytes) {
        u8* n = (u8*)realloc(s_coherence_rows, bytes);
        if (!n) return NULL;
        s_coherence_rows = n;
        s_coherence_cap = bytes;
    }
    return s_coherence_rows;
}

/* One row of 32-bit pixels between the backend's R,G,B,A and the guest's
 * A8R8G8B8 bytes (or straight through with TEX_RGBA). Copied a byte at a
 * time, with the TEX_RGBA test inside the loop, these two conversions were
 * about a quarter of the FIFO thread's time while Twisted Metal booted; at
 * the -O2 the runtime builds with, GCC vectorises neither form. Each pixel is
 * one 32-bit rotate instead: bytes s0..s3 load as s0 | s1<<8 | s2<<16 | s3<<24
 * on a little-endian host (ps3emu/endian.h), so rotating left by 8 gives
 * s3,s0,s1,s2 (to the guest) and right by 8 gives s1,s2,s3,s0 (from it). */
static void eng_row_convert(u8* dst, const u8* src, u32 w, int rgba, int to_guest)
{
    if (rgba) { memcpy(dst, src, (size_t)w * 4u); return; }
    for (u32 c = 0; c < w; c++) {
        u32 v;
        memcpy(&v, src + (size_t)c * 4u, 4);
        v = to_guest ? (v << 8) | (v >> 24) : (v >> 8) | (v << 24);
        memcpy(dst + (size_t)c * 4u, &v, 4);
    }
}

void rsx_draw_engine_guest_read(u32 location, u32 offset, u32 pitch, u32 w, u32 h)
{
    if (!g.ready || !g.be->readback || !pitch || !w || !h) return;
    u32 xb = 0, y = 0;
    const u32 slot = eng_surface_at(location, offset, pitch, &xb, &y);
    if (slot == ENG_INVALID) {
        if (eng_coherence_log())
            fprintf(stderr, "[rsx engine] guest_read %u:0x%08X %ux%u: no surface\n",
                    location, offset, w, h);
        return;
    }
    const eng_surface* s = &g.surfaces[slot];
    const u32 bpp = eng_transfer_bpp(s->fmt);
    /* The transfer counts 32-bit pixels, so w * 4 bytes per row; an FP16
     * surface pixel is two of them. Read back every surface pixel those bytes
     * touch, then store exactly the bytes. */
    u32 bytes = w * 4u;
    if (xb + bytes > s->w * bpp) bytes = s->w * bpp - xb;
    if (y + h > s->h) h = s->h - y;
    const u32 x = xb / bpp, skip = xb % bpp;
    const u32 n = (skip + bytes + bpp - 1u) / bpp;
    u8* rows = eng_coherence_buffer(n * bpp * h);
    if (!rows) return;
    g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
    g.be->readback(g.be->user, s->handle, x, y, n, h, rows, n * bpp);
    if (eng_coherence_log())
        fprintf(stderr, "[rsx engine] guest_read %u:0x%08X %ux%u <- surface 0x%08X (%u bpp) at %u,%u:"
                        " %u non-zero pixels\n", location, offset, w, h, s->offset, bpp, x, y,
                eng_nonzero_pixels(rows, n * h, bpp));
    const int rgba = rsx_texture_argb_is_rgba();
    for (u32 r = 0; r < h; r++) {
        u8* dst = (u8*)eng_guest_ptr(NULL, location, offset + r * pitch, bytes);
        if (!dst) return;
        u8* src = rows + (size_t)r * n * bpp;
        if (bpp == 8u) {
            /* R,G,B,A halves, each stored big-endian: the layout
             * rsx_texture_decode reads W16_Z16_Y16_X16_FLOAT from. */
            for (u32 c = 0; c < n * 4u; c++) {
                const u8 t = src[2 * c]; src[2 * c] = src[2 * c + 1]; src[2 * c + 1] = t;
            }
        } else if (!rgba) {
            eng_row_convert(src, src, n, 0, 1);   /* in place: one pixel per load/store */
        }
        memcpy(dst, src + skip, bytes);
    }
}

void rsx_draw_engine_guest_wrote(u32 location, u32 offset, u32 pitch, u32 w, u32 h)
{
    if (!g.ready || !g.be->color_target_write || !pitch || !w || !h) return;
    u32 x = 0, y = 0;
    const u32 slot = eng_surface_at(location, offset, pitch, &x, &y);
    /* color_target_write takes R,G,B,A bytes: an A8R8G8B8 surface only. */
    if (slot == ENG_INVALID || g.surfaces[slot].fmt != RSX_BE_FMT_R8G8B8A8) {
        if (eng_coherence_log())
            fprintf(stderr, "[rsx engine] guest_wrote %u:0x%08X %ux%u: no A8R8G8B8 surface\n",
                    location, offset, w, h);
        return;
    }
    x /= 4u;
    const eng_surface* s = &g.surfaces[slot];
    if (x + w > s->w) w = s->w - x;
    if (y + h > s->h) h = s->h - y;
    u8* rows = eng_coherence_buffer(w * 4u * h);
    if (!rows) return;
    const int rgba = rsx_texture_argb_is_rgba();
    for (u32 r = 0; r < h; r++) {
        const u8* src = eng_guest_ptr(NULL, location, offset + r * pitch, w * 4u);
        if (!src) return;
        eng_row_convert(rows + (size_t)r * w * 4u, src, w, rgba, 0);
    }
    if (eng_coherence_log())
        fprintf(stderr, "[rsx engine] guest_wrote %u:0x%08X %ux%u -> surface 0x%08X at %u,%u:"
                        " %u non-zero pixels\n", location, offset, w, h, s->offset, x, y,
                eng_nonzero_pixels(rows, w * h, 4u));
    g.be->color_target_write(g.be->user, s->handle, x, y, w, h, rows, w * 4u);
}

static u32 eng_current_surface(void)
{
    u32 slots[RSX_BE_MAX_COLOR_TARGETS];
    return eng_current_target_set(slots) ? slots[0] : ENG_INVALID;
}

/* ---- per-zeta depth ------------------------------------------------------ */

/* One depth target per guest zeta address. Sharing a single resource across a
 * title's shadow, scene and post passes cross-contaminates later depth tests;
 * upstream's ef3271b records that as "the black player-character mass". */
static u32 eng_zdepth_get(u32 location, u32 offset, u32 rt_w, u32 rt_h)
{
    /* The attachment must cover the whole canvas: an early pass declaring a
     * smaller clip than the live viewport otherwise gets a target the host
     * API rejects when a later, larger pass binds it. */
    u32 want_w = rt_w > g.width ? rt_w : g.width;
    u32 want_h = rt_h > g.height ? rt_h : g.height;
    if (want_w > ENG_MAX_SURFACE_DIM || want_h > ENG_MAX_SURFACE_DIM)
        return ENG_INVALID;

    u32 slot = ENG_MAX_ZDEPTHS;
    for (u32 i = 0; i < g.n_zdepths; i++) {
        eng_zdepth* z = &g.zdepths[i];
        if (z->location == location && z->offset == offset) {
            if (z->w >= want_w && z->h >= want_h) return i;
            slot = i;
            if (want_w < z->w) want_w = z->w;
            if (want_h < z->h) want_h = z->h;
            break;
        }
    }
    if (slot == ENG_MAX_ZDEPTHS) {
        if (g.n_zdepths >= ENG_MAX_ZDEPTHS) return ENG_INVALID;
        slot = g.n_zdepths;
    }

    const u32 handle = g.be->depth_target_create(g.be->user, want_w, want_h);
    if (!handle)
        return (slot < g.n_zdepths && g.zdepths[slot].handle) ? slot : ENG_INVALID;

    eng_zdepth* z = &g.zdepths[slot];
    if (z->handle) g.be->depth_target_release(g.be->user, z->handle);
    z->location = location; z->offset = offset;
    z->w = want_w; z->h = want_h;
    z->handle = handle;
    z->snapshot = 0;
    z->cleared = 0;
    z->had_write = 0;
    z->snapshot_valid = 0;
    z->depth_serial = 0;
    z->guest_dirty = 0;
    if (slot == g.n_zdepths) g.n_zdepths++;
    return slot;
}

/* A depth target read back as a texture, but only once the pass has executed
 * a depth-WRITING draw: a write-enable bit alone does not prove the pass
 * produced a usable depth map, and a clear-only zeta falls through to guest
 * memory instead (rsx_live_draw.c:6016-6018, 6265-6269). */
/* The snapshot covers the texture the guest samples, w x h from the top-left,
 * not the whole attachment: a depth target is sized to cover the canvas
 * (1280x1024 for Battride War's 1024x1024 shadow map, see eng_zdepth_get),
 * and a snapshot of all of it stretched the shadow map 1.25x across, which
 * put every shadow to the right of what casts it. */
static u32 eng_zdepth_snapshot(u32 slot, u32 w, u32 h)
{
    eng_zdepth* z = &g.zdepths[slot];
    if (!z->handle || !z->had_write) return 0;
    /* PORT_DEPTH_SNAPSHOT_FULL=1: the whole attachment, as before (comparison). */
    static int full = -1;
    if (full < 0) full = getenv("PORT_DEPTH_SNAPSHOT_FULL") ? 1 : 0;
    if (full || !w || w > z->w) w = z->w;
    if (full || !h || h > z->h) h = z->h;
    if (z->snapshot_valid && z->snapshot && z->snapshot_w == w && z->snapshot_h == h)
        return z->snapshot;
    if (!g.be->depth_snapshot) return 0;
    const u32 tex = g.be->depth_snapshot(g.be->user, z->handle, w, h);
    if (!tex) return 0;
    z->snapshot = tex;
    z->snapshot_valid = 1;
    z->snapshot_w = w;
    z->snapshot_h = h;
    return tex;
}

/* ---- textures ------------------------------------------------------------ */

static rsx_be_format eng_texfmt(rsx_texfmt f)
{
    switch (f) {
    case RSX_TEXFMT_R8:              return RSX_BE_FMT_R8;
    case RSX_TEXFMT_R8G8:            return RSX_BE_FMT_R8G8;
    case RSX_TEXFMT_R8G8B8A8:        return RSX_BE_FMT_R8G8B8A8;
    case RSX_TEXFMT_BC1:             return RSX_BE_FMT_BC1;
    case RSX_TEXFMT_BC2:             return RSX_BE_FMT_BC2;
    case RSX_TEXFMT_BC3:             return RSX_BE_FMT_BC3;
    case RSX_TEXFMT_R16:             return RSX_BE_FMT_R16;
    case RSX_TEXFMT_R16G16:          return RSX_BE_FMT_R16G16;
    case RSX_TEXFMT_R16G16F:         return RSX_BE_FMT_R16G16F;
    case RSX_TEXFMT_R16G16B16A16F:   return RSX_BE_FMT_R16G16B16A16F;
    case RSX_TEXFMT_R32F:            return RSX_BE_FMT_R32F;
    case RSX_TEXFMT_R32G32B32A32F:   return RSX_BE_FMT_R32G32B32A32F;
    default:                         return RSX_BE_FMT_R8;
    }
}

/* How many guest bytes a texture occupies: the whole mip chain, times six for
 * a cube map. That is what the content hash has to cover, or a title
 * animating one face or one lower level keeps its stale upload. */
static u32 eng_texture_span(u32 fmt, u32 w, u32 h, u32 levels, u32 pitch, int cube)
{
    if (cube) return rsx_texture_cube_face_stride(fmt, w, h, levels, pitch) * 6u;
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 n = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!n) return 0;
    return lv[n - 1].offset + lv[n - 1].tl.face_bytes;
}

/* A 3D texture: each level is `depth` slices (halving with the level), one
 * face_bytes each -- consecutive for a linear image, one Morton block for a
 * swizzled one. */
static u32 eng_texture_span_3d(u32 fmt, u32 w, u32 h, u32 depth, u32 levels, u32 pitch)
{
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 n = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!n) return 0;
    u32 total = 0, d = depth ? depth : 1u;
    for (u32 m = 0; m < n; m++) { total += lv[m].tl.face_bytes * d; if (d > 1) d >>= 1; }
    return total;
}

/* Slice z of a swizzled 3D level, de-interleaved into row-major rows of
 * w * bpp bytes, so the 2D decode can convert it as a linear image. */
static void eng_deswizzle_3d_slice(u8* dst, const u8* src, u32 w, u32 h, u32 d, u32 z, u32 bpp)
{
    u32 lw = 0, lh = 0, ld = 0;
    while ((1u << lw) < w) lw++;
    while ((1u << lh) < h) lh++;
    while ((1u << ld) < d) ld++;
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++)
            memcpy(dst + ((size_t)y * w + x) * bpp,
                   src + (size_t)rsx_swizzle_offset_3d(x, y, z, lw, lh, ld) * bpp, bpp);
}

/* One hash per cached texture per presented frame. Word-at-a-time FNV over
 * the whole span is deliberately cheap: this is a mutation detector, not a
 * content id (rsx_live_draw.c:2002-2026). */
static u64 eng_texture_content_hash(u32 location, u32 offset, u32 span,
                                    int* readable)
{
    const u8* src = span ? eng_guest_ptr(NULL, location, offset, span) : NULL;
    if (!src) { *readable = 0; return 0; }
    u64 hash = 1469598103934665603ull;
    u32 i = 0;
    for (; i + 8 <= span; i += 8) {
        u64 word;
        memcpy(&word, src + i, sizeof(word));
        hash ^= word;
        hash *= 1099511628211ull;
    }
    for (; i < span; i++) { hash ^= src[i]; hash *= 1099511628211ull; }
    *readable = 1;
    return hash;
}

/* The cheap per-frame change check: 64 bytes out of every 2 KB, plus the
 * last 64. A rewrite of the whole texture (a video frame, a UI redraw, a
 * streamed replacement) changes it at once; a small write between the
 * sampled blocks is left to the full hash, which every texture still gets
 * every ENG_TEXHASH_FULL_EVERY frames. */
#define ENG_TEXHASH_STRIDE      2048u
#define ENG_TEXHASH_FULL_EVERY  8u          /* a power of two */
#define ENG_TEXHASH_SMALL       16384u      /* at or below: full every frame */
static u64 eng_texture_sparse_hash(u32 location, u32 offset, u32 span,
                                   int* readable)
{
    const u8* src = span ? eng_guest_ptr(NULL, location, offset, span) : NULL;
    if (!src) { *readable = 0; return 0; }
    u64 hash = 1469598103934665603ull;
    for (u32 i = 0; i + 64 <= span; i += ENG_TEXHASH_STRIDE)
        for (u32 k = 0; k < 64; k += 8) {
            u64 word;
            memcpy(&word, src + i + k, sizeof(word));
            hash = (hash ^ word) * 1099511628211ull;
        }
    for (u32 i = span > 64 ? span - 64 : 0; i < span; i++)
        hash = (hash ^ src[i]) * 1099511628211ull;
    *readable = 1;
    return hash;
}

/* Whether a cached texture gets the full hash at this use: always when it
 * is small or under PS3RECOMP_ENG_TEXHASH_FULL=1 (the old behaviour, read
 * at engine init), otherwise once ENG_TEXHASH_FULL_EVERY frames have passed
 * since its last one. New entries start staggered by slot, so the full
 * hashes of a scene's textures spread over the frames instead of landing on
 * the same one. */
static int s_texhash_full_always;
static int eng_texture_full_rehash(u32 span, u32 last_full_frame)
{
    return s_texhash_full_always || span <= ENG_TEXHASH_SMALL ||
           (u32)(g.frames - last_full_frame) >= ENG_TEXHASH_FULL_EVERY;
}

static int eng_staging_reserve(u32 bytes)
{
    if (g.tex_staging_cap >= bytes) return 1;
    u8* n = (u8*)realloc(g.tex_staging, bytes);
    if (!n) return 0;
    g.tex_staging = n;
    g.tex_staging_cap = bytes;
    return 1;
}

/* Decode a guest texture out of guest memory and hand every face and level to
 * the backend. Returns the backend handle, or 0. */
static u32 eng_texture_upload(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                              u32 levels, u32 pitch, int cube, u32 remap, u32 depth, u32 into)
{
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 nlv = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!nlv || !lv[0].tl.face_bytes) return 0;
    /* A volume: every slice of every level decoded and uploaded on its own.
     * inFAMOUS 2's occlusion volumes read an 8x8x8 cone LUT; uploaded as its
     * first slice and sampled in 2D it darkened whole boxes round every prop. */
    if (depth > 1) into = 0;              /* volumes are always rebuilt */
    if (depth > 1 && !cube && g.be->texture_create_3d && g.be->texture_upload_3d &&
        !lv[0].tl.compressed && lv[0].tl.bytes_per_texel) {
        const u32 span = eng_texture_span_3d(fmt, w, h, depth, levels, pitch);
        const u8* src = eng_guest_ptr(NULL, location, offset, span);
        if (!src) return 0;
        const u32 handle = g.be->texture_create_3d(g.be->user, eng_texfmt(lv[0].tl.fmt),
                                                   w, h, depth, nlv, remap, fmt);
        if (!handle) return 0;
        const u8* level_src = src;
        u32 d = depth;
        for (u32 m = 0; m < nlv; m++) {
            const rsx_tex_layout* tl = &lv[m].tl;
            const u32 lin_bytes = tl->swizzled ? tl->row_bytes * tl->rows : 0u;
            if (!eng_staging_reserve(tl->dst_row_bytes * tl->rows + lin_bytes)) {
                g.be->texture_release(g.be->user, handle);
                return 0;
            }
            for (u32 z = 0; z < d; z++) {
                if (tl->swizzled) {
                    u8* lin = g.tex_staging + tl->dst_row_bytes * tl->rows;
                    eng_deswizzle_3d_slice(lin, level_src, lv[m].w, lv[m].h, d, z, tl->bytes_per_texel);
                    rsx_tex_layout ltl = *tl; ltl.swizzled = 0;
                    rsx_texture_decode(g.tex_staging, tl->dst_row_bytes, lin, lv[m].w, lv[m].h,
                                       &ltl, rsx_texture_argb_is_rgba());
                } else {
                    rsx_texture_decode(g.tex_staging, tl->dst_row_bytes,
                                       level_src + (size_t)z * tl->face_bytes, lv[m].w, lv[m].h,
                                       tl, rsx_texture_argb_is_rgba());
                }
                g.be->texture_upload_3d(g.be->user, handle, z, m, lv[m].w, lv[m].h,
                                        g.tex_staging, tl->dst_row_bytes);
            }
            level_src += (size_t)tl->face_bytes * d;
            if (d > 1) d >>= 1;
        }
        return handle;
    }
    const u32 faces = cube ? 6u : 1u;
    const u32 face_stride = cube
        ? rsx_texture_cube_face_stride(fmt, w, h, levels, pitch) : 0u;
    const u32 span = eng_texture_span(fmt, w, h, levels, pitch, cube);
    const u8* src = eng_guest_ptr(NULL, location, offset, span);
    if (!src) return 0;

    /* `into`: refill an existing texture of this exact shape instead of
     * creating one. The backend orders the copy after every draw recorded
     * before it, so draws already queued keep sampling the old contents. */
    const u32 handle = into ? into
                            : g.be->texture_create(g.be->user, eng_texfmt(lv[0].tl.fmt),
                                                   w, h, nlv, faces, remap, fmt);
    if (!handle) return 0;

    for (u32 f = 0; f < faces; f++) {
        const u8* face = src + (size_t)f * face_stride;
        for (u32 m = 0; m < nlv; m++) {
            const rsx_tex_layout* tl = &lv[m].tl;
            if (!eng_staging_reserve(tl->dst_row_bytes * tl->rows)) {
                if (!into) g.be->texture_release(g.be->user, handle);
                return 0;
            }
            rsx_texture_decode(g.tex_staging, tl->dst_row_bytes,
                               face + lv[m].offset, lv[m].w, lv[m].h, tl,
                               rsx_texture_argb_is_rgba());
            g.be->texture_upload(g.be->user, handle, f, m, lv[m].w, lv[m].h,
                                 g.tex_staging, tl->dst_row_bytes, tl->rows);
        }
    }
    return handle;
}

/* The cache slot for a texture unit's bytes, keyed on where they are and what
 * the registers say they are. An already-cached entry is re-hashed at most
 * once per presented frame and re-decoded when the guest changed it, which is
 * what makes an animated UI or a video texture update at all. A miss with the
 * cache full evicts the least recently used entry rather than returning
 * nothing: returning white "made the recovered orphanage render as flat
 * green/black geometry" (rsx_live_draw.c:2326-2334). */
static u32 eng_texture_slot(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                            u32 levels, u32 pitch, int cube, u32 remap, u32 depth)
{
    if (!w || !h || w > ENG_MAX_TEX_DIM || h > ENG_MAX_TEX_DIM) return 0;
    if (!depth) depth = 1;
    const u32 span = depth > 1 ? eng_texture_span_3d(fmt, w, h, depth, levels, pitch)
                               : eng_texture_span(fmt, w, h, levels, pitch, cube);
    if (!span) return 0;

    for (u32 i = 0; i < g.n_textures; i++) {
        eng_texture* e = &g.textures[i];
        if (e->location != location || e->offset != offset ||
            e->format != fmt || e->width != w || e->height != h ||
            e->pitch != pitch || e->remap != remap ||
            e->cubemap != (u32)(cube != 0) || e->depth != depth)
            continue;
        if (e->handle && e->last_hash_frame != g.frames) {
            /* Every cached texture used to be hashed in full every frame;
             * in a big scene that is hundreds of MB a second for the few
             * that change. Now the sparse check every frame, and the full
             * hash when it differs, when this entry's turn has come, for a
             * small texture, or after a write the engine saw. */
            int readable = 0;
            u64 hash = e->content_hash;
            const u64 sparse = eng_texture_sparse_hash(location, offset, span,
                                                       &readable);
            if (readable && (sparse != e->sparse_hash ||
                             eng_texture_full_rehash(span, e->last_full_frame))) {
                hash = eng_texture_content_hash(location, offset, span, &readable);
                e->last_full_frame = g.frames;
            }
            if (readable) e->sparse_hash = sparse;
            e->last_hash_frame = g.frames;
            if (readable && hash != e->content_hash) {
                /* Same address, format and size: refill the texture in place.
                 * Vertex textures (skinning data) change every frame for every
                 * character, and creating a new one each time cost a driver
                 * memory allocation per change -- with a crowd on screen, a
                 * large share of the frame. */
                const u32 fresh = eng_texture_upload(location, offset, fmt, w, h,
                                                     levels, pitch, cube, remap, depth,
                                                     depth > 1 ? 0u : e->handle);
                if (fresh) {
                    if (fresh != e->handle) g.be->texture_release(g.be->user, e->handle);
                    e->handle = fresh;
                    e->content_hash = hash;
                }
            }
        }
        e->last_use_serial = ++g.texture_use_serial;
        return e->handle;
    }

    u32 index;
    u32 evicted = 0;
    if (g.n_textures < ENG_MAX_TEXTURES) {
        index = g.n_textures++;
    } else {
        index = 0;
        for (u32 i = 1; i < g.n_textures; i++)
            if (g.textures[i].last_use_serial < g.textures[index].last_use_serial)
                index = i;
        evicted = g.textures[index].handle;
    }

    eng_texture e;
    memset(&e, 0, sizeof(e));
    e.location = location; e.offset = offset; e.format = fmt;
    e.width = w; e.height = h; e.pitch = pitch;
    e.remap = remap; e.cubemap = (u32)(cube != 0); e.depth = depth;
    e.last_hash_frame = g.frames;
    e.last_full_frame = g.frames - (index & (ENG_TEXHASH_FULL_EVERY - 1u));
    e.last_use_serial = ++g.texture_use_serial;
    { int readable = 0;
      e.content_hash = eng_texture_content_hash(location, offset, span, &readable);
      e.sparse_hash = eng_texture_sparse_hash(location, offset, span, &readable); }
    e.handle = eng_texture_upload(location, offset, fmt, w, h, levels, pitch,
                                  cube, remap, depth, 0);
    if (e.handle && evicted) g.be->texture_release(g.be->user, evicted);
    if (e.handle || !evicted) g.textures[index] = e;
    return e.handle;
}

/* ---- surfaces read through guest memory --------------------------------- */

/* A texture may name a surface's bytes in a format the surface was not
 * rendered in: a deferred renderer reads its D24S8 depth buffer as A8R8G8B8
 * to rebuild positions, samples its Z16 shadow map as DEPTH16, and reads back
 * as X32_FLOAT a float it packed into an RGBA8 target. On RSX that is only
 * memory. Here the surface is stored into guest memory in its own layout --
 * the bytes RSX would have left there -- and the texture is then decoded from
 * guest memory like any other, so every format the decoder knows reads them
 * the way RSX would. A surface is stored at most once per write to it. */

/* Re-hash, on their next use rather than next frame, the cached textures that
 * start inside [offset, offset + bytes): their bytes changed within this one. */
static void eng_textures_touch(u32 location, u32 offset, u32 bytes)
{
    for (u32 i = 0; i < g.n_textures; i++) {
        eng_texture* e = &g.textures[i];
        if (e->location == location && e->offset >= offset && e->offset - offset < bytes) {
            e->last_hash_frame = g.frames - 1u;
            e->last_full_frame = g.frames - ENG_TEXHASH_FULL_EVERY;   /* hash it all */
        }
    }
}

/* Formats that read an RGBA8 surface's 32-bit pixels as something else: the
 * host image cannot be sampled as them, the guest bytes can. */
static int eng_format_reinterprets_rgba8(u32 base_fmt)
{
    switch (base_fmt) {
    case RSX_TEX_FMT_DEPTH24_D8:
    case 0x91u:     /* DEPTH24_D8_FLOAT */
    case 0x92u:     /* DEPTH16          */
    case 0x93u:     /* DEPTH16_FLOAT    */
    case 0x95u:     /* Y16_X16          */
    case 0x9Cu:     /* X32_FLOAT        */
    case 0x9Fu:     /* Y16_X16_FLOAT    */
        return 1;
    default:
        return 0;
    }
}

/* Store a colour surface into guest memory, A,R,G,B per pixel at its own
 * pitch. Returns 0 when it cannot, and the caller samples as before. */
static int eng_surface_to_guest(u32 slot)
{
    eng_surface* s = &g.surfaces[slot];
    if (!s->guest_dirty) return 1;
    if (s->fmt != RSX_BE_FMT_R8G8B8A8 || s->pitch < s->w * 4u || !g.be->readback)
        return 0;
    rsx_draw_engine_guest_read(s->location, s->offset, s->pitch, s->w, s->h);
    s->guest_dirty = 0;
    eng_textures_touch(s->location, s->offset, s->pitch * s->h);
    return 1;
}

static float* s_depth_rows;
static u32 s_depth_cap;

/* Store a depth target into guest memory as its zeta format lays it out:
 * Z16 as one big-endian 16-bit value, Z24S8 as a big-endian word with the
 * depth in the top 24 bits. The stencil byte is written as 0: the host depth
 * target keeps no stencil to copy. Returns 0 when it cannot. */
static int eng_zdepth_to_guest(u32 slot)
{
    eng_zdepth* z = &g.zdepths[slot];
    if (!z->guest_dirty) return 1;
    if (!g.be->depth_readback || !z->handle) return 0;
    const u32 bpp = (z->zfmt == 1u) ? 2u : 4u;      /* SURFACE_FORMAT Z16 = 1 */
    const u32 w = z->used_w < z->w ? z->used_w : z->w;
    const u32 h = z->used_h < z->h ? z->used_h : z->h;
    if (!w || !h || z->pitch < w * bpp) return 0;
    if (s_depth_cap < w * h) {
        float* n = (float*)realloc(s_depth_rows, (size_t)w * h * sizeof(float));
        if (!n) return 0;
        s_depth_rows = n;
        s_depth_cap = w * h;
    }
    g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
    if (g.be->depth_readback(g.be->user, z->handle, 0, 0, w, h, s_depth_rows,
                             w * (u32)sizeof(float)) != 0)
        return 0;
    for (u32 r = 0; r < h; r++) {
        u8* dst = (u8*)eng_guest_ptr(NULL, z->location, z->offset + r * z->pitch, w * bpp);
        if (!dst) return 0;
        const float* src = s_depth_rows + (size_t)r * w;
        for (u32 c = 0; c < w; c++) {
            float d = src[c];
            if (!(d > 0.0f)) d = 0.0f;
            if (d > 1.0f) d = 1.0f;
            if (bpp == 2u) {
                const u32 v = (u32)(d * 65535.0f + 0.5f);
                dst[0] = (u8)(v >> 8); dst[1] = (u8)v;
            } else {
                /* Float32 rounding at this magnitude can turn depth 1 into
                 * 0x1000000. Quantize in double before storing the 24-bit value. */
                const u32 v = (u32)((double)d * 16777215.0 + 0.5);
                dst[0] = (u8)(v >> 16); dst[1] = (u8)(v >> 8); dst[2] = (u8)v; dst[3] = 0;
            }
            dst += bpp;
        }
    }
    z->guest_dirty = 0;
    eng_textures_touch(z->location, z->offset, z->pitch * h);
    if (eng_coherence_log())
        fprintf(stderr, "[rsx engine] depth 0x%08X (%s, pitch %u) %ux%u stored to guest memory\n",
                z->offset, bpp == 2u ? "Z16" : "Z24S8", z->pitch, w, h);
    return 1;
}

/* A depth write or clear through the current zeta, recorded with what the
 * guest-memory copy needs to lay it out. */
static void eng_zdepth_wrote(u32 slot, const rsx_dsp_surface* sf)
{
    eng_zdepth* z = &g.zdepths[slot];
    z->depth_serial = ++g.write_serial;
    z->guest_dirty = 1;
    z->zfmt = sf->depth_format;
    z->pitch = sf->zeta_pitch;
    z->used_w = sf->clip_w ? sf->clip_w : g.width;
    z->used_h = sf->clip_h ? sf->clip_h : g.height;
}

static void eng_surfaces_wrote(const u32* targets, u32 n_targets)
{
    const u64 serial = ++g.write_serial;
    for (u32 i = 0; i < n_targets; i++) {
        g.surfaces[targets[i]].color_serial = serial;
        g.surfaces[targets[i]].guest_dirty = 1;
    }
}

/* SET_TEXTURE_FILTER's min field is [18:16] (1 NEAREST, 2 LINEAR, then 3..6,
 * the four combinations of a nearest/linear minification with a
 * nearest/linear mip filter) and mag [26:24]; SET_TEXTURE_CONTROL0 carries
 * max LOD at [18:7] and min LOD at [30:19], both 4.8 fixed point. RSX's LOD
 * bias, SET_TEXTURE_FILTER [12:0], is not applied: the reference engine
 * leaves it at zero too. */
/* The border colour a BORDER-wrapped unit returns outside [0,1], for the
 * cases Vulkan has a fixed colour for: 0 transparent black, 1 opaque black,
 * 2 opaque white (RSX TEX_BORDER_COLOR is A8R8G8B8). It travels to the
 * backend in the high nibble of the wrap bytes, whose guest codes use the low
 * four bits only (vulkan_bridge.c, vk_eng_sampler). This title's character
 * shadow map is BORDER-wrapped with a white border, depth 1.0: outside the
 * map nothing occludes. With black every pixel outside it read as shadowed. */
static u8 eng_border_class(u32 border)
{
    if (border == 0xFFFFFFFFu) return 2;
    if (border == 0xFF000000u) return 1;
    return 0;
}

static void eng_decode_sampler(u32 filter, u32 wrap, u32 control0, u32 border,
                               rsx_be_sampler_desc* out)
{
    const u32 minf = (filter >> 16) & 7u;
    const u32 magf = (filter >> 24) & 7u;
    out->min_linear  = (u8)(minf == 2 || minf == 4 || minf == 6);
    out->mag_linear  = (u8)(magf == 2);
    out->mip_present = (u8)(minf >= 3);
    out->mip_linear  = (u8)(minf == 5 || minf == 6);
    out->wrap_s = (u8)(wrap & 0xFu);
    out->wrap_t = (u8)((wrap >> 8) & 0xFu);
    out->wrap_r = (u8)((wrap >> 16) & 0xFu);
    const u8 border_bits = (u8)(eng_border_class(border) << 4);
    out->wrap_s |= border_bits; out->wrap_t |= border_bits; out->wrap_r |= border_bits;
    out->min_lod = (float)((control0 >> 19) & 0xFFFu) / 256.0f;
    out->max_lod = out->mip_present ? (float)((control0 >> 7) & 0xFFFu) / 256.0f
                                    : 0.0f;
    if (out->max_lod < out->min_lod) out->max_lod = out->min_lod;
}

/* ---- pipelines ----------------------------------------------------------- */

static u32 eng_vtex_mask(void)
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_VERTEX_TEXTURES; u++) {
        rsx_dsp_vertex_texture vt;
        rsx_dsp_get_vertex_texture(&g.rsx, u, &vt);
        if (vt.enabled && vt.width && vt.height) mask |= 1u << u;
    }
    return mask;
}

/* Units addressed in texels (RSX_TEX_FMT_UNNORM), with each one's size in
 * dim. No host sampling mode is unnormalised for these, so the fragment
 * program divides the coordinates instead, and the divisor makes the sizes
 * pipeline identity (rsx_live_draw.c keys them the same way). */
static u32 eng_unnorm_units(u32 dim[RSX_DSP_NUM_TEXTURES][2])
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        dim[u][0] = dim[u][1] = 0;
        if (!t.enabled || !(t.format & RSX_TEX_FMT_UNNORM) || !t.width || !t.height)
            continue;
        mask |= 1u << u;
        dim[u][0] = t.width;
        dim[u][1] = t.height;
    }
    return mask;
}

/* Units bound to a 3D texture (SET_TEXTURE_FORMAT dimension 3 with a
 * depth), declared Texture3D and sampled with three coordinates. Only when
 * the backend can create one: otherwise the first slice stays a 2D texture
 * and the program samples it in 2D, as before. */
static u32 eng_volume_mask(void)
{
    if (!g.be->texture_create_3d || !g.be->texture_upload_3d) return 0;
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        if (t.enabled && !t.cubemap && t.dimension == 3 && t.depth > 1 && t.width && t.height)
            mask |= 1u << u;
    }
    return mask;
}

/* RSX depth-texture comparison tests the stored depth against the reference
 * (texel OP reference); the SDK's shadow helper evaluates reference OP texel.
 * This title's ground shader samples its character shadow map with zfunc
 * LESS and builds the shadow from the result: with the SDK's direction the
 * whole ground read as shadowed and no character cast a shadow. Swapping the
 * direction here gives the lit ground and the characters' shadows.
 * PORT_SHADOW_REVERSE=0 restores the SDK's direction for comparison. */
static int eng_shadow_reverse(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PORT_SHADOW_REVERSE"); on = !(e && *e == '0'); }
    return on;
}

static u32 eng_cube_mask(void)
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        /* A cube face is square by construction, so a non-square image
         * cannot be one; the fragment program is compiled against this mask
         * and a texturecube slot filled with a 2D texture is a validation
         * failure, not a wrong pixel. */
        if (t.enabled && t.cubemap && t.width && t.width == t.height)
            mask |= 1u << u;
    }
    return mask;
}

/* Are both of the guest's own programs resident? One answer, used by the
 * layout and by the pipeline, because they must not disagree: the built-in
 * program declares all sixteen inputs, so narrowing the layout for it would
 * leave the pipeline's vertex descriptor short of what the shader reads. */
/* Fragment program memo. Every draw walked its fragment program five times
 * (size, structural hash, sampled, gamma and expand units) and cleared the
 * 32 KB constant block twice: about 12% of the frame clock thread in crowded
 * STG02 combat. A program is now analysed once per address and reused while
 * its instruction blocks are unchanged. Its inline constant slots are not
 * compared, since titles patch them in place between draws; they are read
 * again on every draw. A branch with a CONST-typed operand is never memoised:
 * the size walk skips a slot after it and the texture walks do not, so the
 * texture results would depend on constant bytes. PORT_FP_MEMO=0 turns the
 * memo off; PORT_FP_MEMO=check recomputes every hit and reports mismatches. */
typedef struct {
    const u8* uc;           /* host address of the program; NULL: free */
    u32 size;               /* rsx_fp_program_size */
    u64 hash;               /* rsx_fp_structural_hash, FNV offset basis seed */
    u32 tex_units;          /* rsx_fp_texture_units */
    u32 gamma_units;        /* rsx_fp_texture_gamma_units, every mask set */
    u32 expand_units;       /* rsx_fp_texture_expand_units, every mask set */
    int const_ok;           /* rsx_fp_collect_constants succeeded */
    u32 n_instr, n_const;
    u16* instr_off;         /* byte offsets of instruction and constant blocks */
    u16* const_off;
    u8* code;               /* the program as analysed */
} eng_fp_memo;

#define ENG_FP_MEMO_SLOTS 256u
static eng_fp_memo s_fp_memo[ENG_FP_MEMO_SLOTS];
static int s_fp_memo_mode = -1;     /* 0 off, 1 on, 2 on and checked */
static rsx_fp_constant_block s_fp_memo_scratch;

static eng_fp_memo* eng_fp_memo_slot(const u8* uc)
{
    return &s_fp_memo[(u32)(((uintptr_t)uc >> 4) * 0x9E3779B97F4A7C15ull >> 56) % ENG_FP_MEMO_SLOTS];
}

/* The memo for the program at uc, if its instruction blocks still match. */
static const eng_fp_memo* eng_fp_memo_find(const u8* uc)
{
    const eng_fp_memo* m = eng_fp_memo_slot(uc);
    if (m->uc != uc) return NULL;
    for (u32 i = 0; i < m->n_instr; i++)
        if (memcmp(m->code + m->instr_off[i], uc + m->instr_off[i], 16)) return NULL;
    return m;
}

static const eng_fp_memo* eng_fp_memo_add(const u8* uc, u32 size)
{
    eng_fp_memo* m = eng_fp_memo_slot(uc);
    free(m->instr_off); free(m->const_off); free(m->code);
    memset(m, 0, sizeof *m);
    const u32 blocks = size / 16u;
    m->instr_off = (u16*)malloc(blocks * sizeof(u16));
    m->const_off = (u16*)malloc(blocks * sizeof(u16));
    m->code = (u8*)malloc(size);
    if (!m->instr_off || !m->const_off || !m->code) goto fail;
    for (u32 off = 0; off + 16 <= size;) {
        const u32 w0 = rsx_fp_read_word(uc + off), w1 = rsx_fp_read_word(uc + off + 4);
        const u32 w2 = rsx_fp_read_word(uc + off + 8), w3 = rsx_fp_read_word(uc + off + 12);
        m->instr_off[m->n_instr++] = (u16)off;
        off += 16;
        if ((w1 & 3u) == 2u || (w2 & 3u) == 2u || (w3 & 3u) == 2u) {
            if (w2 & (1u << 31)) goto fail;       /* branch: see above */
            if (off + 16 <= size) m->const_off[m->n_const++] = (u16)off;
            off += 16;
        }
        if (w0 & 1u) break;                       /* END */
    }
    static const u8 all[RSX_DSP_NUM_TEXTURES] = { 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1 };
    memcpy(m->code, uc, size);
    m->size = size;
    m->hash = rsx_fp_structural_hash(uc, size, 1469598103934665603ull);
    m->tex_units = rsx_fp_texture_units(uc, size);
    m->gamma_units = rsx_fp_texture_gamma_units(uc, size, all);
    m->expand_units = rsx_fp_texture_expand_units(uc, size, all);
    m->const_ok = rsx_fp_collect_constants(uc, size, &s_fp_memo_scratch) >= 0 &&
                  s_fp_memo_scratch.count == m->n_const;
    m->uc = uc;
    return m;
fail:
    free(m->instr_off); free(m->const_off); free(m->code);
    memset(m, 0, sizeof *m);
    return NULL;
}

/* The units of mask[] that are set, as a bit mask. */
static u32 eng_unit_bits(const u8 mask[RSX_DSP_NUM_TEXTURES])
{
    u32 bits = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++)
        if (mask[u]) bits |= 1u << u;
    return bits;
}

static int eng_guest_programs_ex(const u8** out_vp, u32* out_vp_instrs,
                                 const u8** out_fp, u32* out_fp_size,
                                 const eng_fp_memo** out_memo);

static int eng_guest_programs(const u8** out_vp, u32* out_vp_instrs,
                              const u8** out_fp, u32* out_fp_size)
{
    return eng_guest_programs_ex(out_vp, out_vp_instrs, out_fp, out_fp_size, NULL);
}

static int eng_guest_programs_ex(const u8** out_vp, u32* out_vp_instrs,
                                 const u8** out_fp, u32* out_fp_size,
                                 const eng_fp_memo** out_memo)
{
    const eng_fp_memo* memo = NULL;
    const u8* vp_uc = NULL;
    u32 vp_instrs = 0;
    const u32 start = rsx_dsp_vp_start(&g.rsx);
    if (start < RSX_DSP_VP_INSTR) {
        vp_uc = (const u8*)(g.rsx.vp + start * 4);
        vp_instrs = rsx_vp_program_size_instrs(
            vp_uc, (RSX_DSP_VP_INSTR - start) * 16u);
    }

    /* A zero SET_SHADER_PROGRAM is "none", not "the program at offset 0": the
     * register carries the location in its low two bits, so a real program can
     * never read back as zero. */
    const u8* fp_uc = NULL;
    u32 fp_size = 0;
    if (rsx_dsp_reg(&g.rsx, 0x08E4)) {
        u32 fp_loc = 0;
        const u32 fp_off = rsx_dsp_fragment_program(&g.rsx, &fp_loc);
        fp_uc = eng_guest_ptr(NULL, fp_loc, fp_off, 16);
        if (s_fp_memo_mode < 0) {
            const char* v = getenv("PORT_FP_MEMO");
            s_fp_memo_mode = !v ? 1 : !strcmp(v, "check") ? 2 : atoi(v) ? 1 : 0;
        }
        if (fp_uc && s_fp_memo_mode && (memo = eng_fp_memo_find(fp_uc)) != NULL &&
            eng_guest_ptr(NULL, fp_loc, fp_off, memo->size) == fp_uc) {
            fp_size = memo->size;
        } else {
            const u8* first = fp_uc;
            memo = NULL;
            fp_size = fp_uc ? rsx_fp_program_size(fp_uc, ENG_FP_MAX_BYTES) : 0;
            if (fp_size) fp_uc = eng_guest_ptr(NULL, fp_loc, fp_off, fp_size);
            if (!fp_uc) fp_size = 0;
            if (fp_size && fp_uc == first && s_fp_memo_mode)
                memo = eng_fp_memo_add(fp_uc, fp_size);
        }
    }

    if (out_vp) *out_vp = vp_uc;
    if (out_vp_instrs) *out_vp_instrs = vp_instrs;
    if (out_fp) *out_fp = fp_uc;
    if (out_fp_size) *out_fp_size = fp_size;
    if (out_memo) *out_memo = memo;
    return vp_instrs && fp_size;
}

/* The layout the active vertex program actually reads. An uncertain analysis
 * falls back to all sixteen registers (rsx_live_draw.c:3625-3643). */
static void eng_vertex_layout(rsx_vertex_layout_plan* layout)
{
    u32 mask = 0xFFFFu;
    const u8* uc = NULL;
    u32 instrs = 0;
    if (eng_guest_programs(&uc, &instrs, NULL, NULL)) {
        rsx_vp_input_analysis analysis = { 0xFFFFu, 0 };
        if (rsx_vp_analyze_inputs(uc, instrs * 16u, &analysis) == (int)instrs &&
            analysis.exact && analysis.input_mask)
            mask = analysis.input_mask;
    }
    rsx_vertex_layout_plan_init(layout, mask);
}

/* What a draw runs before a title has loaded programs of its own.
 *
 * The reference engine has no fallback and drops such a draw, because a title
 * always has both programs resident by the time it draws anything. A general
 * toolkit does not get to assume that: the host harness's fixed-function modes
 * are exactly this case, and so is the first frame of a title that clears and
 * flips before its first SET_TRANSFORM_PROGRAM. It is written in the same HLSL
 * shape the decompilers emit -- ATTRn inputs, the COLOR0/TEXCOORD varyings, the
 * VPConst block and the viewport epilogue -- so it goes through the one
 * pipeline_create the backend already implements rather than needing a second
 * entry point for a built-in shader.
 *
 * Vertex constant rows 0..3 are the transform when the guest programmed them
 * and identity when it did not: an all-zero matrix would collapse every vertex
 * onto the origin. */
static const char* const kEngFixedVS =
"struct VSInput {\n"
"    float4 a0:ATTR0;  float4 a1:ATTR1;  float4 a2:ATTR2;  float4 a3:ATTR3;\n"
"    float4 a4:ATTR4;  float4 a5:ATTR5;  float4 a6:ATTR6;  float4 a7:ATTR7;\n"
"    float4 a8:ATTR8;  float4 a9:ATTR9;  float4 a10:ATTR10; float4 a11:ATTR11;\n"
"    float4 a12:ATTR12; float4 a13:ATTR13; float4 a14:ATTR14; float4 a15:ATTR15;\n"
"};\n"
"struct VSOutput {\n"
"    float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1;\n"
"    float4 fog:FOG;\n"
"    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3;\n"
"    float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7;\n"
"    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n"
"};\n"
"cbuffer VPConst : register(b0) {\n"
"    float4 vp_c[512];\n"
"    float4 vp_posscale;\n"
"    float4 vp_posoffset;\n"
"};\n"
"VSOutput main(VSInput input) {\n"
"    float4 _p = float4(dot(vp_c[0], input.a0), dot(vp_c[1], input.a0),\n"
"                       dot(vp_c[2], input.a0), dot(vp_c[3], input.a0));\n"
"    float _m = dot(abs(vp_c[0]), 1.0) + dot(abs(vp_c[1]), 1.0)\n"
"             + dot(abs(vp_c[2]), 1.0) + dot(abs(vp_c[3]), 1.0);\n"
"    if (_m == 0.0) _p = input.a0;\n"
"    VSOutput Out;\n"
"    Out.pos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n"
"    Out.col0 = input.a3; Out.col1 = float4(0,0,0,1); Out.fog = (float4)0;\n"
"    Out.t0 = input.a8; Out.t1 = (float4)0; Out.t2 = (float4)0; Out.t3 = (float4)0;\n"
"    Out.t4 = (float4)0; Out.t5 = (float4)0; Out.t6 = (float4)0; Out.t7 = (float4)0;\n"
"    Out.t8 = (float4)0; Out.t9 = (float4)0;\n"
"    return Out;\n"
"}\n";

static const char* const kEngFixedPS =
"struct PSInput {\n"
"    float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1;\n"
"    float4 fog : FOG;\n"
"    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
"    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7;\n"
"};\n"
"float4 main(PSInput input) : SV_TARGET { return input.col0; }\n";

/* The texture units a translated pixel program samples. Every sampling call
 * the decompiler emits names its unit's sampler, rsx_samp[N], whatever the
 * texture's own spelling (rsx_tex[N] or, with a cube unit, rsx_texN); the
 * declaration's rsx_samp[16] is out of range and so not counted. */
static u32 eng_sampled_units(const char* ps)
{
    u32 mask = 0;
    for (const char* q = ps; (q = strstr(q, "rsx_samp[")) != NULL; q += 9) {
        const unsigned long u = strtoul(q + 9, NULL, 10);
        if (u < RSX_BE_MAX_TEXTURES) mask |= 1u << u;
    }
    return mask;
}

/* ---- native fragment programs (docs/RENDERER.md) ---------------------------
 * The guest fragment programs this engine draws with a shader of its own, by
 * the program's structural hash (constants left out, so the same for both
 * editions). The program's constants stay the game's: C[i] is what this
 * engine collects from the program (g.fp_constants) at draw time, the
 * textures are the units the game bound. The 2D and full-screen ones are
 * written by hand. The 3D scene's are the game's own programs, transcribed
 * from this engine's translation and checked against it, so they are
 * generated on your machine from your game's shader dumps
 * (scripts/shaders/make_tables.py -> src/native/, never published) and
 * included when present. A program not in the table is drawn with the
 * translation.
 *
 * PORT_NATIVE_SHADERS=1 (or the native pass, PORT_NATIVE_PASS, on and this
 * unset) draws every pipeline whose program is in the table with it;
 * PORT_NATIVE_SHADERS=0 or PORT_NATIVE_PROGRAMS=none keeps the translation,
 * and PORT_NATIVE_PROGRAMS=<names> limits the table to the programs whose
 * name contains one of them. */
typedef struct {
    u64 fp_hash;
    const char* name;
    const char* body;          /* sets o.t0 .. o.t<targets - 1> */
    u8 targets;
    u8 ctrl;                   /* SHADER_CONTROL & 0x4E it was written for, 0xFF any */
    u16 constants;             /* the program's constant count, 0 any */
} eng_native_program;

static const eng_native_program kEngNativePrograms[] = {
    { 0xb232746bc7864749ull, "sprite: texture x colour", "o.t0 = S(0, uv) * col;", 1, 0xFF, 0 },
    { 0xb9a97ce6812306ebull, "sprite: colour", "o.t0 = col;", 1, 0xFF, 0 },
    { 0x0a9d5f2af539481full, "sprite: texture-darkened colour",
      "const float4 tex = S(0, uv);\n"
      "    o.t0 = float4((tex.a - tex.rgb * tex.a) * (col.rgb * col.a), tex.a * col.a);\n"
      "    o.t1 = tex;", 2, 0xFF, 0 },
    { 0x0a5f2826bc7492d5ull, "copy: texture", "o.t0 = S(0, uv);", 1, 0xFF, 0 },
    { 0x4aee957cd2006214ull, "bloom: bright pass",
      "const float3 b = saturate(S(0, uv).rgb - C[0].x);\n"
      "    const float keep = (b.x != C[2].x) * (b.y != C[3].x) * (b.z != C[4].x);\n"
      "    o.t0 = float4(b * keep, C[1].y);", 1, 0xFF, 0 },
    { 0xeb9e84f065412dacull, "bloom: 4-tap downsample",
      "o.t0 = (S(0, uv + C[0].xy) + S(0, uv + C[1].zw) + S(0, uv - C[2].zw) + S(0, uv - C[3].xy)) / 4.0;", 1, 0xFF, 0 },
    { 0x38d60a2ecfc7e46full, "bloom: combine",
      "float3 c = S(0, uv).rgb * C[2].x + S(1, uv).rgb * C[0].y;\n"
      "    c = c * C[4].w + (C[1].x * C[3].w + C[3].xyz);\n"
      "    o.t0 = float4(c + C[6].x, C[5].x);", 1, 0xFF, 0 },
    { 0xfc192b89a2eade06ull, "depth of field: blur factor",
      "const float d = S(1, uv).x;\n"
      "    const float tn = saturate((d - C[1].x) / (C[0].y - C[0].x));\n"
      "    const float tf = saturate((d - C[1].z) / (C[0].w - C[0].z));\n"
      "    const float nearer = tn * tn * (C[2].x - 2.0 * tn), farther = tf * tf * (C[3].x - 2.0 * tf);\n"
      "    o.t0 = float4(S(0, uv).rgb, farther * C[5].y + C[4].x * (1.0 - nearer));", 1, 0xFF, 0 },
    { 0x9e5442311c2e6b9full, "depth of field: 4-tap downsample",
      "o.t0 = (S(0, uv + C[0].xy) + S(0, uv + C[1].zw) + S(0, uv + C[2].xy) + S(0, uv + C[3].zw)) / 4.0;", 1, 0xFF, 0 },
    { 0x95e5e66b86551caeull, "depth of field: blend",
      "const float4 sharp = S(0, uv);\n"
      "    o.t0 = float4(lerp(sharp.rgb, S(1, uv).rgb, sharp.a), C[0].x);", 1, 0xFF, 0 },
    /* 13 taps: offset C[i].xy, weight C[j].z, as the game pairs them */
    { 0xe721c77062f5c3b6ull, "gauss 5x5",
      "static const int2 tap[13] = { int2(0, 6), int2(3, 5), int2(7, 8), int2(1, 9), int2(10, 12), int2(11, 13),\n"
      "        int2(2, 14), int2(15, 17), int2(16, 18), int2(19, 21), int2(20, 22), int2(4, 23), int2(24, 25) };\n"
      "    float3 sum = (float3)0;\n"
      "    [unroll] for (int i = 0; i < 13; i++) sum += S(0, uv + C[tap[i].x].xy).rgb * C[tap[i].y].z;\n"
      "    o.t0 = float4(sum, S(0, uv + C[2].xy).a);", 1, 0xFF, 0 },
    /* up to 16 samples towards the centre (C[1].x, C[3].x), C[0].x of them */
    { 0xa2f8fe6ed13c85adull, "radial blur",
      "const float2 dir = (float2(C[1].x, C[3].x) - uv) * C[6].x;\n"
      "    float3 sum = (float3)0;\n"
      "    [unroll] for (int k = 0; k < 16; k++) sum += S(0, uv + dir * k).rgb * (float)(C[0].x >= k + 1);\n"
      "    o.t0 = float4(sum / C[32].x * C[33].x + S(0, uv).rgb * (1.0 - C[13].x), C[34].y);", 1, 0xFF, 0 },
    /* FXAA 3.11, console variant: luma in green, the game's offsets (C[0],
     * C[2]), direction scales (C[7], C[9], C[12], C[14]), sharpness C[11].z,
     * threshold C[17].w and level-of-detail constants */
    { 0xcb6f65c49800f61dull, "fxaa",
      "const float lumaNw = L(float2(uv.x - C[0].x, uv.y - C[0].y), C[1].x).y;\n"
      "    const float lumaSe = L(uv + C[2].xy, C[3].x).y;\n"
      "    const float lumaSw = L(float2(uv.x - C[0].x, uv.y + C[2].y), C[4].x).y;\n"
      "    const float lumaNe = L(float2(uv.x + C[2].x, uv.y - C[0].y), C[5].x).y + C[6].x;\n"
      "    const float swMinusNe = lumaSw - lumaNe;\n"
      "    float2 dir = float2(lumaSe + (swMinusNe - lumaNw), (swMinusNe + lumaNw) - lumaSe);\n"
      "    dir = abs(dir) > 0.0 ? dir / sqrt(abs(dot(dir, dir))) : (float2)0;\n"
      "    const float4 rgbyA = (L(uv - dir * C[7].xy, C[8].x) + L(uv + dir * C[9].xy, C[10].x)) / 2.0;\n"
      "    const float2 dir2 = dir / (min(abs(dir.x), abs(dir.y)) * C[11].z);\n"
      "    const float4 rgbyB = (rgbyA + (L(uv - dir2 * C[12].zw, C[13].x) + L(uv + dir2 * C[14].zw, C[15].x)) / 2.0) / 2.0;\n"
      "    const float lumaMin = min(min(lumaSw, lumaNw), min(lumaNe, lumaSe));\n"
      "    const float lumaMax = max(max(lumaSw, lumaNw), max(lumaNe, lumaSe));\n"
      "    const float4 rgbyM = L(uv, C[16].x);\n"
      "    const float rangeM = max(lumaMax, rgbyM.y) - min(lumaMin, rgbyM.y);\n"
      "    const float twoTap = saturate((float)(rgbyB.y < lumaMin) + (float)(rgbyB.y > lumaMax));\n"
      "    const float earlyExit = (float)(rangeM / C[17].w < lumaMax);\n"
      "    const float4 chosen = rgbyA * twoTap + rgbyB * (float)(twoTap == C[18].x);\n"
      "    o.t0 = chosen * (float)(earlyExit == C[19].x) + rgbyM * earlyExit;", 1, 0xFF, 0 },
#if __has_include("../../src/native/rsx_native_programs.inc")
#include "../../src/native/rsx_native_programs.inc"
#endif
};
#define ENG_NATIVE_PROGRAMS (sizeof kEngNativePrograms / sizeof kEngNativePrograms[0])

static const char* eng_native_alpha_test(const rsx_be_render_state* rs)
{
    if (!rs->alpha_test_enable) return "true";
    switch (rs->alpha_func) {
    case 0x0200u: return "false";
    case 0x0201u: return "a < ref";
    case 0x0202u: return "a == ref";
    case 0x0203u: return "a <= ref";
    case 0x0204u: return "a > ref";
    case 0x0205u: return "a != ref";
    case 0x0206u: return "a >= ref";
    default:      return "true";
    }
}

/* PORT_NATIVE_PROGRAMS: is the program named in the list (a comma-separated
 * list of words; the name contains one of them)? */
static int eng_native_listed(const char* only, const char* name)
{
    while (*only) {
        const size_t n = strcspn(only, ",");
        char word[64];
        if (n && n < sizeof word) {
            memcpy(word, only, n);
            word[n] = 0;
            if (strstr(name, word)) return 1;
        }
        only += n;
        if (*only == ',') only++;
    }
    return 0;
}

/* The program's index in the table, ENG_NATIVE_PROGRAMS when it has none
 * (or PORT_NATIVE_PROGRAMS leaves it out). */
static u32 eng_native_find(u64 fp_hash)
{
    static const char* only;
    static int only_read;
    if (!only_read) { only = getenv("PORT_NATIVE_PROGRAMS"); only_read = 1; }
    if (!fp_hash || (only && !strcmp(only, "none"))) return ENG_NATIVE_PROGRAMS;
    u32 i = 0;
    while (i < ENG_NATIVE_PROGRAMS && kEngNativePrograms[i].fp_hash != fp_hash) i++;
    if (i < ENG_NATIVE_PROGRAMS && only && !eng_native_listed(only, kEngNativePrograms[i].name)) return ENG_NATIVE_PROGRAMS;
    return i;
}

static int eng_native_shaders_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("PORT_NATIVE_SHADERS");
        const char* pass = getenv("PORT_NATIVE_PASS");
        on = e ? (atoi(e) != 0) : (pass && *pass && strcmp(pass, "off") != 0);
        if (on) fprintf(stderr, "[native-shaders] on: %u programs\n", (unsigned)ENG_NATIVE_PROGRAMS);
    }
    return on;
}

/* The units a native program fetches as cube maps: CU<u>( in its body. */
static u32 eng_native_cubes(const eng_native_program* p)
{
    u32 mask = 0;
    for (const char* q = p->body; (q = strstr(q, "CU")) != NULL; q += 2) {
        char* end;
        const unsigned long u = strtoul(q + 2, &end, 10);
        if (end != q + 2 && *end == '(' && u < RSX_BE_MAX_TEXTURES) mask |= 1u << u;
    }
    return mask;
}

/* The pixel shader for a native program: the translation's interface (the
 * same inputs, texture and sampler arrays, constant buffer), the fetch
 * helpers for the units it samples, the body, then the NaN guard on every
 * target and the alpha test, as the translation applies them. A unit in
 * shadow_mask compares against its depth texture the way the translation
 * does (rsx_fp_decompiler.c, fp_shadow_helper). With a cube unit every
 * texture is declared by itself, as the translation does: the backend binds
 * those pipelines through another layout. Returns 0 when it does not
 * fit in cap. */
static int eng_native_ps(char* out, size_t cap, const eng_native_program* p, u32 nslots, u32 units,
                         const rsx_fp_shadow_desc* shadow, u32 shadow_mask, const rsx_be_render_state* rs)
{
    static const char* const cmp[8] = { "0.0", "reference < depth", "reference == depth",
        "reference <= depth", "reference > depth", "reference != depth", "reference >= depth", "1.0" };
    const u32 cubes = eng_native_cubes(p);
    size_t n = 0;
#define ENG_PS_PUT(...) do { const int k_ = snprintf(out + n, cap - n, __VA_ARGS__); \
        if (k_ < 0 || (size_t)k_ >= cap - n) return 0; n += (size_t)k_; } while (0)
    ENG_PS_PUT("struct PSInput {\n"
        "    float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1;\n"
        "    float4 fog : FOG;\n"
        "    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
        "    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7;\n"
        "    float4 tc8:TEXCOORD8; float4 tc9:TEXCOORD9;\n"
        "};\n"
        "#ifdef RSX_FRAGCOORD_W_IS_RCP\n#define _rsx_inv_w(p) ((p).w)\n#else\n#define _rsx_inv_w(p) (1.0 / (p).w)\n#endif\n");
    if (!cubes) ENG_PS_PUT("Texture2D    rsx_tex[16] : register(t0);\n");
    for (u32 u = 0; cubes && u < 16; u++)
        ENG_PS_PUT("%s rsx_tex%u : register(t%u);\n", (cubes >> u) & 1u ? "TextureCube" : "Texture2D  ", u, u);
    ENG_PS_PUT("SamplerState rsx_samp[16] : register(s0);\n"
        "cbuffer PSConstants : register(b1) { float4 C[%u]; float4 fp_alpha; };\n"
        "#define S(u, p) %s.Sample(rsx_samp[u], (p))\n"
        "#define L(p, lod) %s.SampleLevel(rsx_samp[0], (p), (lod))\n"
        "#define IP(t) (input.t * _rsx_inv_w(input.position))\n",
        nslots, cubes ? "rsx_tex##u" : "rsx_tex[u]", cubes ? "rsx_tex0" : "rsx_tex[0]");
    for (u32 u = 0; u < 16; u++) {
        if (!(units & (1u << u))) continue;
        char tex[16];
        snprintf(tex, sizeof tex, cubes ? "rsx_tex%u" : "rsx_tex[%u]", u);
        if (cubes & (1u << u)) {
            ENG_PS_PUT("float4 CU%u(float3 c) { return %s.Sample(rsx_samp[%u], c); }\n", u, tex, u);
            continue;
        }
        if (shadow && (shadow_mask & (1u << u))) {
            const rsx_fp_shadow_desc* d = &shadow[u];
            ENG_PS_PUT("float _cmp%u(float reference, float depth) { return (float)(%s); }\n"
                       "float4 _shadow%u(float3 c) {\n    float reference = saturate(c.z);\n", u, cmp[d->func & 7u], u);
            if (d->linear || d->unnormalized)
                ENG_PS_PUT("    uint width, height; %s.GetDimensions(width, height);\n"
                           "    float2 size = float2(width, height);\n", tex);
            ENG_PS_PUT(d->unnormalized ? "    float2 uv = c.xy / size;\n" : "    float2 uv = c.xy;\n");
            if (!d->linear)
                ENG_PS_PUT("    return (float4)_cmp%u(reference, %s.SampleLevel(rsx_samp[%u], uv, 0.0).r);\n}\n", u, tex, u);
            else {
                ENG_PS_PUT("    float2 position = uv * size - 0.5;\n"
                           "    float2 base = floor(position), f = position - base;\n");
                for (u32 tap = 0; tap < 4; tap++)
                    ENG_PS_PUT("    float c%u = _cmp%u(reference, %s.SampleLevel(rsx_samp[%u], (base + float2(%s, %s)) / size, 0.0).r);\n",
                               tap, u, tex, u, (tap & 1) ? "1.5" : "0.5", (tap & 2) ? "1.5" : "0.5");
                ENG_PS_PUT("    return (float4)lerp(lerp(c0, c1, f.x), lerp(c2, c3, f.x), f.y);\n}\n");
            }
            ENG_PS_PUT("float4 T%u(float4 c) { return _shadow%u(c.xyz); }\n"
                       "float4 TP%u(float4 c) { return _shadow%u(c.xyz / c.w); }\n", u, u, u, u);
        } else {
            ENG_PS_PUT("float4 T%u(float4 c) { return %s.Sample(rsx_samp[%u], c.xy); }\n"
                       "float4 TP%u(float4 c) { return %s.Sample(rsx_samp[%u], c.xy / c.w); }\n",
                       u, tex, u, u, tex, u);
        }
        ENG_PS_PUT("float4 SL%u(float2 c, float l) { return %s.SampleLevel(rsx_samp[%u], c, l); }\n", u, tex, u);
    }
    ENG_PS_PUT("struct PSOutput {");
    for (u32 t = 0; t < p->targets; t++) ENG_PS_PUT(" float4 t%u : SV_TARGET%u;", t, t);
    ENG_PS_PUT(" };\n"
        "PSOutput main(PSInput input) {\n"
        "    const float4 col = saturate(input.col0);\n"
        "    const float2 uv = input.tc0.xy;\n"
        "    PSOutput o;\n"
        "    %s\n", p->body);
    for (u32 t = 0; t < p->targets; t++) ENG_PS_PUT("    o.t%u = (o.t%u == o.t%u) ? o.t%u : (float4)0;\n", t, t, t, t);
    ENG_PS_PUT("    const float a = o.t0.a, ref = fp_alpha.x;\n"
        "    if (!(%s)) discard;\n"
        "    return o;\n}\n", eng_native_alpha_test(rs));
#undef ENG_PS_PUT
    return 1;
}

/* ---- native vertex programs ------------------------------------------------
 * The same for the guest vertex programs, by the hash of their ucode
 * (eng_vp_hash; a vertex program has no inline constants): each body is the
 * program as this engine's translation computes it, transcribed and checked
 * against it like the fragment ones (generated locally:
 * src/native/rsx_native_vertex_programs.inc). The
 * template supplies in0..in15 (an attribute the layout does not carry reads
 * as (0, 0, 0, 1), as in the translation), the output registers o[0..15]
 * starting at (0, 0, 0, 1), the NV40 multiply (vp_mul: 0 times anything is
 * 0) and its dot products, VT<u> for a vertex-texture fetch (zero when the
 * unit is not bound as one), and the translation's output map with the
 * viewport epilogue. Same switches as the fragment programs. */
typedef struct {
    u64 vp_hash;
    const char* name;
    const char* body;          /* sets o[n] for every output register it writes */
} eng_native_vertex_program;

static const eng_native_vertex_program kEngNativeVertexPrograms[] = {
#if __has_include("../../src/native/rsx_native_vertex_programs.inc")
#include "../../src/native/rsx_native_vertex_programs.inc"
#endif
    { 0, NULL, NULL }
};
#define ENG_NATIVE_VERTEX_PROGRAMS (sizeof kEngNativeVertexPrograms / sizeof kEngNativeVertexPrograms[0] - 1u)

static u64 eng_vp_hash(const u8* vp_uc, u32 vp_instrs)
{
    return vp_uc && vp_instrs ? eng_hash_words(vp_uc, vp_instrs * 16u, 1469598103934665603ull) : 0;
}

static u32 eng_native_vertex_find(u64 vp_hash)
{
    static const char* only;
    static int only_read;
    if (!only_read) { only = getenv("PORT_NATIVE_PROGRAMS"); only_read = 1; }
    if (!vp_hash || (only && !strcmp(only, "none"))) return ENG_NATIVE_VERTEX_PROGRAMS;
    u32 i = 0;
    while (i < ENG_NATIVE_VERTEX_PROGRAMS && kEngNativeVertexPrograms[i].vp_hash != vp_hash) i++;
    if (i < ENG_NATIVE_VERTEX_PROGRAMS && only && !eng_native_listed(only, kEngNativeVertexPrograms[i].name))
        return ENG_NATIVE_VERTEX_PROGRAMS;
    return i;
}

/* The vertex shader for a native vertex program and this pipeline's input
 * layout and vertex-texture units. Returns 0 when it does not fit in cap. */
static int eng_native_vs(char* out, size_t cap, const eng_native_vertex_program* p, u32 input_mask, u32 vtex_mask)
{
    size_t n = 0;
#define ENG_VS_PUT(...) do { const int k_ = snprintf(out + n, cap - n, __VA_ARGS__); \
        if (k_ < 0 || (size_t)k_ >= cap - n) return 0; n += (size_t)k_; } while (0)
    ENG_VS_PUT("struct VSInput {\n");
    if (!(input_mask & 0xFFFFu)) ENG_VS_PUT("    uint vertex_id:SV_VertexID;\n");
    for (u32 a = 0; a < 16; a++) if (input_mask & (1u << a)) ENG_VS_PUT("    float4 a%u:ATTR%u;\n", a, a);
    ENG_VS_PUT("};\n"
        "struct VSOutput {\n"
        "    float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1;\n"
        "    float4 fog:FOG;\n"
        "    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3;\n"
        "    float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7;\n"
        "    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n"
        "};\n"
        "cbuffer VPConst : register(b0) {\n"
        "    float4 vp_c[512];\n"
        "    float4 vp_posscale;\n"
        "    float4 vp_posoffset;\n"
        "};\n"
        "float vp_mul1(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }\n"
        "float2 vp_mul(float2 a, float2 b) { return float2(vp_mul1(a.x, b.x), vp_mul1(a.y, b.y)); }\n"
        "float3 vp_mul(float3 a, float3 b) { return float3(vp_mul1(a.x, b.x), vp_mul1(a.y, b.y), vp_mul1(a.z, b.z)); }\n"
        "float4 vp_mul(float4 a, float4 b) { return float4(vp_mul1(a.x, b.x), vp_mul1(a.y, b.y), vp_mul1(a.z, b.z), vp_mul1(a.w, b.w)); }\n"
        "float vp_dot3(float3 a, float3 b) { float3 m = vp_mul(a, b); return m.x + m.y + m.z; }\n"
        "float vp_dot4(float4 a, float4 b) { float4 m = vp_mul(a, b); return m.x + m.y + m.z + m.w; }\n");
    for (u32 u = 0; u < 4; u++) {
        if (vtex_mask & (1u << u))
            ENG_VS_PUT("Texture2D rsx_vtex%u : register(t%u);\nSamplerState rsx_vsamp%u : register(s%u);\n"
                       "float4 VT%u(float4 c) { return rsx_vtex%u.SampleLevel(rsx_vsamp%u, c.xy, 0.0); }\n",
                       u, 16u + u, u, u, u, u, u);
        else
            ENG_VS_PUT("float4 VT%u(float4 c) { return float4(0, 0, 0, 0); }\n", u);
    }
    ENG_VS_PUT("VSOutput main(VSInput input) {\n");
    for (u32 a = 0; a < 16; a++) {
        if (input_mask & (1u << a)) ENG_VS_PUT("    const float4 in%u = input.a%u;\n", a, a);
        else ENG_VS_PUT("    const float4 in%u = float4(0, 0, 0, 1);\n", a);
    }
    ENG_VS_PUT("    float4 o[16];\n"
        "    [unroll] for (int _j = 0; _j < 16; _j++) o[_j] = float4(0, 0, 0, 1);\n"
        "    %s\n"
        "    VSOutput Out;\n"
        "    const float4 _p = o[0];\n"
        "    Out.pos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n"
        "    Out.col0 = o[1]; Out.col1 = o[2]; Out.fog = o[5].xxxx;\n"
        "    Out.t0 = o[7]; Out.t1 = o[8]; Out.t2 = o[9]; Out.t3 = o[10];\n"
        "    Out.t4 = o[11]; Out.t5 = o[12]; Out.t6 = o[13]; Out.t7 = o[14];\n"
        "    Out.t8 = o[15]; Out.t9 = o[6];\n"
        "    return Out;\n"
        "}\n", p->body);
#undef ENG_VS_PUT
    return 1;
}

/* The last pipeline eng_pipeline_get returned: 1 + its native program, or 0. */
static u16 s_last_native, s_last_native_vs;
static u64 s_last_vp_hash;

/* " <hash> <draws>;" for every native program drawn, in one message: a line
 * printed in pieces gets other threads' messages inside it. */
static void eng_native_list(const char* what, const u32* counts, u32 n, int vertex)
{
    static char text[8192];
    size_t len = 0;
    text[0] = 0;
    for (u32 i = 0; i < n && len + 40u < sizeof text; i++) {
        if (!counts[i]) continue;
        const u64 h = vertex ? kEngNativeVertexPrograms[i].vp_hash : kEngNativePrograms[i].fp_hash;
        len += (size_t)snprintf(text + len, sizeof text - len, "%s%016llx %u", len ? "; " : "",
                                (unsigned long long)h, counts[i]);
    }
    if (len) fprintf(stderr, "[native-shaders] %s by program: %s\n", what, text);
}

/* PORT_NATIVE_DEBUG (any value): every 20000 draws of the engine, how many
 * drew with each native program and which programs went by translation; and
 * the first draw of each native program at once, since the draws after the
 * last whole 20000 are never reported. */
static void eng_native_shader_stats(u64 fp_hash)
{
    static int on = -1;
    if (on < 0) on = getenv("PORT_NATIVE_DEBUG") != NULL && eng_native_shaders_on();
    if (!on || !fp_hash) return;
    static u32 by_program[ENG_NATIVE_PROGRAMS + 1], by_vertex[ENG_NATIVE_VERTEX_PROGRAMS + 1], draws, vs_native;
    static unsigned char seen[ENG_NATIVE_PROGRAMS + 1], seen_vs[ENG_NATIVE_VERTEX_PROGRAMS + 1];
    static u64 tr_hash[48], tv_hash[48];
    static u32 tv_count[48], tv_n;
    if (!s_last_native_vs) {
        u32 i = 0;
        while (i < tv_n && tv_hash[i] != s_last_vp_hash) i++;
        if (i == tv_n && tv_n < 48) { tv_hash[tv_n] = s_last_vp_hash; tv_count[tv_n++] = 0; }
        if (i < tv_n) tv_count[i]++;
    }
    if (s_last_native_vs) {
        const u32 v = s_last_native_vs - 1u;
        vs_native++;
        by_vertex[v]++;
        if (!seen_vs[v]) {
            seen_vs[v] = 1;
            fprintf(stderr, "[native-shaders] first draw: vertex %016llx\n", (unsigned long long)kEngNativeVertexPrograms[v].vp_hash);
        }
    }
    if (s_last_native && !seen[s_last_native - 1u]) {
        seen[s_last_native - 1u] = 1;
        fprintf(stderr, "[native-shaders] first draw: pixel %016llx\n", (unsigned long long)kEngNativePrograms[s_last_native - 1u].fp_hash);
    }
    static u32 tr_count[48], tr_n;
    by_program[s_last_native ? s_last_native - 1u : ENG_NATIVE_PROGRAMS]++;
    if (!s_last_native) {
        u32 i = 0;
        while (i < tr_n && tr_hash[i] != fp_hash) i++;
        if (i == tr_n && tr_n < 48) { tr_hash[tr_n] = fp_hash; tr_count[tr_n++] = 0; }
        if (i < tr_n) tr_count[i]++;
    }
    if (++draws < 20000u) return;
    u32 native = 0;
    for (u32 i = 0; i < ENG_NATIVE_PROGRAMS; i++) native += by_program[i];
    fprintf(stderr, "[native-shaders] %u draws: vertex %u native; pixel %u native, %u by translation", draws,
            vs_native, native, by_program[ENG_NATIVE_PROGRAMS]);
    for (u32 i = 0; i < tr_n; i++)
        fprintf(stderr, "%s %016llx %u", i ? ";" : " (", (unsigned long long)tr_hash[i], tr_count[i]);
    fprintf(stderr, "%s\n", tr_n ? ")" : "");
    for (u32 i = 0; i < tv_n; i++)
        fprintf(stderr, "[native-shaders] vertex by translation: %016llx %u\n", (unsigned long long)tv_hash[i], tv_count[i]);
    eng_native_list("pixel", by_program, ENG_NATIVE_PROGRAMS, 0);
    eng_native_list("vertex", by_vertex, ENG_NATIVE_VERTEX_PROGRAMS, 1);
    memset(by_program, 0, sizeof by_program);
    memset(by_vertex, 0, sizeof by_vertex);
    draws = tr_n = tv_n = vs_native = 0;
}

/* The pipeline for this draw, built once per distinct key. A negative result
 * is cached too (handle 0), so a program pair that will not translate is not
 * retried on every draw of every frame. `out_tex_used` gets the units the
 * pixel program samples: all of them for the built-in pair, which keeps
 * every enabled unit bound as before. */
/* Up to 16 comma-separated hex hashes from an environment variable. */
static u32 eng_parse_hash_list(const char* name, u64 out[16])
{
    const char* e = getenv(name);
    u32 n = 0;
    while (e && *e && n < 16) {
        char* end;
        const u64 v = strtoull(e, &end, 16);
        if (end == e) break;
        if (v) out[n++] = v;
        if (*end != ',') break;
        e = end + 1;
    }
    return n;
}

/* The per-draw fragment-program debug knobs; nonzero drops the draw.
 *
 * RSX_ENGINE_SKIP_FP=<hex>[,<hex>...] drops every draw through those
 * fragment programs: which pass paints a wrong smear, halo or black band is
 * found by removing passes one at a time.
 *
 * RSX_ENGINE_REGDUMP_FP=<hex>[,<hex>...] prints the non-zero words of the
 * whole RSX register file at the first draw through each of those programs,
 * so the state of a broken pass can be diffed register by register against a
 * working one -- which state it sets that the engine does not honour. */
static int eng_debug_fp(u64 fp_hash, u32 pipeline)
{
    static int init;
    static u64 skip[16], dump[16];
    static u32 n_skip, n_dump, dumped;
    if (!init) {
        init = 1;
        n_skip = eng_parse_hash_list("RSX_ENGINE_SKIP_FP", skip);
        n_dump = eng_parse_hash_list("RSX_ENGINE_REGDUMP_FP", dump);
    }
    for (u32 i = 0; i < n_dump; i++) {
        if (dump[i] != fp_hash || (dumped & (1u << i))) continue;
        dumped |= 1u << i;
        fprintf(stderr, "[rsx regdump] fp %016llx pipe %u frame %u begin\n",
                (unsigned long long)fp_hash, pipeline, g.frames);
        for (u32 r = 0; r < RSX_DSP_NUM_REGS; r++)
            if (g.rsx.regs[r])
                fprintf(stderr, "[rsx regdump] 0x%04X = 0x%08X\n", r * 4u, g.rsx.regs[r]);
        fprintf(stderr, "[rsx regdump] fp %016llx end\n", (unsigned long long)fp_hash);
    }
    for (u32 i = 0; i < n_skip; i++)
        if (skip[i] == fp_hash) return 1;
    return 0;
}

/* A guest fragment program's name for the debug knobs: its structural hash
 * (inline constants excluded) seeded with the FNV offset basis, the value
 * RSX_FP_DEBUG matches in the decompiler. Unlike a backend pipeline handle it
 * does not depend on the order programs are first drawn in, so a program
 * found in one run is named the same in the next. 0 for the built-in one. */
static u64 eng_fp_debug_hash(const u8* fp_uc, u32 fp_size)
{
    return fp_uc && fp_size
        ? rsx_fp_structural_hash(fp_uc, fp_size, 1469598103934665603ull) : 0;
}

/* PORT_FP_MEMO=check: every memo hit against the SDK walks it replaces. */
static void eng_fp_memo_check(const eng_fp_memo* m, const u8* uc, u32 size,
                              const u8 gamma_masks[RSX_DSP_NUM_TEXTURES],
                              const u8 expand_masks[RSX_DSP_NUM_TEXTURES],
                              u32 sampled, u32 gamma, u32 expand)
{
    static u32 hits, bad;
    const int ok = rsx_fp_program_size(uc, ENG_FP_MAX_BYTES) == size &&
        rsx_fp_structural_hash(uc, size, 1469598103934665603ull) == m->hash &&
        rsx_fp_texture_units(uc, size) == sampled &&
        rsx_fp_texture_gamma_units(uc, size, gamma_masks) == gamma &&
        rsx_fp_texture_expand_units(uc, size, expand_masks) == expand &&
        rsx_fp_collect_constants(uc, size, &s_fp_memo_scratch) == (int)g.fp_constants.count &&
        !memcmp(s_fp_memo_scratch.values, g.fp_constants.values, g.fp_constants.count * 16u);
    if (!ok && bad++ < 16)
        fprintf(stderr, "[fp-memo] MISMATCH program %016llx size %u\n", (unsigned long long)m->hash, size);
    if (++hits % 100000u == 0)
        fprintf(stderr, "[fp-memo] check: %u hits, %u mismatches\n", hits, bad);
}

static u32 eng_pipeline_get(const rsx_vertex_layout_plan* layout,
                            const rsx_be_render_state* rs,
                            rsx_be_format rt_fmt, u32 rt_count, int* out_fixed,
                            u32* out_tex_used, u64* out_fp_hash)
{
    *out_fixed = 1;
    *out_tex_used = 0;
    *out_fp_hash = 0;
    const u8* vp_uc = NULL;
    const u8* fp_uc = NULL;
    u32 vp_instrs = 0, fp_size = 0;
    const eng_fp_memo* memo = NULL;
    /* No resident program pair means the built-in one; see kEngFixedVS. */
    const int fixed = !eng_guest_programs_ex(&vp_uc, &vp_instrs, &fp_uc, &fp_size, &memo);

    const u32 fp_ctrl  = rsx_dsp_shader_control(&g.rsx);
    const u32 srgb_output = !fixed && rsx_fp_srgb_output_enabled(
        rsx_dsp_reg(&g.rsx, 0x1FECu), fp_ctrl,
        rsx_dsp_reg(&g.rsx, 0x0208u) & 0x1Fu);
    const u32 cube_mask = eng_cube_mask();
    const u32 vol_mask = eng_volume_mask();
    const u32 vtex_mask = eng_vtex_mask();
    rsx_fp_shadow_desc shadow[RSX_DSP_NUM_TEXTURES] = {{0}};
    u32 shadow_mask = 0;
    const u32 sampled_units = fixed ? 0 : memo ? memo->tex_units : rsx_fp_texture_units(fp_uc, fp_size);
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        if (!(sampled_units & (1u << u))) continue;
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        rsx_fp_shadow_desc_from_texture(&shadow[u], t.format, t.dimension,
            t.cubemap, t.mipmaps, t.filter, t.wrap, t.control0);
        if (shadow[u].enabled) shadow_mask |= 1u << u;
        if (shadow[u].enabled && eng_shadow_reverse()) {
            /* LESS<->GREATER, LEQUAL<->GEQUAL; NEVER/EQUAL/NOTEQUAL/ALWAYS keep. */
            static const u8 reversed[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };
            shadow[u].func = reversed[shadow[u].func & 7u];
        }
    }
    u8 gamma_masks[RSX_DSP_NUM_TEXTURES] = {0};
    if (!fixed) for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u) {
        rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
        if (t.enabled) gamma_masks[u] = rsx_texture_gamma_mask(t.format, t.remap, t.filter, t.wrap);
    }
    const u32 gamma_units = fixed ? 0 : memo ? memo->gamma_units & eng_unit_bits(gamma_masks)
                                             : rsx_fp_texture_gamma_units(fp_uc, fp_size, gamma_masks);
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u)
        if (!(gamma_units & (1u << u))) gamma_masks[u] = 0;
    /* Texture sign expansion: SET_TEXTURE_ADDRESS's UNSIGNED_REMAP_BIASED
     * asks that every fetch come back re-centred to -1..1. Same rule as
     * gamma: only units the program samples count. */
    u8 expand_masks[RSX_DSP_NUM_TEXTURES] = {0};
    if (!fixed) for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u) {
        rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
        if (t.enabled) expand_masks[u] = rsx_texture_expand_mask(t.format, t.remap, t.filter, t.wrap);
    }
    const u32 expand_units = fixed ? 0 : memo ? memo->expand_units & eng_unit_bits(expand_masks)
                                              : rsx_fp_texture_expand_units(fp_uc, fp_size, expand_masks);
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u)
        if (!(expand_units & (1u << u))) expand_masks[u] = 0;

    u32 unnorm_dim[RSX_DSP_NUM_TEXTURES][2];
    /* Shadow helpers normalize against the bound resource themselves. Only
     * sampled ordinary UN units need baked dimensions or cache identity. */
    const u32 unnorm_mask = eng_unnorm_units(unnorm_dim) &
        (fixed ? 0xFFFFu : sampled_units) & ~shadow_mask;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++)
        if (!(unnorm_mask & (1u << u)))
            unnorm_dim[u][0] = unnorm_dim[u][1] = 0;

    /* Only the first count slots are ever read (sink_end, pipeline creation),
     * so a memoised program fills just those instead of clearing 32 KB. */
    if (fixed) {
        g.fp_constants.count = 0;
    } else if (memo) {
        if (!memo->const_ok) return 0;
        for (u32 i = 0; i < memo->n_const; i++)
            for (u32 c = 0; c < 4; c++)
                g.fp_constants.values[i][c] = rsx_fp_sanitize_constant_word(
                    rsx_fp_read_word(fp_uc + memo->const_off[i] + c * 4u));
        g.fp_constants.count = memo->n_const;
    } else if (rsx_fp_collect_constants(fp_uc, fp_size, &g.fp_constants) < 0) {
        return 0;
    }
    if (memo && s_fp_memo_mode == 2) eng_fp_memo_check(memo, fp_uc, fp_size, gamma_masks, expand_masks,
                                                       sampled_units, gamma_units, expand_units);

    /* Identity: the vertex program's own bytes, the fragment program's
     * STRUCTURE (its inline constants are hoisted into the buffered block, so
     * a constant change must not be a new pipeline), the export-width bit of
     * SHADER_CONTROL, the cube and vertex-texture masks, the input layout,
     * and the structural render state. */
    u64 key = 1469598103934665603ull;
    if (fixed) {
        static const u32 fixed_tag = 0x4E464958u;   /* "XIFN" */
        key = eng_fnv1a(&fixed_tag, sizeof fixed_tag, key);
    } else {
        key = eng_hash_words(vp_uc, vp_instrs * 16u, key);
        /* The program's own structural hash folded in, so a memoised one
         * needs no walk. Pipeline keys only live for this run. */
        const u64 fp_key = memo ? memo->hash
                                : rsx_fp_structural_hash(fp_uc, fp_size, 1469598103934665603ull);
        if (!fp_key) return 0;
        key = eng_fnv1a(&fp_key, sizeof fp_key, key);
        const u32 fp_ctrl_key = fp_ctrl & 0x4Eu; /* colour width and fragment depth export */
        key = eng_fnv1a(&fp_ctrl_key, sizeof fp_ctrl_key, key);
        if (srgb_output) key = eng_fnv1a(&srgb_output, sizeof srgb_output, key);
        if (gamma_units) key = eng_fnv1a(gamma_masks, sizeof gamma_masks, key);
        if (expand_units) key = eng_fnv1a(expand_masks, sizeof expand_masks, key);
        key = eng_fnv1a(&cube_mask, sizeof cube_mask, key);
        if (vol_mask) key = eng_fnv1a(&vol_mask, sizeof vol_mask, key);
        if (shadow_mask) {
            key = eng_fnv1a(&shadow_mask, sizeof shadow_mask, key);
            key = eng_fnv1a(shadow, sizeof shadow, key);
        }
        key = eng_fnv1a(&vtex_mask, sizeof vtex_mask, key);
        key = eng_fnv1a(&unnorm_mask, sizeof unnorm_mask, key);
        if (unnorm_mask) key = eng_fnv1a(unnorm_dim, sizeof unnorm_dim, key);
    }
    key = eng_fnv1a(&layout->mask, sizeof layout->mask, key);
    key = eng_fnv1a(&layout->stride, sizeof layout->stride, key);
    key = eng_fnv1a(&rt_fmt, sizeof rt_fmt, key);
    /* How many colour attachments the pass will have is pipeline identity:
     * a host API matches the two against each other. */
    key = eng_fnv1a(&rt_count, sizeof rt_count, key);
    key = rsx_draw_engine_hash_render_state(rs, key);

    for (u32 i = 0; i < g.n_pipelines; i++)
        if (g.pipelines[i].key == key) {
            *out_fixed = g.pipelines[i].fixed;
            *out_tex_used = g.pipelines[i].tex_used;
            *out_fp_hash = g.pipelines[i].fp_hash;
            s_last_native = g.pipelines[i].native;
            s_last_native_vs = g.pipelines[i].native_vs;
            s_last_vp_hash = g.pipelines[i].vp_hash;
            return g.pipelines[i].handle;
        }
    if (g.n_pipelines >= ENG_MAX_PIPELINES) return 0;

    u32 handle = 0;
    int vi = 1, fi = 1;
    u32 nconst = 0;
    const u64 fp_hash = fixed ? 0 : memo ? memo->hash : eng_fp_debug_hash(fp_uc, fp_size);
    /* A program with a native shader (kEngNativePrograms) draws with it, the
     * translated vertex program in front, unless this pipeline needs
     * something the native template does not do: those keep the translation. */
    const u64 vp_hash = fixed ? 0 : eng_vp_hash(vp_uc, vp_instrs);
    u32 native_vs = fixed || !eng_native_shaders_on() ? ENG_NATIVE_VERTEX_PROGRAMS : eng_native_vertex_find(vp_hash);
    u32 native = ENG_NATIVE_PROGRAMS;
    if (!fixed && eng_native_shaders_on() && (native = eng_native_find(fp_hash)) < ENG_NATIVE_PROGRAMS) {
        const eng_native_program* p = &kEngNativePrograms[native];
        const char* why = NULL;
        if (p->ctrl != 0xFFu && (fp_ctrl & 0x4Eu) != p->ctrl) why = "shader control";
        else if (p->constants && p->constants != g.fp_constants.count) why = "constant count";
        else if (srgb_output) why = "sRGB output";
        else if (gamma_units || expand_units) why = "gamma or sign-expanded fetches";
        else if (unnorm_mask) why = "unnormalised coordinates";
        else if (vol_mask & sampled_units) why = "a volume texture";
        else if ((cube_mask & sampled_units) != eng_native_cubes(p) || (eng_native_cubes(p) & shadow_mask))
            why = "a cube texture where the program has none, or the other way round";
        if (why) {
            static u32 logs;
            if (PS3_LOG_FIRST(logs, 16))
                fprintf(stderr, "[native-shaders] fp %016llx ('%s') by translation: %s\n",
                        (unsigned long long)fp_hash, p->name, why);
            native = ENG_NATIVE_PROGRAMS;
        }
    }
    for (;;) {   /* once, or twice when a native shader does not build */
        if (fixed) {
            snprintf(s_vs_hlsl, sizeof s_vs_hlsl, "%s", kEngFixedVS);
            snprintf(s_ps_hlsl, sizeof s_ps_hlsl, "%s", kEngFixedPS);
        } else {
            if (native_vs < ENG_NATIVE_VERTEX_PROGRAMS)
                vi = eng_native_vs(s_vs_hlsl, sizeof s_vs_hlsl, &kEngNativeVertexPrograms[native_vs],
                                   layout->mask, vtex_mask) ? 1 : -1;
            else
                vi = rsx_vp_decompile_compact_ex(vp_uc, vp_instrs * 16u, vtex_mask,
                                                 layout->mask, s_vs_hlsl,
                                                 sizeof s_vs_hlsl);
            if (native < ENG_NATIVE_PROGRAMS) {
                nconst = g.fp_constants.count;
                fi = eng_native_ps(s_ps_hlsl, sizeof s_ps_hlsl, &kEngNativePrograms[native],
                                   nconst ? nconst : 1u, sampled_units, shadow, shadow_mask, rs) ? 1 : -1;
            } else {
                fi = rsx_fp_decompile_buffered_shadow_color_expand_vol_ex(fp_uc, fp_size, fp_ctrl, cube_mask, vol_mask,
                        shadow_mask ? shadow : NULL, gamma_masks, expand_units ? expand_masks : NULL,
                        s_ps_hlsl, sizeof s_ps_hlsl, &nconst);
                if (fi > 0 && nconst != g.fp_constants.count) fi = -1;
                if (fi > 0 && rsx_fp_apply_unnorm_scale(s_ps_hlsl, sizeof s_ps_hlsl, unnorm_mask,
                                                        (const u32 (*)[2])unnorm_dim, cube_mask) < 0)
                    fi = -1;
                if (fi > 0 && srgb_output &&
                    rsx_fp_apply_srgb_output(s_ps_hlsl, sizeof s_ps_hlsl) < 0)
                    fi = -1;
                if (fi > 0 && rs->alpha_test_enable &&
                    rsx_fp_apply_alpha_test_buffered(s_ps_hlsl, sizeof s_ps_hlsl,
                                                     rs->alpha_func) < 0)
                    fi = -1;
            }
        }
        if (vi > 0 && fi > 0)
            handle = g.be->pipeline_create(g.be->user, s_vs_hlsl, s_ps_hlsl, rs,
                                           layout, layout->stride, rt_fmt, rt_count);
        if (handle || (native == ENG_NATIVE_PROGRAMS && native_vs == ENG_NATIVE_VERTEX_PROGRAMS)) break;
        fprintf(stderr, "[native-shaders] fp %016llx / vp %016llx did not build with native shaders, by translation:\n%s\n%s\n",
                (unsigned long long)fp_hash, (unsigned long long)vp_hash,
                native_vs < ENG_NATIVE_VERTEX_PROGRAMS ? s_vs_hlsl : "",
                native < ENG_NATIVE_PROGRAMS ? s_ps_hlsl : "");
        native = ENG_NATIVE_PROGRAMS;
        native_vs = ENG_NATIVE_VERTEX_PROGRAMS;
    }
    /* RSX_ENGINE_SHADER_DUMP=<existing dir>: each new pipeline's two programs
     * as <dir>/pipe<handle>.vs.hlsl and .ps.hlsl, the handle being the one
     * RSX_ENGINE_PASS_DUMP's index names, and a guest fragment program's own
     * ucode as .fp.bin with its address and debug hash (the value
     * RSX_FP_DEBUG, RSX_ENGINE_SKIP_FP and RSX_ENGINE_REGDUMP_FP take) in
     * .fp.txt. A failed pipeline is pipe0. With the native shaders on, only
     * the programs the tables do not have: one in the tables that fell back
     * for its state would give its program a second, different body. */
    {
        const char* dir = getenv("RSX_ENGINE_SHADER_DUMP");
        const int only_missing = eng_native_shaders_on();
        const int dump_ps = !only_missing || (!fixed && fp_hash && eng_native_find(fp_hash) == ENG_NATIVE_PROGRAMS);
        const int dump_vs = !only_missing || (!fixed && vp_hash && eng_native_vertex_find(vp_hash) == ENG_NATIVE_VERTEX_PROGRAMS);
        if (dir && *dir && (dump_ps || dump_vs)) {
            char path[1024];
            FILE* f;
            snprintf(path, sizeof path, "%s/pipe%u.vs.hlsl", dir, handle);
            if (dump_vs && (f = fopen(path, "w"))) { fputs(s_vs_hlsl, f); fclose(f); }
            snprintf(path, sizeof path, "%s/pipe%u.ps.hlsl", dir, handle);
            if (dump_ps && (f = fopen(path, "w"))) { fputs(s_ps_hlsl, f); fclose(f); }
            if (!fixed && fp_uc && fp_size) {
                u32 fp_loc = 0;
                const u32 fp_off = rsx_dsp_fragment_program(&g.rsx, &fp_loc);
                snprintf(path, sizeof path, "%s/pipe%u.fp.bin", dir, handle);
                if ((f = fopen(path, "wb"))) { fwrite(fp_uc, 1, fp_size, f); fclose(f); }
                snprintf(path, sizeof path, "%s/pipe%u.fp.txt", dir, handle);
                if ((f = fopen(path, "w"))) {
                    fprintf(f, "location %u offset 0x%08X size %u ctrl 0x%08X\n"
                               "fp %016llx\nvp %016llx\n",
                            fp_loc, fp_off, fp_size, fp_ctrl,
                            (unsigned long long)fp_hash, (unsigned long long)vp_hash);
                    fclose(f);
                }
            }
        }
    }
    { static u32 logs = 0; if (PS3_LOG_FIRST(logs, 32))
        fprintf(stderr, "[rsx engine] pipeline %016llx: %s vp %d, fp %d,"
                        " %u constants, fp %016llx -> %s\n",
                (unsigned long long)key, fixed ? "built-in" : "guest",
                vi, fi, nconst, (unsigned long long)fp_hash,
                handle ? "ok" : "FAILED (draw dropped)"); }

    g.pipelines[g.n_pipelines].key = key;
    g.pipelines[g.n_pipelines].fp_hash = fp_hash;
    g.pipelines[g.n_pipelines].vp_hash = fixed ? 0 : vp_hash;
    g.pipelines[g.n_pipelines].native = (u16)(native < ENG_NATIVE_PROGRAMS ? native + 1u : 0u);
    g.pipelines[g.n_pipelines].native_vs =
        (u16)(native_vs < ENG_NATIVE_VERTEX_PROGRAMS ? native_vs + 1u : 0u);
    s_last_native = g.pipelines[g.n_pipelines].native;
    s_last_native_vs = g.pipelines[g.n_pipelines].native_vs;
    s_last_vp_hash = g.pipelines[g.n_pipelines].vp_hash;
    g.pipelines[g.n_pipelines].handle = handle;
    g.pipelines[g.n_pipelines].fixed = (u8)fixed;
    g.pipelines[g.n_pipelines].tex_used =
        (u16)(fixed ? 0xFFFFu : native < ENG_NATIVE_PROGRAMS ? sampled_units : eng_sampled_units(s_ps_hlsl));
    *out_tex_used = g.pipelines[g.n_pipelines].tex_used;
    *out_fp_hash = fp_hash;
    g.n_pipelines++;
    *out_fixed = fixed;
    return handle;
}

/* ---- draw accumulation --------------------------------------------------- */

static void dc_reset(void)
{
    dc.n_arr = dc.n_idx = dc.n_packets = 0;
    dc.n_refs = dc.n_source_refs = dc.n_verts = dc.n_cuts = 0;
    dc.refs_remapped = 0;
    dc.fetch_ok = 1;
    dc.inl = NULL;
    dc.inl_bytes = 0;
    dc.n_immediate = 0;
}

static int dc_push_ref(u32 vertex_id, u32 base_index)
{
    if (dc.n_refs >= dc.cap_refs) {
        const u32 next = dc.cap_refs ? dc.cap_refs * 2u : 4096u;
        rsx_vertex_ref* r = (rsx_vertex_ref*)realloc(dc.refs,
                                                     (size_t)next * sizeof(*r));
        if (!r) return 0;
        dc.refs = r;
        dc.cap_refs = next;
    }
    dc.refs[dc.n_refs].vertex_id = vertex_id;
    dc.refs[dc.n_refs].base_index = base_index;
    dc.n_refs++;
    return 1;
}

/* Room for `more` references past the current ones. */
static int dc_reserve_refs(u32 more)
{
    if ((u64)dc.n_refs + more <= dc.cap_refs) return 1;
    u64 next = dc.cap_refs ? dc.cap_refs : 4096u;
    while (next < (u64)dc.n_refs + more) next *= 2u;
    if (next > 0xFFFFFFFFu) return 0;
    rsx_vertex_ref* r = (rsx_vertex_ref*)realloc(dc.refs, (size_t)next * sizeof(*r));
    if (!r) return 0;
    dc.refs = r;
    dc.cap_refs = (u32)next;
    return 1;
}

static int dc_reserve_verts(u64 bytes)
{
    if (bytes <= dc.verts_cap) return 1;
    u64 next = dc.verts_cap ? dc.verts_cap : (1u << 20);
    while (next < bytes) next *= 2u;
    u8* v = (u8*)realloc(dc.verts, (size_t)next);
    if (!v) return 0;
    dc.verts = v;
    dc.verts_cap = next;
    return 1;
}

static int dc_reserve_indices(u32 count)
{
    if (count <= g.index_cap) return 1;
    u32 next = g.index_cap ? g.index_cap : 4096u;
    while (next < count) next *= 2u;
    u32* p = (u32*)realloc(g.indices, (size_t)next * sizeof(u32));
    if (!p) return 0;
    g.indices = p;
    g.index_cap = next;
    return 1;
}

/* Turn this group's batches into a reference list, recording a CUT rather
 * than fetching a phantom vertex wherever the restart sentinel appears, then
 * collapse repeated references and fetch each unique vertex once.
 * rsx_live_draw.c's fetch_batches_hoisted (4165-4292). */
/* PORT_ENG_PROFILE=1: where sink_end's time goes, printed every 300 draws'
 * worth of frames as ms per presented frame. Off: one predictable branch. */
enum { EP_FETCH, EP_TARGETS, EP_PIPELINE, EP_TEXTURES, EP_CONSTANTS, EP_RECORD, EP_F_INDEX, EP_F_REMAP, EP_F_DECODE, EP_N };
static const char* const ep_names[EP_N] = { "fetch", "targets", "pipeline", "textures", "indices+consts", "record",
                                          "(fetch: index", "remap", "decode)" };
static double s_ep_ms[EP_N];
static unsigned s_ep_draws;
static int s_ep_on = -1;
static inline double ep_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec * 1e-6;
}
#define EP_MARK(slot) do { if (s_ep_on > 0) { const double _t = ep_now(); s_ep_ms[slot] += _t - ep_t; ep_t = _t; } } while (0)

void port_eng_profile_frame(void)      /* once per presented frame */
{
    static unsigned frames;
    if (s_ep_on <= 0 || ++frames < 120) return;
    fprintf(stderr, "[eng-profile] per frame over %u frames: %.1f draws", frames, (double)s_ep_draws / frames);
    double total = 0;
    for (int i = 0; i < EP_N; i++) {
        fprintf(stderr, ", %s %.2f ms", ep_names[i], s_ep_ms[i] / frames);
        if (i < EP_F_INDEX) total += s_ep_ms[i];
    }
    fprintf(stderr, ", sink_end %.2f ms\n", total / frames);
    memset(s_ep_ms, 0, sizeof s_ep_ms);
    s_ep_draws = 0;
    frames = 0;
}

int rsx_vertex_fetch_many(const rsx_vertex_fetch_plan* plan, const rsx_vertex_ref* refs, u32 n,
                          u8* out);   /* rsx_vertex_bridge.c */

static void dc_fetch(const rsx_vertex_layout_plan* layout, int allow_remap)
{
    double ep_t = s_ep_on > 0 ? ep_now() : 0;
    if (dc.n_immediate) {
        dc.n_source_refs = dc.n_immediate;
        if (!dc_reserve_verts((u64)dc.n_immediate * layout->stride)) {
            dc.fetch_ok = 0;
            return;
        }
        for (u32 v = 0; v < dc.n_immediate; v++)
            for (u32 slot = 0; slot < layout->count; slot++)
                memcpy(dc.verts + (u64)v * layout->stride + slot * 16u,
                       dc.immediate[v][layout->attrs[slot]], 16u);
        dc.n_verts = dc.n_immediate;
        return;
    }
    for (u32 b = 0; b < dc.n_arr && dc.fetch_ok; b++)
        for (u32 i = 0; i < dc.arr[b].count && dc.fetch_ok; i++)
            if (!dc_push_ref(dc.arr[b].first + i, 0)) dc.fetch_ok = 0;

    if (dc.n_idx && dc.fetch_ok) {
        const u32 base_index = rsx_dsp_vertex_data_base_index(&g.rsx);
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 esz = ia.is_u32 ? 4u : 2u;
        const int restart_en = rsx_dsp_restart_index_enabled(&g.rsx, ia.is_u32);
        const u32 restart_val = rsx_dsp_restart_index(&g.rsx);
        /* The index array's location field is a DMA selector, not the
         * rsx_dsp location enum: 0 selects local memory. */
        const u32 ia_loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;

        for (u32 b = 0; b < dc.n_idx && dc.fetch_ok; b++) {
            const u32 first = dc.idx[b].first, count = dc.idx[b].count;
            const u64 start = (u64)ia.offset + (u64)first * esz;
            const u64 bytes = (u64)count * esz;
            const u8* run = NULL;
            if (count && start <= 0xFFFFFFFFull && bytes <= 0xFFFFFFFFull &&
                start + bytes <= 0x100000000ull)
                run = eng_guest_ptr(NULL, ia_loc, (u32)start, (u32)bytes);
            /* A contiguous run: one capacity check, then a tight loop the
             * compiler can vectorise. Same references and cuts as below. */
            if (run && dc_reserve_refs(count)) {
                rsx_vertex_ref* out = dc.refs;
                u32 n = dc.n_refs;
                for (u32 i = 0; i < count; i++) {
                    u32 index;
                    if (ia.is_u32) {
                        u32 w; memcpy(&w, run + (size_t)i * 4u, 4); index = __builtin_bswap32(w);
                    } else {
                        u16 h; memcpy(&h, run + (size_t)i * 2u, 2); index = __builtin_bswap16(h);
                    }
                    if (restart_en && index == restart_val) {
                        if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts, n)) {
                            dc.fetch_ok = 0;
                            break;
                        }
                        continue;
                    }
                    out[n].vertex_id = index;
                    out[n].base_index = base_index;
                    n++;
                }
                dc.n_refs = n;
                continue;
            }
            for (u32 i = 0; i < count && dc.fetch_ok; i++) {
                const u8* p = run ? run + (size_t)i * esz
                    : eng_guest_ptr(NULL, ia_loc, ia.offset + (first + i) * esz, esz);
                if (!p) { dc.fetch_ok = 0; break; }
                const u32 index = ia.is_u32
                    ? (((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3])
                    : (u32)((p[0] << 8) | p[1]);
                if (restart_en && index == restart_val) {
                    if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts,
                                              dc.n_refs))
                        dc.fetch_ok = 0;
                    continue;
                }
                if (!dc_push_ref(index, base_index)) dc.fetch_ok = 0;
            }
        }
    }
    EP_MARK(EP_F_INDEX);
    if (!dc.fetch_ok) return;

    dc.n_source_refs = dc.n_refs;
    /* Only a topology this engine rebuilds through an index buffer may share
     * repeated references. A line strip or a point list is drawn in the order
     * it arrived, so collapsing duplicates would reorder it. */
    if (allow_remap && dc.n_refs > 1) {
        u32 unique = dc.n_refs;
        if (rsx_vertex_remap_build(&dc.ref_remap, dc.refs, dc.n_refs, &unique)) {
            dc.refs_remapped = unique < dc.n_refs;
            dc.n_refs = unique;
        }
    }

    EP_MARK(EP_F_REMAP);
    dc.layout = *layout;
    rsx_vertex_fetch_plan_init(&dc.fetch_plan, &g.rsx, layout, eng_guest_ptr, NULL);
    rsx_vertex_fetch_plan_set_inline(&dc.fetch_plan, &g.rsx, dc.inl, dc.inl_bytes);
    rsx_vertex_fetch_plan_prepare(&dc.fetch_plan, dc.refs, dc.n_refs);
    if (!dc_reserve_verts((u64)dc.n_refs * layout->stride)) {
        dc.fetch_ok = 0;
        return;
    }
    if (!rsx_vertex_fetch_many(&dc.fetch_plan, dc.refs, dc.n_refs, layout->stride ? dc.verts : NULL)) {
        dc.fetch_ok = 0;
        return;
    }
    /* PORT_VERTEX_VERIFY=1: check the batch fetch against one call per
     * vertex, byte for byte. */
    { static int verify = -1;
      if (verify < 0) verify = getenv("PORT_VERTEX_VERIFY") ? 1 : 0;
      if (verify && layout->stride) {
          static u8* one; static size_t one_cap;
          static unsigned long checked, bad;
          if (one_cap < layout->stride) { one = (u8*)realloc(one, layout->stride); one_cap = one ? layout->stride : 0; }
          for (u32 i = 0; one && i < dc.n_refs; i++) {
              memset(one, 0xA5, layout->stride);
              const int ok = rsx_vertex_fetch_one(&dc.fetch_plan, &dc.refs[i], one);
              checked++;
              if (!ok || memcmp(one, dc.verts + (u64)i * layout->stride, layout->stride)) {
                  if (++bad <= 8) fprintf(stderr, "[vertex-verify] mismatch at vertex %u of %u (ok=%d)\n", i, dc.n_refs, ok);
              }
          }
          if (checked >= 2000000) {
              fprintf(stderr, "[vertex-verify] %lu vertices checked, %lu mismatches\n", checked, bad);
              checked = 0;
          }
      } }
    dc.n_verts = dc.n_refs;
    EP_MARK(EP_F_DECODE);
}

/* ---- sink ---------------------------------------------------------------- */

static void sink_begin(void* user, const rsx_dispatch* r, u32 prim)
{
    (void)user; (void)prim;
    dc_reset();
    dc.inline_dropped_at_begin = r->inline_dropped;
}

/* A malformed/unbounded group must not render a truncated primitive. */
#define ENG_MAX_IMMEDIATE_VERTICES 4096u
static void sink_immediate_vertex(void* user, const rsx_dispatch* r)
{
    (void)user;
    dc.n_packets++;
    if (!dc.fetch_ok) return;
    if (dc.n_immediate == ENG_MAX_IMMEDIATE_VERTICES) {
        dc.fetch_ok = 0;
        return;
    }
    if (dc.n_immediate == dc.cap_immediate) {
        const u32 next = dc.cap_immediate ? dc.cap_immediate * 2u : 64u;
        void* p = realloc(dc.immediate, (size_t)next * sizeof(*dc.immediate));
        if (!p) { dc.fetch_ok = 0; return; }
        dc.immediate = p;
        dc.cap_immediate = next;
    }
    for (u32 attr = 0; attr < RSX_DSP_NUM_VERTEX_ATTR; attr++) {
        float* value = dc.immediate[dc.n_immediate][attr];
        rsx_dsp_vertex_default(r, attr, value);
        /* The legacy default getter treats all-zero words as unwritten.
         * Direct and folded constants may explicitly set W/alpha to zero. */
        const u32 base = (0x1C00u + attr * 16u) >> 2;
        if (r->seen[base] || r->seen[base + 1] ||
            r->seen[base + 2] || r->seen[base + 3])
            memcpy(value, &r->regs[base], 16u);
    }
    dc.n_immediate++;
}

static void sink_draw_arrays(void* user, const rsx_dispatch* r, u32 first, u32 count)
{
    (void)user; (void)r;
    dc.n_packets++;
    if (dc.n_arr >= ENG_MAX_BATCHES) return;
    dc.arr[dc.n_arr].first = first;
    dc.arr[dc.n_arr].count = count;
    dc.n_arr++;
}

/* INLINE_ARRAY delivers one finished stream rather than a (first, count)
 * range; queue it as an ordinary consecutive batch and let the fetch plan
 * read the vertices out of it (rsx_vertex_fetch_plan_set_inline). */
static void sink_inline_array(void* user, const rsx_dispatch* r,
                              const u8* data, u32 bytes)
{
    (void)user;
    /* Record source presence even when its declaration or length is invalid,
     * so mixed immediate/inline groups cannot draw a partial prefix. */
    dc.inl = data;
    dc.inl_bytes = bytes;
    const u32 stride = rsx_vertex_inline_layout(r, NULL);
    if (!stride || bytes < stride) return;
    dc.n_packets++;
    if (dc.n_arr >= ENG_MAX_BATCHES) return;
    dc.arr[dc.n_arr].first = 0;
    dc.arr[dc.n_arr].count = bytes / stride;
    dc.n_arr++;
}

static void sink_draw_index(void* user, const rsx_dispatch* r, u32 first, u32 count)
{
    (void)user; (void)r;
    dc.n_packets++;
    if (dc.n_idx >= ENG_MAX_BATCHES) return;
    dc.idx[dc.n_idx].first = first;
    dc.idx[dc.n_idx].count = count;
    dc.n_idx++;
}

/* Which texture units this draw binds, and from where: a unit naming a
 * registered colour surface samples that live target rather than guest
 * memory (every post-process, shadow and reflection in a PS3 title is a
 * render-to-texture read back through a texture unit), a unit naming a
 * tracked zeta in DEPTH24_D8 samples its snapshot, and everything else is a
 * guest upload (rsx_live_draw.c:5986-6062). */
/* A direct copy is valid only for the entire matching physical sample
 * layout. Reinterpreted, swizzled, mipmapped and subrectangle aliases need a
 * different conversion and must not silently sample stale guest bytes. */
static int eng_color_feedback_compatible(const eng_surface* s,
                                          const rsx_dsp_texture* t,
                                          const rsx_dsp_surface* sf)
{
    const u32 base = t->format & 0x9fu;
    u32 bpp = 0, color = 0;
    switch (s->fmt) {
    case RSX_BE_FMT_R8G8B8A8:        if (base == 0x85u) { bpp = 4; color = 8; } break;
    case RSX_BE_FMT_R16G16B16A16F:   if (base == 0x9au) { bpp = 8; color = 11; } break;
    case RSX_BE_FMT_R32G32B32A32F:   if (base == 0x9bu) { bpp = 16; color = 12; } break;
    case RSX_BE_FMT_R32F:            if (base == 0x9cu) { bpp = 4; color = 13; } break;
    default: break;
    }
    if (!bpp || sf->color_format != color || sf->raster_type != 1 ||
        !(t->format & 0x20u) || t->dimension != 2 ||
        t->cubemap || t->mipmaps > 1 || t->depth > 1 ||
        t->width != s->w || t->height != s->h) return 0;
    const u64 row = (u64)s->w * bpp;
    const u64 sp = s->pitch ? s->pitch : row;
    const u64 tp = t->pitch ? t->pitch : row;
    return row && sp >= row && tp == sp;
}

static u32 eng_color_feedback_failure(u32 unit, const eng_surface* s,
                                       const rsx_dsp_texture* t)
{
    static u32 logs;
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (PS3_LOG_FIRST(logs, 8))
        fprintf(stderr, "[rsx engine] rejected colour feedback unit %u: "
                "target %ux%u fmt%u pitch%u, texture %ux%u fmt%02X pitch%u "
                "dim%u levels%u cube%u color%u raster%u\n", unit, s->w, s->h, (u32)s->fmt,
                s->pitch, t->width, t->height, t->format, t->pitch,
                t->dimension, t->mipmaps, t->cubemap, sf.color_format, sf.raster_type);
    return ENG_INVALID;
}

static u32 sink_bind_textures(const u32* target_slots, u32 n_targets,
                              u32 current_zslot, u32 tex_used,
                              u32 textures[RSX_BE_MAX_TEXTURES],
                              rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES])
{
    u32 mask = 0;
    u32 feedback[RSX_BE_MAX_COLOR_TARGETS] = {0};
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        /* A unit left enabled by an earlier draw but not sampled by this
         * program is skipped: resolving it would cost a cache check, and an
         * aliased surface a store to guest memory, for nothing. */
        if (!t.enabled || !((tex_used >> u) & 1u)) continue;
        mask |= 1u << u;
        eng_decode_sampler(t.filter, t.wrap, t.control0, t.border_color, &samplers[u]);

        int sampled = -1, own = 0, surface_at = -1;
        { const u32 i = eng_surface_newest(t.location, t.offset);
          if (i != ENG_INVALID) {
            surface_at = (int)i;
            /* A current attachment requires an ordered immutable copy; it
             * cannot be sampled directly while the host pass writes it. */
            for (u32 k = 0; k < n_targets; k++) if (target_slots[k] == i) own = 1;
            if (!own) sampled = (int)i;
          } }
        const u32 base_fmt = t.format & RSX_TEX_FMT_BASE_MASK & ~(u32)RSX_TEX_FMT_UNNORM;
        /* The depth at this address, when it was written after any colour
         * there: a depth-only pass names its zeta as a colour target too. */
        int zsrc = -1;
        for (u32 i = 0; i < g.n_zdepths; i++) {
            const eng_zdepth* z = &g.zdepths[i];
            if (z->location != t.location || z->offset != t.offset || !z->depth_serial)
                continue;
            if (surface_at < 0 || z->depth_serial > g.surfaces[surface_at].color_serial)
                zsrc = (int)i;
            break;
        }
        if (zsrc >= 0) {
            /* DEPTH24_D8 keeps the backend's own snapshot when it has one;
             * anything else goes through guest memory. */
            if (base_fmt == RSX_TEX_FMT_DEPTH24_D8 && current_zslot != (u32)zsrc) {
                const u32 snap = eng_zdepth_snapshot((u32)zsrc, t.width, t.height);
                if (snap) { textures[u] = snap; continue; }
            }
            if (eng_zdepth_to_guest((u32)zsrc)) {
                textures[u] = eng_texture_slot(t.location, t.offset, t.format,
                                               t.width, t.height, t.mipmaps, t.pitch,
                                               (int)t.cubemap, t.remap & 0xFFFFu,
                                       (t.dimension == 3 && !t.cubemap) ? t.depth : 1u);
                continue;
            }
        }
        if (own && zsrc < 0 && g.be->color_snapshot) {
            eng_surface* s = &g.surfaces[surface_at];
            rsx_dsp_surface sf;
            rsx_dsp_get_surface(&g.rsx, &sf);
            if (!eng_color_feedback_compatible(s, &t, &sf))
                return eng_color_feedback_failure(u, s, &t);
            u32 k = 0;
            while (k < n_targets && target_slots[k] != (u32)surface_at) k++;
            if (k == n_targets) return eng_color_feedback_failure(u, s, &t);
            if (!feedback[k]) {
                const u32 copy = g.be->color_snapshot(g.be->user, s->handle);
                if (!copy) return eng_color_feedback_failure(u, s, &t);
                if (s->feedback) g.be->texture_release(g.be->user, s->feedback);
                s->feedback = feedback[k] = copy;
            }
            if (g.be->surface_view) {
                textures[u] = g.be->surface_view(g.be->user, feedback[k],
                                               t.remap & 0xffffu, t.format);
                if (!textures[u]) return eng_color_feedback_failure(u, s, &t);
            } else if ((t.remap & 0xffffu) == 0xaae4u) {
                textures[u] = feedback[k];
            } else {
                return eng_color_feedback_failure(u, s, &t);
            }
            continue;
        }
        if (sampled >= 0 && zsrc < 0 &&
            g.surfaces[sampled].fmt == RSX_BE_FMT_R8G8B8A8 &&
            eng_format_reinterprets_rgba8(base_fmt) &&
            eng_surface_to_guest((u32)sampled)) {
            textures[u] = eng_texture_slot(t.location, t.offset, t.format,
                                           t.width, t.height, t.mipmaps, t.pitch,
                                           (int)t.cubemap, t.remap & 0xFFFFu,
                                       (t.dimension == 3 && !t.cubemap) ? t.depth : 1u);
            continue;
        }
        if (sampled >= 0) {
            const u32 view = g.be->surface_view
                ? g.be->surface_view(g.be->user, g.surfaces[sampled].handle,
                                     t.remap & 0xFFFFu, t.format)
                : 0;
            textures[u] = view ? view : g.surfaces[sampled].handle;
            continue;
        }
        if (base_fmt == RSX_TEX_FMT_DEPTH24_D8) {
            for (u32 i = 0; i < g.n_zdepths; i++)
                if (g.zdepths[i].location == t.location &&
                    g.zdepths[i].offset == t.offset && current_zslot != i) {
                    const u32 snap = eng_zdepth_snapshot(i, t.width, t.height);
                    if (snap) textures[u] = snap;
                    break;
                }
            if (textures[u]) continue;
        }
        textures[u] = eng_texture_slot(t.location, t.offset, t.format,
                                       t.width, t.height, t.mipmaps, t.pitch,
                                       (int)t.cubemap, t.remap & 0xFFFFu,
                                       (t.dimension == 3 && !t.cubemap) ? t.depth : 1u);
    }
    return mask;
}

static u32 sink_bind_vertex_textures(
    u32 vtex_mask, u32 textures[RSX_BE_MAX_VERTEX_TEXTURES],
    rsx_be_sampler_desc samplers[RSX_BE_MAX_VERTEX_TEXTURES])
{
    u32 bound = 0;
    for (u32 u = 0; u < RSX_BE_MAX_VERTEX_TEXTURES; u++) {
        if (!((vtex_mask >> u) & 1u)) continue;
        rsx_dsp_vertex_texture vt;
        rsx_dsp_get_vertex_texture(&g.rsx, u, &vt);
        eng_decode_sampler(vt.filter, vt.wrap, vt.control0, vt.border_color, &samplers[u]);
        /* A vertex unit has no crossbar, so its remap is the identity. */
        textures[u] = eng_texture_slot(vt.location, vt.offset, vt.format,
                                       vt.width, vt.height, vt.mipmaps,
                                       vt.pitch, 0, 0xAAE4u, 1u);
        if (textures[u]) bound |= 1u << u;
    }
    return bound;
}

/* ---- per-pass capture (diagnostic) --------------------------------------- */

/* RSX_ENGINE_PASS_DUMP=<existing dir>: capture the draws pass by pass, from
 * the first draw RSX_ENGINE_PASS_DUMP_AFTER seconds after the engine's first
 * one or, without that, from the frame after the first presented frame of at
 * least RSX_ENGINE_PASS_DUMP_MINDRAWS guest draws (default 1).
 *
 * A pass is a run of draws and clears into one target set and zeta. When the
 * set changes, each colour target of the pass that ended is read back to
 * <dir>/passNNN_tK.ppm, its zeta to <dir>/passNNN_z.pgm (stretched from its
 * smallest to its largest value), and <dir>/passes.txt gets one line: the
 * targets, the zeta and its depth range, the draw and clear counts, each
 * clear's scissor, and the first draw's state and textures. Each texture
 * names the colour surface (S) and the depth target (Z) at its address with
 * the serial of their last write -- the newer one is what was sampled -- or G
 * for guest memory. Each presented surface goes to <dir>/presentNNN.ppm,
 * named after the pass count, and the capture runs on across presents until
 * RSX_ENGINE_PASS_DUMP_MAX passes (default 64). RSX_ENGINE_PASS_DUMP_DRAWS=1
 * also writes one line per draw to <dir>/draws.txt: its pipeline, colour
 * mask, blend, depth state and the textures it samples.
 *
 * The question it answers is which pass of a multi-pass frame first comes out
 * wrong. */
static struct {
    int state;              /* 0 unread, 1 waiting, 2 capturing, 3 done/off */
    const char* dir;
    u32 min_draws;
    u32 after_s;
    u32 max_passes;
    time_t start;
    FILE* index;
    FILE* draws_log;        /* RSX_ENGINE_PASS_DUMP_DRAWS: one line a draw */
    u32 pass;
    int open;
    u32 n_targets, targets[RSX_BE_MAX_COLOR_TARGETS], zslot;
    u32 draws, clears;
    char first[2048];
} s_pd;

static int pd_open_index(void)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/passes.txt", s_pd.dir);
    s_pd.index = fopen(path, "w");
    if (!s_pd.index) { s_pd.state = 3; return 0; }
    if (getenv("RSX_ENGINE_PASS_DUMP_DRAWS")) {
        snprintf(path, sizeof path, "%s/draws.txt", s_pd.dir);
        s_pd.draws_log = fopen(path, "w");
    }
    s_pd.state = 2;
    s_pd.open = 0;
    return 1;
}

static int pd_capturing(void)
{
    if (s_pd.state == 0) {
        s_pd.dir = getenv("RSX_ENGINE_PASS_DUMP");
        const char* m = getenv("RSX_ENGINE_PASS_DUMP_MINDRAWS");
        s_pd.min_draws = m ? (u32)strtoul(m, NULL, 0) : 1u;
        const char* a = getenv("RSX_ENGINE_PASS_DUMP_AFTER");
        s_pd.after_s = a ? (u32)strtoul(a, NULL, 0) : 0u;
        const char* x = getenv("RSX_ENGINE_PASS_DUMP_MAX");
        s_pd.max_passes = x ? (u32)strtoul(x, NULL, 0) : 64u;
        s_pd.start = time(NULL);
        s_pd.state = (s_pd.dir && *s_pd.dir) ? 1 : 3;
    }
    const char* trigger = getenv("PORT_RSX_CAPTURE_TRIGGER");
    int ready = !trigger || !*trigger;
    if (!ready && s_pd.state == 1) {
        FILE* marker = fopen(trigger, "rb");
        if (marker) { ready = 1; fclose(marker); }
    }
    if (s_pd.state == 1 && s_pd.after_s && ready &&
        difftime(time(NULL), s_pd.start) >= (double)s_pd.after_s && pd_open_index())
        fprintf(s_pd.index, "from a draw of frame %u, %u s in\n", g.frames, s_pd.after_s);
    return s_pd.state == 2;
}

static float pd_half(u16 h)
{
    const u32 e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    float v;
    if (e == 0)       v = (float)m / 16777216.0f;              /* m * 2^-24 */
    else if (e == 31) v = m ? 0.0f : 65504.0f;
    else {
        v = (1.0f + (float)m / 1024.0f);
        for (u32 i = e; i > 15; i--) v *= 2.0f;
        for (u32 i = e; i < 15; i++) v *= 0.5f;
    }
    return (h & 0x8000u) ? -v : v;
}

static u8 pd_unit(float v)
{
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return (u8)(v * 255.0f + 0.5f);
}

/* One colour surface to a binary PPM, alpha dropped, floats clamped to [0,1]. */
static void pd_write_surface(u32 slot, const char* path)
{
    const eng_surface* s = &g.surfaces[slot];
    u32 bpp;
    switch (s->fmt) {
    case RSX_BE_FMT_R8G8B8A8:      bpp = 4;  break;
    case RSX_BE_FMT_R16G16B16A16F: bpp = 8;  break;
    case RSX_BE_FMT_R32G32B32A32F: bpp = 16; break;
    case RSX_BE_FMT_R32F:          bpp = 4;  break;
    default: return;
    }
    if (!s->handle || !s->w || !s->h || !g.be->readback) return;
    u8* raw = (u8*)malloc((size_t)s->w * s->h * bpp);
    u8* rgb = (u8*)malloc((size_t)s->w * s->h * 3u);
    FILE* f = (raw && rgb) ? fopen(path, "wb") : NULL;
    if (f) {
        memset(raw, 0, (size_t)s->w * s->h * bpp);
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
        g.be->readback(g.be->user, s->handle, 0, 0, s->w, s->h, raw, s->w * bpp);
        for (size_t i = 0; i < (size_t)s->w * s->h; i++) {
            const u8* p = raw + i * bpp;
            u8* o = rgb + i * 3u;
            if (s->fmt == RSX_BE_FMT_R8G8B8A8) {
                o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
            } else if (s->fmt == RSX_BE_FMT_R16G16B16A16F) {
                for (u32 c = 0; c < 3; c++) {
                    u16 h; memcpy(&h, p + c * 2u, 2);
                    o[c] = pd_unit(pd_half(h));
                }
            } else if (s->fmt == RSX_BE_FMT_R32G32B32A32F) {
                for (u32 c = 0; c < 3; c++) {
                    float v; memcpy(&v, p + c * 4u, 4);
                    o[c] = pd_unit(v);
                }
            } else {
                float v; memcpy(&v, p, 4);
                o[0] = o[1] = o[2] = pd_unit(v);
            }
        }
        fprintf(f, "P6\n%u %u\n255\n", s->w, s->h);
        fwrite(rgb, 1, (size_t)s->w * s->h * 3u, f);
        fclose(f);
    }
    free(raw);
    free(rgb);
}

/* A depth target to a greyscale PPM, stretched from its smallest to its
 * largest value so a shallow range still shows; the range goes to the index. */
static void pd_write_depth(u32 zslot, const char* path, float* lo_out, float* hi_out)
{
    const eng_zdepth* z = &g.zdepths[zslot];
    *lo_out = *hi_out = -1.0f;
    if (!g.be->depth_readback || !z->handle) return;
    const u32 w = z->used_w && z->used_w < z->w ? z->used_w : z->w;
    const u32 h = z->used_h && z->used_h < z->h ? z->used_h : z->h;
    float* d = (float*)malloc((size_t)w * h * sizeof(float));
    u8* px = (u8*)malloc((size_t)w * h);
    FILE* f = (d && px) ? fopen(path, "wb") : NULL;
    if (f) {
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
        if (g.be->depth_readback(g.be->user, z->handle, 0, 0, w, h, d, w * 4u) == 0) {
            float lo = 1.0f, hi = 0.0f;
            for (size_t i = 0; i < (size_t)w * h; i++) {
                if (d[i] < lo) lo = d[i];
                if (d[i] > hi) hi = d[i];
            }
            const float span = hi > lo ? hi - lo : 1.0f;
            for (size_t i = 0; i < (size_t)w * h; i++)
                px[i] = (u8)((d[i] - lo) / span * 255.0f);
            fprintf(f, "P5\n%u %u\n255\n", w, h);
            fwrite(px, 1, (size_t)w * h, f);
            *lo_out = lo; *hi_out = hi;
        }
        fclose(f);
    }
    free(d);
    free(px);
}

static void pd_close_pass(void)
{
    if (!s_pd.open) return;
    char path[1024];
    fprintf(s_pd.index, "pass %03u: draws %u clears %u |", s_pd.pass, s_pd.draws,
            s_pd.clears);
    for (u32 k = 0; k < s_pd.n_targets; k++) {
        const eng_surface* s = &g.surfaces[s_pd.targets[k]];
        fprintf(s_pd.index, " %c 0x%08X fmt %d %ux%u p%u", 'A' + (int)k, s->offset,
                (int)s->fmt, s->w, s->h, s->pitch);
        snprintf(path, sizeof path, "%s/pass%03u_t%u.ppm", s_pd.dir, s_pd.pass, k);
        pd_write_surface(s_pd.targets[k], path);
    }
    if (s_pd.zslot != ENG_INVALID) {
        float lo, hi;
        snprintf(path, sizeof path, "%s/pass%03u_z.pgm", s_pd.dir, s_pd.pass);
        pd_write_depth(s_pd.zslot, path, &lo, &hi);
        const eng_zdepth* z = &g.zdepths[s_pd.zslot];
        fprintf(s_pd.index, " | zeta 0x%08X p%u depth %.9g..%.9g (%ux%u, written %ux%u)",
                z->offset, z->pitch, lo, hi, z->w, z->h, z->used_w, z->used_h);
    }
    fprintf(s_pd.index, " |%s\n", s_pd.first);
    fflush(s_pd.index);
    s_pd.pass++;
    s_pd.open = 0;
    if (s_pd.pass >= s_pd.max_passes) {
        fprintf(s_pd.index, "stopped after %u passes\n", s_pd.pass);
        fclose(s_pd.index);
        s_pd.index = NULL;
        if (s_pd.draws_log) { fclose(s_pd.draws_log); s_pd.draws_log = NULL; }
        s_pd.state = 3;
        fprintf(stderr, "[rsx engine] pass dump: %u passes written to %s\n",
                s_pd.pass, s_pd.dir);
    }
}

/* A draw (or, with rs NULL, a clear) into this target set: close the pass
 * when the set changed, and describe the first draw of a new one. */
static void pd_note(const u32* targets, u32 n_targets, u32 zslot,
                    const rsx_be_render_state* rs, u32 pipeline, u32 tex_mask)
{
    if (!pd_capturing()) return;
    int same = s_pd.open && s_pd.n_targets == n_targets && s_pd.zslot == zslot;
    for (u32 k = 0; same && k < n_targets; k++) same = s_pd.targets[k] == targets[k];
    if (!same) {
        pd_close_pass();
        s_pd.open = 1;
        s_pd.n_targets = n_targets;
        memcpy(s_pd.targets, targets, n_targets * sizeof(u32));
        s_pd.zslot = zslot;
        s_pd.draws = s_pd.clears = 0;
        s_pd.first[0] = 0;
    }
    if (!rs) {
        s_pd.clears++;
        const u32 h = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL);
        const u32 v = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
        const size_t n = strlen(s_pd.first);
        snprintf(s_pd.first + n, sizeof s_pd.first - n,
                 " [clear after %u draws, scissor %u,%u %ux%u]",
                 s_pd.draws, h & 0xFFFFu, v & 0xFFFFu, h >> 16, v >> 16);
        return;
    }
    if (s_pd.draws_log) {
        fprintf(s_pd.draws_log, "pass %03u draw %u: pipe %u cmask %08X blend %u %X/%X"
                " dt %u dw %u at %u |", s_pd.pass, s_pd.draws, pipeline, rs->color_mask,
                rs->blend_enable, rs->sf_rgb, rs->df_rgb, rs->depth_test, rs->depth_write,
                rs->alpha_test_enable);
        for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
            if (!(tex_mask & (1u << u))) continue;
            rsx_dsp_texture t;
            rsx_dsp_get_texture(&g.rsx, u, &t);
            fprintf(s_pd.draws_log, " t%u %u:0x%08X f%02X %ux%u", u, t.location, t.offset,
                    t.format & 0xFFu, t.width, t.height);
        }
        fprintf(s_pd.draws_log, "\n");
    }
    if (s_pd.draws++) return;

    rsx_dsp_surface sf;
    rsx_dsp_viewport vp;
    rsx_dsp_get_surface(&g.rsx, &sf);
    rsx_dsp_get_viewport(&g.rsx, &vp);
    size_t at = strlen(s_pd.first);
    at += (size_t)snprintf(s_pd.first + at, sizeof s_pd.first - at,
        " rt_sel %u cfmt %u zfmt %u clip %ux%u | pipe %u dt %u dw %u df %u cmask %08X"
        " blend %u %X/%X stencil %u vpz %g+%g |",
        sf.color_target, sf.color_format, sf.depth_format, sf.clip_w, sf.clip_h,
        pipeline, rs->depth_test, rs->depth_write, rs->depth_func, rs->color_mask,
        rs->blend_enable, rs->sf_rgb, rs->df_rgb, rs->stencil_enable,
        vp.scale[2], vp.translate[2]);
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES && at < sizeof s_pd.first; u++) {
        if (!(tex_mask & (1u << u))) continue;
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        /* S<n> a colour surface, Z<n> a depth target, each with the serial
         * of its last write: the newer one is what the binding sampled. */
        char src[48] = "G";
        size_t sl = 0;
        { const u32 i = eng_surface_newest(t.location, t.offset);
          if (i != ENG_INVALID)
              sl = (size_t)snprintf(src, sizeof src, "S%u@%llu", i,
                                    (unsigned long long)g.surfaces[i].color_serial); }
        for (u32 i = 0; i < g.n_zdepths; i++)
            if (g.zdepths[i].location == t.location && g.zdepths[i].offset == t.offset) {
                snprintf(src + sl, sizeof src - sl, "%sZ%u@%llu", sl ? "," : "", i,
                         (unsigned long long)g.zdepths[i].depth_serial);
                break;
            }
        at += (size_t)snprintf(s_pd.first + at, sizeof s_pd.first - at,
            " t%u %u:0x%08X f%02X %ux%u p%u%s r%04X zf%u %s", u, t.location, t.offset,
            t.format & 0xFFu, t.width, t.height, t.pitch, t.cubemap ? " cube" : "",
            t.remap & 0xFFFFu, t.wrap >> 28, src);
    }
}

/* Called on every present: arm on the first frame heavy enough when no delay
 * was asked for, and while capturing, close the pass in progress and write
 * the presented surface. */
static void pd_present(u32 presented)
{
    if (s_pd.state == 0) pd_capturing();
    if (s_pd.state == 1 && !s_pd.after_s && g.guest_draws >= s_pd.min_draws) {
        if (pd_open_index())
            fprintf(s_pd.index, "frame %u (after a frame of %u guest draws)\n",
                    g.frames + 1, g.guest_draws);
        return;
    }
    if (s_pd.state == 2) {
        char path[1024];
        pd_close_pass();
        if (s_pd.state != 2) return;               /* that pass was the last */
        snprintf(path, sizeof path, "%s/present%03u.ppm", s_pd.dir, s_pd.pass);
        pd_write_surface(presented, path);
        fprintf(s_pd.index, "present%03u: surface %u 0x%08X, %u guest draws\n",
                s_pd.pass, presented, g.surfaces[presented].offset, g.guest_draws);
        fflush(s_pd.index);
    }
}

static void sink_end(void* user, const rsx_dispatch* r)
{
    (void)user; (void)r;
    if (s_ep_on < 0) s_ep_on = getenv("PORT_ENG_PROFILE") ? 1 : 0;
    double ep_t = s_ep_on > 0 ? ep_now() : 0;
    if (s_ep_on > 0) s_ep_draws++;
    if (!g.ready || !dc.n_packets || !dc.fetch_ok) return;
    /* Mixed geometry sources have no defined concatenation here. Reject the
     * whole group instead of drawing partial/misordered geometry. */
    if (dc.n_immediate && (dc.n_arr || dc.n_idx || dc.inl_bytes ||
                          r->inline_dropped != dc.inline_dropped_at_begin)) return;

    const u32 prim = g.rsx.current_primitive;
    /* Everything that becomes triangles -- lists, strips, fans, quads, quad
     * strips and polygons -- is REBUILT into one triangle list through an
     * index buffer. A host strip topology cannot express a restart cut, which
     * is the whole reason the reference engine rebuilds them, and rebuilding
     * is also what lets repeated references share an uploaded vertex. Points
     * and lines pass through as the guest issued them, and anything left that
     * would need an expansion this engine does not have is dropped rather
     * than drawn as something else. */
    rsx_topology topology = RSX_TOPOLOGY_TRIANGLES;
    int scratch = 0;
    const int rebuild = eng_topology_rebuild(prim, 0, &scratch) != 0;
    if (!rebuild) {
        if (rsx_primitive_needs_expansion(prim)) return;
        topology = rsx_primitive_topology(prim);
        if (topology == RSX_TOPOLOGY_UNSUPPORTED) return;
    }

    rsx_vertex_layout_plan layout;
    eng_vertex_layout(&layout);
    dc_fetch(&layout, rebuild);
    EP_MARK(EP_FETCH);
    if (!dc.n_verts || !dc.fetch_ok) return;

    int indexed = 0;
    u32 n_draw = dc.n_source_refs;
    if (rebuild) {
        if (!eng_topology_rebuild(prim, dc.refs_remapped, &indexed)) return;
        n_draw = indexed
            ? rsx_draw_engine_topology_index_count(prim, dc.n_source_refs,
                                                   dc.cuts, dc.n_cuts)
            : dc.n_source_refs - dc.n_source_refs % 3u;
    }
    if (!n_draw) return;

    rsx_be_render_state rs;
    rsx_draw_engine_decode_render_state(&g.rsx, &rs);

    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n_targets = eng_current_target_set(targets);
    if (!n_targets) return;
    const u32 target = targets[0];

    rsx_dsp_surface sf;
    rsx_dsp_viewport vp;
    rsx_dsp_get_surface(&g.rsx, &sf);
    rsx_dsp_get_viewport(&g.rsx, &vp);
    const u32 zslot = eng_zdepth_get(sf.zeta_location, sf.zeta_offset,
                                     sf.clip_w, sf.clip_h);
    EP_MARK(EP_TARGETS);

    /* A guest program pair that will not translate has no fallback: the draw
     * is dropped, as the reference engine drops it. Substituting the built-in
     * program would draw the geometry in the wrong colours, which is harder to
     * see than a missing object and hides the translation failure. */
    int pipeline_is_fixed = 1;
    u32 tex_used = 0;
    u64 fp_hash = 0;
    const u32 pipeline = eng_pipeline_get(&layout, &rs,
                                          eng_surface_format(sf.color_format),
                                          n_targets, &pipeline_is_fixed, &tex_used,
                                          &fp_hash);
    EP_MARK(EP_PIPELINE);
    if (!pipeline) return;
    eng_native_shader_stats(fp_hash);
    if (fp_hash && eng_debug_fp(fp_hash, pipeline)) return;

    /* Textures before any pipeline or target binding: a cache refresh can
     * replace a resource, and the backend is free to submit while doing it. */
    u32 textures[RSX_BE_MAX_TEXTURES];
    rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES];
    u32 vtextures[RSX_BE_MAX_VERTEX_TEXTURES];
    rsx_be_sampler_desc vsamplers[RSX_BE_MAX_VERTEX_TEXTURES];
    memset(textures, 0, sizeof textures);
    memset(samplers, 0, sizeof samplers);
    memset(vtextures, 0, sizeof vtextures);
    memset(vsamplers, 0, sizeof vsamplers);
    const u32 tex_mask = sink_bind_textures(targets, n_targets, zslot, tex_used,
                                            textures, samplers);
    if (tex_mask == ENG_INVALID) return;
    const u32 vtex_mask = sink_bind_vertex_textures(eng_vtex_mask(), vtextures,
                                                    vsamplers);
    EP_MARK(EP_TEXTURES);

    if (indexed) {
        if (!dc_reserve_indices(n_draw)) return;
        rsx_draw_engine_write_topology_indices(
            prim, dc.n_source_refs, dc.cuts, dc.n_cuts,
            dc.refs_remapped ? dc.ref_remap.occurrence_to_unique : NULL,
            g.indices);
    }

    /* The transform constant block, then the viewport epilogue the vertex
     * program's tail multiplies by: RSX window coordinates mapped into the
     * host's clip space (rsx_live_draw.c:6143-6156). */
    const float W = sf.clip_w ? (float)sf.clip_w : (float)g.width;
    const float H = sf.clip_h ? (float)sf.clip_h : (float)g.height;
    /* The guest viewport is in pixels; an antialiased surface's clip is in
     * samples (aa_sx x aa_sy per pixel), so map NDC over the pixel extent. */
    const float Wv = W / (float)sf.aa_sx;
    const float Hv = H / (float)sf.aa_sy;
    float xf[8] = { 1, 1, 1, 0, 0, 0, 0, 0 };
    if (vp.scale[0] != 0.0f || vp.translate[0] != 0.0f) {
        xf[0] = vp.scale[0] / (Wv * 0.5f);
        xf[1] = -(vp.scale[1] / (Hv * 0.5f));
        xf[2] = vp.scale[2];
        xf[4] = (vp.translate[0] - Wv * 0.5f) / (Wv * 0.5f);
        xf[5] = -((vp.translate[1] - Hv * 0.5f) / (Hv * 0.5f));
        xf[6] = vp.translate[2];
    }
    memcpy(g.vp_cb, g.rsx.constants, RSX_DSP_NUM_CONSTANTS * 16u);
    memcpy(g.vp_cb + RSX_DSP_NUM_CONSTANTS * 16u, xf, sizeof xf);

    /* The buffered fragment constants, then fp_alpha: the layout
     * rsx_fp_decompile_buffered_ex compiled the shader against. */
    const u32 nslots = g.fp_constants.count ? g.fp_constants.count : 1u;
    const u32 fp_bytes = (nslots + 1u) * 16u;
    if (g.fp_cb_cap < fp_bytes) {
        u8* n = (u8*)realloc(g.fp_cb, fp_bytes);
        if (!n) return;
        g.fp_cb = n;
        g.fp_cb_cap = fp_bytes;
    }
    memset(g.fp_cb, 0, fp_bytes);
    if (g.fp_constants.count)
        memcpy(g.fp_cb, g.fp_constants.values, g.fp_constants.count * 16u);
    { float* alpha = (float*)(g.fp_cb + nslots * 16u);
      alpha[0] = rsx_fp_alpha_ref(rs.alpha_ref_raw, rs.alpha_ref_format);
      alpha[1] = alpha[2] = alpha[3] = 0.0f; }

    EP_MARK(EP_CONSTANTS);
    pd_note(targets, n_targets, zslot, &rs, pipeline, tex_mask);

    /* The depth attachment is cleared the first time it is bound, so a title
     * that never clears its shadow zeta still tests against something. */
    const u32 depth_handle = (zslot != ENG_INVALID) ? g.zdepths[zslot].handle : 0;
    if (zslot != ENG_INVALID && !g.zdepths[zslot].cleared) {
        g.be->clear_depth_stencil(g.be->user, depth_handle,
                                  RSX_BE_CLEAR_DEPTH | RSX_BE_CLEAR_STENCIL,
                                  1.0f, 0);
        g.zdepths[zslot].cleared = 1;
        g.zdepths[zslot].had_write = 0;
    }

    u32 handles[RSX_BE_MAX_COLOR_TARGETS];
    for (u32 i = 0; i < n_targets; i++) handles[i] = g.surfaces[targets[i]].handle;
    g.be->bind_targets(g.be->user, handles, n_targets, depth_handle);
    g.be->bind_pipeline(g.be->user, pipeline);
    g.be->bind_vs_constants(g.be->user, g.vp_cb, ENG_VP_CB_BYTES);
    g.be->bind_ps_constants(g.be->user, g.fp_cb, fp_bytes);
    g.be->bind_textures(g.be->user, textures, samplers, tex_mask);
    g.be->bind_vertex_textures(g.be->user, vtextures, vsamplers, vtex_mask);
    g.be->set_viewport(g.be->user, 0.0f, 0.0f, W, H);

    /* The guest scissor intersected with the surface. The nv40 reset is a
     * full 4096x4096 window and a never-written register reads 0 here, which
     * the w == 0 test treats as no scissor, so only a real game scissor
     * narrows anything (rsx_live_draw.c:6180-6197). */
    {
        u32 sx = 0, sy = 0;
        u32 sw = g.surfaces[target].w, sh = g.surfaces[target].h;
        const u32 h = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL);
        const u32 v = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
        /* The scissor is in pixels: scale it to the sample grid. */
        const u32 gx = (h & 0xFFFFu) * sf.aa_sx, gw = (h >> 16) * sf.aa_sx;
        const u32 gy = (v & 0xFFFFu) * sf.aa_sy, gh = (v >> 16) * sf.aa_sy;
        if (gw > 0 && gh > 0) {
            u32 right = sx + sw, bottom = sy + sh;
            if (gx > sx) sx = gx;
            if (gy > sy) sy = gy;
            if (gx + gw < right)  right = gx + gw;
            if (gy + gh < bottom) bottom = gy + gh;
            sw = right > sx ? right - sx : 0;
            sh = bottom > sy ? bottom - sy : 0;
        }
        g.be->set_scissor(g.be->user, sx, sy, sw, sh);
    }
    /* Dynamic, and deliberately outside the pipeline key. */
    g.be->set_stencil_ref(g.be->user,
                          rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu);
    /* The bounds too: a deferred renderer moves them between its light and
     * sky passes without changing anything else. Raw floats, as written. */
    if (g.be->set_depth_bounds) {
        const u32 lo = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MIN);
        const u32 hi = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MAX);
        float fmin, fmax;
        memcpy(&fmin, &lo, sizeof fmin);
        memcpy(&fmax, &hi, sizeof fmax);
        g.be->set_depth_bounds(g.be->user, fmin, fmax);
    }

    const u32 uploaded = indexed ? dc.n_verts : n_draw;
    g.be->draw(g.be->user, topology, dc.verts, uploaded, layout.stride,
               indexed ? g.indices : NULL, indexed ? n_draw : 0);
    /* Counted only when the draw ran the guest's OWN programs, which is what
     * the test hook means: a draw through the built-in pair is a draw, not
     * evidence that the decompile-translate-compile path worked. */
    if (!pipeline_is_fixed) g.guest_draws++;
    EP_MARK(EP_RECORD);

    if (rs.color_mask) eng_surfaces_wrote(targets, n_targets);
    if (zslot != ENG_INVALID && rs.depth_test && rs.depth_write) {
        g.zdepths[zslot].had_write = 1;
        eng_zdepth_wrote(zslot, &sf);
    }
}

static void sink_clear(void* user, const rsx_dispatch* r, u32 mask)
{
    (void)user; (void)r;
    if (!g.ready) return;
    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n_targets = eng_current_target_set(targets);
    if (!n_targets) return;
    if (pd_capturing()) {
        rsx_dsp_surface zs;
        rsx_dsp_get_surface(&g.rsx, &zs);
        pd_note(targets, n_targets,
                eng_zdepth_get(zs.zeta_location, zs.zeta_offset, zs.clip_w, zs.clip_h),
                NULL, 0, 0);
    }

    if (mask & (RSX_CLEAR_COLOR_R | RSX_CLEAR_COLOR_G |
                RSX_CLEAR_COLOR_B | RSX_CLEAR_COLOR_A)) {
        const u32 c = rsx_dsp_clear_color(&g.rsx);
        const float rgba[4] = {
            (float)((c >> 16) & 0xFF) / 255.0f,
            (float)((c >>  8) & 0xFF) / 255.0f,
            (float)( c        & 0xFF) / 255.0f,
            (float)((c >> 24) & 0xFF) / 255.0f,
        };
        /* Every target the set names, not only A: a deferred pass clears its
         * whole G-buffer in one CLEAR_SURFACE, and B, C and D would otherwise
         * keep whatever the last frame left in them. */
        for (u32 i = 0; i < n_targets; i++)
            g.be->clear_color(g.be->user, g.surfaces[targets[i]].handle, rgba);
        eng_surfaces_wrote(targets, n_targets);
    }
    if (mask & (RSX_CLEAR_DEPTH | RSX_CLEAR_STENCIL)) {
        rsx_dsp_surface sf;
        rsx_dsp_get_surface(&g.rsx, &sf);
        const u32 zslot = eng_zdepth_get(sf.zeta_location, sf.zeta_offset,
                                         sf.clip_w, sf.clip_h);
        if (zslot == ENG_INVALID) return;
        u32 flags = 0;
        if (mask & RSX_CLEAR_DEPTH)   flags |= RSX_BE_CLEAR_DEPTH;
        if (mask & RSX_CLEAR_STENCIL) flags |= RSX_BE_CLEAR_STENCIL;
        /* ZSTENCIL_CLEAR_VALUE is laid out as the zeta is: depth24 << 8 |
         * stencil8 for Z24S8, a bare depth16 for Z16 (SURFACE_FORMAT depth
         * field 1). Read as Z24S8, a Z16 surface's 0xFFFF -- its far plane --
         * would clear it to 255/16777215, nearly the near plane, and every
         * LESS or LEQUAL draw into it would then fail. The nv40 reset
         * 0xFFFFFF00 seeded by rsx_dispatch_init clears to 1.0 / 0. */
        const u32 zs = rsx_dsp_reg(&g.rsx, M_ZSTENCIL_CLEAR);
        const int z16 = sf.depth_format == 1u;
        const float depth = !zs ? 1.0f
                          : z16 ? (float)(zs & 0xFFFFu) / 65535.0f
                                : (float)(zs >> 8) / 16777215.0f;
        g.be->clear_depth_stencil(g.be->user, g.zdepths[zslot].handle, flags,
                                  depth, z16 ? 0 : (u8)(zs & 0xFFu));
        g.zdepths[zslot].cleared = 1;
        if (mask & RSX_CLEAR_DEPTH) {
            /* A clear invalidates the older published depth image; the next
             * texture consumer resolves the newly written pass exactly once. */
            g.zdepths[zslot].had_write = 0;
            g.zdepths[zslot].snapshot_valid = 0;
            eng_zdepth_wrote(zslot, &sf);
        }
    }
}

/* Resolve a flip's buffer id to a REGISTERED surface rather than whatever is
 * currently bound: the live target at that instant is often an offscreen
 * shadow or post-process surface, and copying it presents black despite the
 * scene's draws having executed (rsx_live_draw.c:7557-7570). */
static u32 eng_present_surface(u32 buffer_id)
{
    if (buffer_id < 8 && g.display_buffers[buffer_id].valid) {
        const eng_display_buffer* d = &g.display_buffers[buffer_id];
        const u32 i = eng_surface_newest(d->location, d->offset);
        if (i != ENG_INVALID) return i;
    }
    return eng_current_surface();
}

static void eng_present(u32 buffer_id)
{
    port_eng_profile_frame();
    if (!g.ready) return;
    const u32 target = eng_present_surface(buffer_id);
    if (target == ENG_INVALID) return;
    if (getenv("PS3RECOMP_METAL_FRAME_DUMP") && g.frames % 120 == 0) {
        u32 current = eng_current_surface();
        fprintf(stderr, "[rsx capture] frame=%u buffer=%u selected=%u current=%u draws=%u surfaces=%u\n",
                g.frames, buffer_id, target, current, g.guest_draws, g.n_surfaces);
        for (u32 i = 0; i < g.n_surfaces; ++i)
            fprintf(stderr, "[rsx capture] surface %u loc=%u offset=%08X size=%ux%u handle=%u\n",
                    i, g.surfaces[i].location, g.surfaces[i].offset,
                    g.surfaces[i].w, g.surfaces[i].h, g.surfaces[i].handle);
    }
    pd_present(target);
    g.last_present_surface = target;
    g.be->present(g.be->user, g.surfaces[target].handle);
    g.frames++;
    g.last_guest_draws = g.guest_draws;
    g.guest_draws = 0;
}

static void sink_flip(void* user, const rsx_dispatch* r, u32 arg)
{
    (void)user; (void)r;
    g.last_flip_buffer = arg & 7u;
    eng_present(g.last_flip_buffer);
}

/* ---- public API ---------------------------------------------------------- */

void rsx_draw_engine_set_backend(const rsx_draw_backend* backend)
{
    g.be = backend;
}

void rsx_draw_engine_set_default(int on)
{
    g.default_on = on;
}

int rsx_draw_engine_enabled(void)
{
    static int cached = -1;
    static int env_seen = 0;
    static int env_on = 0;
    if (!env_seen) {
        const char* e = getenv("PS3RECOMP_RSX_ENGINE");
        env_seen = 1;
        if (e && *e) env_on = (strcmp(e, "dispatch") == 0) ? 1 : -1;
    }
    /* The environment is authoritative in both directions; without it the
     * backend's own default decides. Cached after the first backend has
     * registered, so the FIFO walker pays one compare. */
    const int on = env_on > 0 ? 1 : (env_on < 0 ? 0 : g.default_on);
    if (!g.be) return 0;
    if (cached < 0) cached = on;
    return cached;
}

int rsx_draw_engine_init(u32 width, u32 height)
{
    if (!g.be) return -1;
    g.width  = width  ? width  : 1280;
    g.height = height ? height : 720;
    { const char* e = getenv("PS3RECOMP_ENG_TEXHASH_FULL");
      s_texhash_full_always = e && *e && strcmp(e, "0") != 0; }
    g.vp_cb = (u8*)calloc(1, ENG_VP_CB_BYTES);
    if (!g.vp_cb) return -1;
    if (g.be->init && g.be->init(g.be->user, g.width, g.height) != 0) {
        free(g.vp_cb); g.vp_cb = NULL;
        return -1;
    }
    rsx_dispatch_sink sink;
    memset(&sink, 0, sizeof sink);
    sink.clear            = sink_clear;
    sink.begin            = sink_begin;
    sink.end              = sink_end;
    sink.draw_arrays      = sink_draw_arrays;
    sink.draw_index_array = sink_draw_index;
    sink.inline_array     = sink_inline_array;
    sink.immediate_vertex = sink_immediate_vertex;
    sink.flip             = sink_flip;
    rsx_dispatch_init(&g.rsx, &sink);
    g.ready = 1;
    /* Display buffers the title registered before the backend came up. */
    cellGcm_replay_display_buffers_to_engine();
    fprintf(stderr, "[rsx engine] register-file draw engine up (%ux%u)\n",
            g.width, g.height);
    return 0;
}

void rsx_draw_engine_shutdown(void)
{
    if (!g.be) return;
    if (g.ready && g.be->submit_and_wait)
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_SHUTDOWN);
    for (u32 i = 0; i < g.n_textures; i++)
        if (g.textures[i].handle) g.be->texture_release(g.be->user, g.textures[i].handle);
    for (u32 i = 0; i < g.n_pipelines; i++)
        if (g.pipelines[i].handle) g.be->pipeline_release(g.be->user, g.pipelines[i].handle);
    for (u32 i = 0; i < g.n_surfaces; i++) {
        if (g.surfaces[i].feedback) g.be->texture_release(g.be->user, g.surfaces[i].feedback);
        if (g.surfaces[i].handle) g.be->color_target_release(g.be->user, g.surfaces[i].handle);
    }
    for (u32 i = 0; i < g.n_zdepths; i++)
        if (g.zdepths[i].handle) g.be->depth_target_release(g.be->user, g.zdepths[i].handle);
    if (g.ready && g.be->shutdown) g.be->shutdown(g.be->user);

    rsx_draw_engine_set_guest_memory(NULL, NULL);
    free(dc.refs); free(dc.cuts); free(dc.verts); free(dc.immediate);
    rsx_vertex_remap_destroy(&dc.ref_remap);
    memset(&dc, 0, sizeof dc);
    free(g.tex_staging); free(g.vp_cb); free(g.fp_cb); free(g.indices);
    const rsx_draw_backend* be = g.be;
    memset(&g, 0, sizeof g);
    g.be = be;
}

/* ---- native 2D pass (docs/RENDERER.md) ------------------------------------
 * PORT_NATIVE_PASS=hud puts, in place of a 2D draw of the game, a
 * NO_OPERATION carrying PORT_NATIVE_MARK | record id (port/graphics/
 * native_pass.cpp). Reaching it here draws the record: the game's effect
 * SH_PRETRANS_TEX_COL_P (texture times colour, positions already in clip
 * space) with this engine's targets, render state, viewport and scissor at
 * this point of the stream, its texture through this engine's cache, and the
 * record's own triangles. */
#include "../../include/port_native_pass.h"
#define ENG_NATIVE_PASS 1

/* The vertex program: only the record's three attributes, so the compacted
 * layout's slots 0, 1, 2 are its inputs in order (the built-in kEngFixedVS
 * declares all sixteen). Position through, then the viewport epilogue. */
static const char* const kEngNativeVS =
"struct VSInput { float4 a0:ATTR0; float4 a3:ATTR3; float4 a8:ATTR8; };\n"
"struct VSOutput {\n"
"    float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1;\n"
"    float4 fog:FOG;\n"
"    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3;\n"
"    float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7;\n"
"    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n"
"};\n"
"cbuffer VPConst : register(b0) {\n"
"    float4 vp_c[512];\n"
"    float4 vp_posscale;\n"
"    float4 vp_posoffset;\n"
"};\n"
"VSOutput main(VSInput input) {\n"
"    float4 _p = input.a0;\n"
"    VSOutput Out;\n"
"    Out.pos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n"
"    Out.col0 = input.a3; Out.col1 = float4(0,0,0,1); Out.fog = (float4)0;\n"
"    Out.t0 = input.a8; Out.t1 = (float4)0; Out.t2 = (float4)0; Out.t3 = (float4)0;\n"
"    Out.t4 = (float4)0; Out.t5 = (float4)0; Out.t6 = (float4)0; Out.t7 = (float4)0;\n"
"    Out.t8 = (float4)0; Out.t9 = (float4)0;\n"
"    return Out;\n"
"}\n";

/* Without native_pass.cpp in the build (PORT_NATIVE_PASS off) no marker is
 * ever written, and this stands in for it. */
__attribute__((weak)) const port_native_record* port_native_take(uint32_t id)
{
    (void)id;
    return NULL;
}

/* PORT_NATIVE_DEBUG=1: every native draw in solid magenta, to see its geometry. */
static const char* const kEngNativeDebugPS =
"struct PSInput { float4 position : SV_POSITION; float4 col0 : COLOR0; };\n"
"float4 main(PSInput input) : SV_TARGET { return float4(1.0, 0.0, 1.0, 1.0); }\n";

typedef struct { u64 key; u32 pipeline; } eng_native_pipe;
static eng_native_pipe s_native_pipes[128];
static u32 s_native_npipes;
static u32 s_native_by_program[ENG_NATIVE_PROGRAMS + 1];   /* the last: by translation */

static void eng_native_draw(u32 id)
{
    const port_native_record* rec = port_native_take(id);
    static int dbg = -1;
    if (dbg < 0) { const char* e = getenv("PORT_NATIVE_DEBUG"); dbg = e ? atoi(e) : 0; }
    if (!g.ready || !rec || !rec->vertex_count) return;

    rsx_be_render_state rs;
    rsx_draw_engine_decode_render_state(&g.rsx, &rs);
    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n_targets = eng_current_target_set(targets);
    if (!n_targets) return;
    const u32 target = targets[0];
    rsx_dsp_surface sf;
    rsx_dsp_viewport vp;
    rsx_dsp_get_surface(&g.rsx, &sf);
    rsx_dsp_get_viewport(&g.rsx, &vp);
    const u32 zslot = eng_zdepth_get(sf.zeta_location, sf.zeta_offset, sf.clip_w, sf.clip_h);

    rsx_vertex_layout_plan layout;
    rsx_vertex_layout_plan_init(&layout, (1u << 0) | (1u << 3) | (1u << 8));
    const rsx_be_format rt_fmt = eng_surface_format(sf.color_format);

    /* The program pair the game's flush bound: this engine's pipeline for it
     * (translated once, then cached), its structural hash, the texture units
     * it samples, and its constants collected into g.fp_constants. */
    int fixed = 1;
    u32 tex_used = 0;
    u64 fp_hash = 0;
    /* The translation's vertex inputs are the ones its vertex program reads,
     * compacted in order (eng_vertex_layout), not the record's three. */
    rsx_vertex_layout_plan glayout;
    eng_vertex_layout(&glayout);
    const u32 translated = eng_pipeline_get(&glayout, &rs, rt_fmt, n_targets, &fixed, &tex_used, &fp_hash);
    if (!translated) return;
    /* The pass's own vertex shader supplies the colour and one texture
     * coordinate, which is all the hand-written programs (ctrl 0xFF) read;
     * any other program goes with its translated vertex program (the
     * pipeline above, a native pixel shader when the table has one). */
    u32 prog = fixed ? ENG_NATIVE_PROGRAMS : eng_native_find(fp_hash);
    if (prog < ENG_NATIVE_PROGRAMS && kEngNativePrograms[prog].ctrl != 0xFFu) prog = ENG_NATIVE_PROGRAMS;
    if (dbg && prog == ENG_NATIVE_PROGRAMS) {
        static u64 seen[32];
        static u32 nseen;
        u32 i = 0;
        while (i < nseen && seen[i] != fp_hash) i++;
        if (i == nseen && nseen < 32) {
            u32 loc = 0;
            seen[nseen++] = fp_hash;
            fprintf(stderr, "[native-draw] by translation: fp %016llx at %08X (effect %s), %u constants, units %X\n",
                    (unsigned long long)fp_hash, rsx_dsp_fragment_program(&g.rsx, &loc), rec->effect,
                    g.fp_constants.count, tex_used);
        }
    }
    s_native_by_program[prog]++;

    u32 pipeline = translated;
    const u32 nslots = g.fp_constants.count ? g.fp_constants.count : 1u;
    if (prog < ENG_NATIVE_PROGRAMS || dbg == 1) {
        u64 key = rsx_draw_engine_hash_render_state(&rs, 0x4E41544956453244ull);   /* "NATIVE2D" */
        key = eng_fnv1a(&prog, sizeof prog, key);
        key = eng_fnv1a(&nslots, sizeof nslots, key);
        key = eng_fnv1a(&rt_fmt, sizeof rt_fmt, key);
        key = eng_fnv1a(&n_targets, sizeof n_targets, key);
        pipeline = 0;
        for (u32 i = 0; i < s_native_npipes; i++) if (s_native_pipes[i].key == key) pipeline = s_native_pipes[i].pipeline;
        if (!pipeline) {
            static char native_ps[16384];
            const eng_native_program* p = &kEngNativePrograms[prog < ENG_NATIVE_PROGRAMS ? prog : 0];
            if (!eng_native_ps(native_ps, sizeof native_ps, p, nslots, tex_used & 0xFFFFu, NULL, 0, &rs)) return;
            pipeline = g.be->pipeline_create(g.be->user, kEngNativeVS, dbg == 1 ? kEngNativeDebugPS : native_ps, &rs,
                                             &layout, layout.stride, rt_fmt, n_targets);
            if (!pipeline) {
                fprintf(stderr, "[native-draw] the shader for '%s' did not build:\n%s\n", p->name, native_ps);
                return;
            }
            if (s_native_npipes < 128) s_native_pipes[s_native_npipes++] = (eng_native_pipe){ key, pipeline };
        }
    }

    /* Textures: the units the program samples, as the game's flush bound
     * them, through this engine's own binding (its cache, render-target
     * surfaces, depth, feedback copies) with their samplers. */
    u32 textures[RSX_BE_MAX_TEXTURES];
    rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES];
    memset(textures, 0, sizeof textures);
    memset(samplers, 0, sizeof samplers);
    const u32 tex_mask = sink_bind_textures(targets, n_targets, zslot, tex_used, textures, samplers);
    if (tex_mask == ENG_INVALID) return;
    if (dbg >= 5) {
        static u32 shown;
        if (shown++ < 40)
            fprintf(stderr, "[native-draw] %s fp %016llx prog %u pipeline %u (translated %u), units %X mask %X tex0 %u, %u targets, %u consts, %u vertices, first (%.2f %.2f %.2f) col (%.2f %.2f %.2f %.2f) uv (%.2f %.2f)\n",
                    rec->effect, (unsigned long long)fp_hash, prog, pipeline, translated, tex_used, tex_mask, textures[0],
                    n_targets, g.fp_constants.count, rec->vertex_count, rec->vertices[0], rec->vertices[1], rec->vertices[2],
                    rec->vertices[4], rec->vertices[5], rec->vertices[6], rec->vertices[7], rec->vertices[8], rec->vertices[9]);
    }

    /* VPConst: the guest constants (a translated vertex program reads them;
     * the pass's own passes the position through), then the viewport
     * epilogue, as sink_end. */
    const float W = sf.clip_w ? (float)sf.clip_w : (float)g.width;
    const float H = sf.clip_h ? (float)sf.clip_h : (float)g.height;
    const float Wv = W / (float)sf.aa_sx, Hv = H / (float)sf.aa_sy;
    float xf[8] = { 1, 1, 1, 0, 0, 0, 0, 0 };
    if (vp.scale[0] != 0.0f || vp.translate[0] != 0.0f) {
        xf[0] = vp.scale[0] / (Wv * 0.5f);
        xf[1] = -(vp.scale[1] / (Hv * 0.5f));
        xf[2] = vp.scale[2];
        xf[4] = (vp.translate[0] - Wv * 0.5f) / (Wv * 0.5f);
        xf[5] = -((vp.translate[1] - Hv * 0.5f) / (Hv * 0.5f));
        xf[6] = vp.translate[2];
    }
    memcpy(g.vp_cb, g.rsx.constants, RSX_DSP_NUM_CONSTANTS * 16u);
    memcpy(g.vp_cb + RSX_DSP_NUM_CONSTANTS * 16u, xf, sizeof xf);
    const u32 fp_bytes = (nslots + 1u) * 16u;
    if (g.fp_cb_cap < fp_bytes) {
        u8* n = (u8*)realloc(g.fp_cb, fp_bytes);
        if (!n) return;
        g.fp_cb = n; g.fp_cb_cap = fp_bytes;
    }
    memset(g.fp_cb, 0, fp_bytes);
    if (g.fp_constants.count) memcpy(g.fp_cb, g.fp_constants.values, g.fp_constants.count * 16u);
    { float* alpha = (float*)(g.fp_cb + nslots * 16u);
      alpha[0] = rsx_fp_alpha_ref(rs.alpha_ref_raw, rs.alpha_ref_format); }

    const u32 depth_handle = (zslot != ENG_INVALID) ? g.zdepths[zslot].handle : 0;
    if (zslot != ENG_INVALID && !g.zdepths[zslot].cleared) {
        g.be->clear_depth_stencil(g.be->user, depth_handle, RSX_BE_CLEAR_DEPTH | RSX_BE_CLEAR_STENCIL, 1.0f, 0);
        g.zdepths[zslot].cleared = 1;
        g.zdepths[zslot].had_write = 0;
    }
    u32 handles[RSX_BE_MAX_COLOR_TARGETS];
    for (u32 i = 0; i < n_targets; i++) handles[i] = g.surfaces[targets[i]].handle;
    g.be->bind_targets(g.be->user, handles, n_targets, depth_handle);
    g.be->bind_pipeline(g.be->user, pipeline);
    g.be->bind_vs_constants(g.be->user, g.vp_cb, ENG_VP_CB_BYTES);
    g.be->bind_ps_constants(g.be->user, g.fp_cb, fp_bytes);
    g.be->bind_textures(g.be->user, textures, samplers, tex_mask);
    g.be->bind_vertex_textures(g.be->user, NULL, NULL, 0u);
    g.be->set_viewport(g.be->user, 0.0f, 0.0f, W, H);
    {
        u32 sx = 0, sy = 0, sw = g.surfaces[target].w, sh = g.surfaces[target].h;
        const u32 h = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL), v = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
        const u32 gx = (h & 0xFFFFu) * sf.aa_sx, gw = (h >> 16) * sf.aa_sx;
        const u32 gy = (v & 0xFFFFu) * sf.aa_sy, gh = (v >> 16) * sf.aa_sy;
        if (gw > 0 && gh > 0) {
            u32 right = sx + sw, bottom = sy + sh;
            if (gx > sx) sx = gx;
            if (gy > sy) sy = gy;
            if (gx + gw < right) right = gx + gw;
            if (gy + gh < bottom) bottom = gy + gh;
            sw = right > sx ? right - sx : 0;
            sh = bottom > sy ? bottom - sy : 0;
        }
        g.be->set_scissor(g.be->user, sx, sy, sw, sh);
    }
    g.be->set_stencil_ref(g.be->user, rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu);
    const float* vertices = rec->vertices;
    if (!rec->vertex_colour) {
        /* No colour attribute in the draw: the RSX's current value of
         * attribute 3, with the array path's rule (rsx_vertex_fetch_plan_init):
         * never written is white. */
        static float with_colour[PORT_NATIVE_MAX_VERTS * 12];
        float colour[4];
        rsx_dsp_vertex_default(&g.rsx, 3u, colour);
        if (colour[0] == 0.0f && colour[1] == 0.0f && colour[2] == 0.0f && colour[3] == 1.0f)
            colour[0] = colour[1] = colour[2] = 1.0f;
        memcpy(with_colour, rec->vertices, (size_t)rec->vertex_count * 48u);
        for (u32 v = 0; v < rec->vertex_count; v++) memcpy(&with_colour[v * 12 + 4], colour, 16u);
        vertices = with_colour;
    }
    u32 stride = layout.stride;
    if (pipeline == translated) {
        /* By translation: the record's attributes into the program's own
         * layout, anything else it reads at the RSX's current value. */
        static float repacked[PORT_NATIVE_MAX_VERTS * 16 * 4];
        stride = glayout.stride;
        float defaults[RSX_DSP_NUM_VERTEX_ATTR][4];
        for (u32 k = 0; k < glayout.count; k++) rsx_dsp_vertex_default(&g.rsx, glayout.attrs[k], defaults[k]);
        for (u32 v = 0; v < rec->vertex_count; v++) {
            float* out = repacked + (size_t)v * (stride / 4u);
            for (u32 k = 0; k < glayout.count; k++) {
                const u32 a = glayout.attrs[k];
                const float* src = a == 0 ? &vertices[v * 12] : a == 3 ? &vertices[v * 12 + 4] : a == 8 ? &vertices[v * 12 + 8] : defaults[k];
                memcpy(out + k * 4u, src, 16u);
            }
        }
        vertices = repacked;
    }
    g.be->draw(g.be->user, RSX_TOPOLOGY_TRIANGLES, vertices, rec->vertex_count, stride, NULL, 0);
    if (rs.color_mask) eng_surfaces_wrote(targets, n_targets);
    if (rs.depth_write && zslot != ENG_INVALID) g.zdepths[zslot].had_write = 1;

    if (dbg) {
        static u32 frames;
        if (++frames % 20000u == 0) {
            fprintf(stderr, "[native-draw] programs:");
            for (u32 i = 0; i <= ENG_NATIVE_PROGRAMS; i++)
                fprintf(stderr, " %s %u;", i < ENG_NATIVE_PROGRAMS ? kEngNativePrograms[i].name : "by translation",
                        s_native_by_program[i]);
            fprintf(stderr, "\n");
            memset(s_native_by_program, 0, sizeof s_native_by_program);
        }
    }
}

__attribute__((weak)) const char* port_native_probe_name(uint32_t index)
{
    (void)index;
    return NULL;
}

/* PORT_NATIVE_PROBE: right after a draw the game made itself, what it used:
 * the fragment program and its constants (as this engine collected them for
 * that draw), the enabled texture units, the targets and the render state. */
static void eng_native_probe(u32 index)
{
    const char* name = port_native_probe_name(index);
    u32 loc = 0;
    const u32 fp = rsx_dsp_fragment_program(&g.rsx, &loc);
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    rsx_be_render_state rs;
    rsx_draw_engine_decode_render_state(&g.rsx, &rs);
    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n_targets = eng_current_target_set(targets);
    fprintf(stderr, "[native-probe] %s: fp loc %u off %08X; %u targets (colour fmt %u, %ux%u, offsets %08X %08X); blend %u %X/%X,"
            " depth %u, alpha test %u, mask %X\n", name ? name : "?", loc, fp, n_targets, sf.color_format,
            sf.clip_w, sf.clip_h, sf.color_offset[0], sf.color_offset[1], rs.blend_enable, rs.sf_rgb, rs.df_rgb,
            rs.depth_test, rs.alpha_test_enable, rs.color_mask);
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        if (!t.enabled) continue;
        const u32 surf = eng_surface_newest(t.location, t.offset);
        fprintf(stderr, "[native-probe]   unit %u: fmt %02X %ux%u loc %u off %08X pitch %u%s, filter %08X wrap %08X\n", u,
                t.format, t.width, t.height, t.location, t.offset, t.pitch, surf != ENG_INVALID ? " (a render target)" : "",
                t.filter, t.wrap);
    }
    for (u32 i = 0; i < g.fp_constants.count; i++) {
        float c[4];
        memcpy(c, g.fp_constants.values[i], 16u);
        fprintf(stderr, "[native-probe]   c%u = (%g, %g, %g, %g)\n", i, c[0], c[1], c[2], c[3]);
    }
    for (u32 a = 0; a < 16; a++) {
        rsx_dsp_vertex_attr va;
        rsx_dsp_get_vertex_attr(&g.rsx, a, &va);
        if (va.type && va.size) fprintf(stderr, "[native-probe]   attr %u: type %u size %u stride %u offset %08X loc %u\n",
                                        a, va.type, va.size, va.stride, va.offset, va.location);
    }
    { const u8* vp_uc = NULL; const u8* fp_uc = NULL; u32 vp_n = 0, fp_size = 0; const eng_fp_memo* memo = NULL;
      if (eng_guest_programs_ex(&vp_uc, &vp_n, &fp_uc, &fp_size, &memo))
          fprintf(stderr, "[native-probe]   fp hash %016llx, vp %u instructions\n",
                  (unsigned long long)(memo ? memo->hash : eng_fp_debug_hash(fp_uc, fp_size)), vp_n); }
}

__attribute__((weak)) const port_native_mesh* port_native_mesh_take(uint32_t slot)
{
    (void)slot;
    return NULL;
}

/* PORT_NATIVE_3D=check: right after a 3D batch the game drew, does the
 * PPU's decoding of it match the vertex arrays and index buffer the draw set? */
static void eng_native_mesh_check(u32 slot)
{
    const port_native_mesh* m = port_native_mesh_take(slot);
    static u32 good, bad, shown;
    if (!m) return;
    int ok = 1;
    u32 covered = 0;
    for (u32 i = 0; i < m->n_streams; i++) {
        const port_native_stream* st = &m->streams[i];
        rsx_dsp_vertex_attr va;
        rsx_dsp_get_vertex_attr(&g.rsx, st->attr, &va);
        covered |= 1u << st->attr;
        const u32 off = st->offset & 0x7FFFFFFFu, loc = st->offset >> 31;
        if (va.type != st->type || va.size != st->size || va.stride != st->stride || va.offset != off || va.location != loc) {
            ok = 0;
            if (shown < 10) { shown++;
                fprintf(stderr, "[native-mesh] batch %08X attr %u: record type %u size %u stride %u offset %08X loc %u,"
                        " RSX type %u size %u stride %u offset %08X loc %u\n", m->batch, st->attr, st->type, st->size,
                        st->stride, off, loc, va.type, va.size, va.stride, va.offset, va.location); }
        }
    }
    for (u32 a = 0; a < 16; a++) {
        if (covered & (1u << a)) continue;
        rsx_dsp_vertex_attr va;
        rsx_dsp_get_vertex_attr(&g.rsx, a, &va);
        if (va.size && (m->attr_mask >> a & 1)) {
            ok = 0;
            if (shown < 10) { shown++;
                fprintf(stderr, "[native-mesh] batch %08X attr %u not in the record, RSX type %u size %u stride %u\n",
                        m->batch, a, va.type, va.size, va.stride); }
        }
    }
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(&g.rsx, &ia);
    if (ia.offset != m->index_offset || ia.is_u32) {
        ok = 0;
        if (shown < 10) { shown++;
            fprintf(stderr, "[native-mesh] batch %08X index offset %08X, RSX %08X (u32 %u)\n", m->batch, m->index_offset,
                    ia.offset, ia.is_u32); }
    }
    if (ok) good++; else bad++;
    if (((good + bad) & 4095u) == 0)
        fprintf(stderr, "[native-mesh] %u of %u batches decoded like the RSX saw them\n", good, good + bad);
}

/* PORT_NATIVE_3D=draw: the batch's draw from its record, through this
 * engine as the game's own commands would have set it: the vertex arrays
 * (every attribute not in the batch disabled), the 16-bit index buffer in
 * local memory, and the triangles in DRAW_INDEX_ARRAY runs of 256. */
static void eng_native_mesh_draw(u32 slot)
{
    const port_native_mesh* m = port_native_mesh_take(slot);
    if (!m || !m->index_count) return;
    /* cellGcmSetInvalidateVertexCache, as the draw begins with it */
    rsx_draw_engine_method(0x1710u, 0u);
    rsx_draw_engine_method(0x1714u, 0u);
    u32 covered = 0;
    for (u32 i = 0; i < m->n_streams; i++) {
        const port_native_stream* st = &m->streams[i];
        rsx_draw_engine_method(0x1680u + st->attr * 4u, st->offset);
        rsx_draw_engine_method(0x1740u + st->attr * 4u, ((u32)st->stride << 8) | ((u32)st->size << 4) | st->type);
        covered |= 1u << st->attr;
    }
    for (u32 a = 0; a < 16; a++)
        if (!(covered & (1u << a))) rsx_draw_engine_method(0x1740u + a * 4u, 2u);
    rsx_draw_engine_method(0x181Cu, m->index_offset);
    rsx_draw_engine_method(0x1820u, 0x10u);
    rsx_draw_engine_method(0x1808u, 5u);
    for (u32 first = 0; first < m->index_count; first += 256u) {
        const u32 n = m->index_count - first < 256u ? m->index_count - first : 256u;
        rsx_draw_engine_method(0x1824u, ((n - 1u) << 24) | first);
    }
    rsx_draw_engine_method(0x1808u, 0u);
}

void rsx_draw_engine_method(u32 method, u32 arg)
{
    if (!g.ready) return;
    /* The subchannel is a binding slot, not an engine selector, and a title
     * whose SPU-built command lists bind NV4097 elsewhere would otherwise
     * store its state in the wrong register bank.  Standard NV4097 methods
     * (< 0x2000) strip the subchannel with & 0x1FFC.  Driver methods
     * (0xE9xx, 0xEBxx) encode the subchannel bits as part of the address;
     * preserve them with the wider mask. */
    u32 m = (method >= 0xE000u) ? (method & 0xFFFCu) : (method & 0x1FFCu);
#ifdef ENG_NATIVE_PASS
    if (m == 0x0100u && (arg & 0xFFFF0000u) == PORT_NATIVE_MARK) { eng_native_draw(arg & 0xFFFFu); return; }
    if (m == 0x0100u && (arg & 0xFFFF0000u) == PORT_NATIVE_PROBE_MARK) { eng_native_probe(arg & 0xFFFFu); return; }
    if (m == 0x0100u && (arg & 0xFFFF0000u) == PORT_NATIVE_MESH_MARK) { eng_native_mesh_check(arg & 0xFFFFu); return; }
    if (m == 0x0100u && (arg & 0xFFFF0000u) == PORT_NATIVE_MESH_DRAW_MARK) { eng_native_mesh_draw(arg & 0xFFFFu); return; }
#endif
    rsx_dispatch_method(&g.rsx, m, arg);
}

void rsx_draw_engine_set_display_buffer(u32 buffer_id, u32 location, u32 offset,
                                        u32 pitch, u32 width, u32 height)
{
    if (buffer_id >= 8) return;
    eng_display_buffer* d = &g.display_buffers[buffer_id];
    d->location = location;
    d->offset = offset;
    d->pitch = pitch;
    d->width = width;
    d->height = height;
    d->valid = width && height;
}

void rsx_draw_engine_flush(void)
{
    if (g.ready && g.be->submit_and_wait)
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
}

void rsx_draw_engine_present(void)
{
    /* A host that drives the flip itself gets whichever buffer the guest's
     * own last flip named, and display buffer 0 before there has been one:
     * a runner that both consumes 0xE944 and calls here would otherwise
     * re-present a double-buffered title's OTHER scanout. Presenting twice is
     * harmless either way -- the engine never clears the surface, so a second
     * present just blits the same image again. */
    eng_present(g.last_flip_buffer);
}

void rsx_draw_engine_present_buffer(u32 buffer_id)
{
    g.last_flip_buffer = buffer_id & 7u;
    eng_present(g.last_flip_buffer);
}

void rsx_draw_engine_note_flip(u32 buffer_id)
{
    g.last_flip_buffer = buffer_id & 7u;
}

u32 rsx_draw_engine_guest_draws(void)
{
    return g.last_guest_draws;
}

u32 rsx_draw_engine_readback_center(void)
{
    if (!g.ready || !g.be->readback) return 0;
    const u32 slot = g.last_present_surface;
    if (slot >= g.n_surfaces) return 0;
    const eng_surface* s = &g.surfaces[slot];
    if (!s->handle || s->fmt != RSX_BE_FMT_R8G8B8A8 || !s->w || !s->h) return 0;
    u8 px[4] = { 0, 0, 0, 0 };
    g.be->readback(g.be->user, s->handle, s->w / 2u, s->h / 2u, 1, 1, px, 4);
    /* Decoded rows are R,G,B,A; the guest's own clear colour is A8R8G8B8, and
     * a host comparing the two wants them in the same order. */
    return ((u32)px[3] << 24) | ((u32)px[0] << 16) |
           ((u32)px[1] << 8)  |  (u32)px[2];
}
