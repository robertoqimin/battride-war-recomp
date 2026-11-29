/* Native bone-palette loop.
 *
 * The title's skinning update (func_005AAC60 in BLJS10220) ends in a loop over
 * a model's bones: the bone's world matrix (node+0xC0) times its inverse bind
 * matrix (bone+0x60), transposed, written to the palette entry node+0x114
 * names. Each bone was some eighty guest accesses, most of them to scratch on
 * the guest stack, and 3.9% of the game's main thread.
 *
 * scripts/build/generate.py puts port_palette_loop() in front of the loop's
 * label and port_palette_done() after its exit's (recompile.json,
 * palette_loop). The native loop does the same operations in the same order
 * on registers held in locals, with the same flush and NaN rules
 * (include/ppu_vmx.h), and leaves the guest registers as the lifted loop
 * does. The scratch it does not write is dead once the loop ends.
 *
 * PORT_PPU_PALETTE=0 runs the lifted loop. PORT_PPU_NATIVE=0 too;
 * PORT_PPU_NATIVE=check runs the lifted loop and compares its palette entries
 * and registers with the native result. */
#include "port_ppu_memory.h"
#include "ppu_vmx.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__GNUC__) && defined(__SSE4_1__) && defined(__FMA__) && (!defined(_WIN32) || defined(__MINGW32__))
namespace {

int palette_mode()                      /* 0 lifted, 1 native, 2 check */
{
    static int mode = -1;               /* benign race: same value either way */
    if (mode < 0) {
        const char* p = std::getenv("PORT_PPU_PALETTE");
        const char* v = std::getenv("PORT_PPU_NATIVE");
        const int native = !v ? 1 : !std::strcmp(v, "check") ? 2 : std::atoi(v) ? 1 : 0;
        mode = p && !std::atoi(p) ? 0 : native;
    }
    return mode;
}

struct entry { uint32_t ea; __m128i row[4]; };

inline __attribute__((always_inline)) __m128i ld(uint64_t ea, uint32_t vscr)
{
    __m128i v;
    vm_raw_ld16(&v, ea & ~0xFULL);
    return vmx_vflush(vmx_ld(&v), vscr);
}
inline __attribute__((always_inline)) __m128i madd(__m128i a, __m128i b, __m128i c, uint32_t vscr)
{   /* vmaddfp d, a, c, b: a*c + b */
    return vmx_vflush(vmx_vfix(_mm_castps_si128(_mm_fmadd_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(c),
                                                             _mm_castsi128_ps(b)))), vscr);
}
inline __attribute__((always_inline)) __m128i add(__m128i a, __m128i b, uint32_t vscr)
{
    return vmx_vflush(vmx_vvnan2(_mm_castps_si128(_mm_add_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b))), a, b), vscr);
}
#define SPLAT(v, n) _mm_shuffle_epi32((v), (n) * 0x55)

/* The 64 bytes of one entry, as the lifted loop's sixteen word stores. */
inline void store(uint32_t ea, const __m128i (&row)[4])
{
    const __m128i swap = _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    if (port_ppu_store_fast(ea, 64) && ea + 64u <= port_ppu_store_end) {
        for (int i = 0; i < 4; i++)
            _mm_storeu_si128((__m128i*)(vm_base + ea + i * 16), _mm_shuffle_epi8(row[i], swap));
        return;
    }
    for (int i = 0; i < 16; i++) {
        uint32_t w[4];
        _mm_storeu_si128((__m128i*)w, row[i / 4]);
        vm_write32((uint64_t)(uint32_t)(ea + i * 4), w[i % 4]);
    }
}

/* The loop from its first instruction. Writes each entry (or collects them in
 * `out`) and the registers the lifted loop leaves. */
void palette(ppu_context* c, std::vector<entry>* out)
{
    uint64_t r0 = c->gpr[0], r4 = c->gpr[4], r5 = c->gpr[5], r7 = c->gpr[7], r8 = c->gpr[8];
    uint64_t r9 = c->gpr[9], r10 = c->gpr[10], r11 = c->gpr[11];
    const uint64_t r6 = c->gpr[6], r17 = c->gpr[17], r29 = c->gpr[29];
    const uint32_t so = (c->xer >> 31) & 1u, vscr = c->vscr;
    uint32_t cr = c->cr;
    bool any = false;
    __m128i raw16 = _mm_setzero_si128(), v0 = raw16, v1 = raw16, v2 = raw16, v3 = raw16, v4 = raw16, v5 = raw16,
            v6 = raw16, v7 = raw16, v8 = raw16, v9 = raw16, v10 = raw16, v11 = raw16, v12 = raw16, v13 = raw16,
            raw18 = raw16, v17 = raw16, v18 = raw16, v19 = raw16;
    const auto field = [&cr](int shift, uint32_t v) { cr = (cr & ~(0xFu << shift)) | (v << shift); };
    const auto raw = [](uint64_t ea) { __m128i v; vm_raw_ld16(&v, ea & ~0xFULL); return v; };
    const auto flat = [vscr](const __m128i& v) { return vmx_vflush(vmx_ld(&v), vscr); };

    for (;;) {
        r9 = vm_read32(r6 + 0x0);
        r11 = r5 + r9;
        r7 = (uint32_t)r11;
        {   /* The next bones' matrices, and the node two bones on. */
            const uint32_t bone = (uint32_t)r11;
            __builtin_prefetch(vm_base + (uint32_t)(bone + 4 * 0x160 + 0x10));
            __builtin_prefetch(vm_base + (uint32_t)(bone + 4 * 0x160 + 0x60));
            __builtin_prefetch(vm_base + (uint32_t)(bone + 4 * 0x160 + 0x9F));
            if ((uint32_t)r4 + 2u < (uint32_t)r8) {
                const uint32_t node = vm_read32((uint64_t)(uint32_t)(bone + 2 * 0x160 + 0x10));
                __builtin_prefetch(vm_base + (uint32_t)(node + 0xC0));
                __builtin_prefetch(vm_base + (uint32_t)(node + 0xFF));
                __builtin_prefetch(vm_base + (uint32_t)(node + 0x114));
            }
        }
        r10 = vm_read32(r7 + 0x10);
        field(28, (((int32_t)r10 < 0) ? 8u : ((int32_t)r10 > 0) ? 4u : 2u) | so);
        if (r10) {
            r7 = (uint32_t)r10;
            r0 = vm_read32(r7 + 0x114);
            field(24, (((int32_t)r0 < 0) ? 8u : ((int32_t)r0 > 0) ? 4u : 2u) | so);
            if ((int32_t)r0 >= 0) {
                r7 = r10 + 0xC0;
                const __m128i zero = ld(r17, vscr);
                r11 += 0x60;
                const uint64_t node = (uint32_t)r7, bone = (uint32_t)r11;
                r9 = (uint32_t)(r29 + (uint32_t)((uint32_t)r0 << 6));
                /* The lifted code's vector registers by name; its constant v16
                 * is `zero`. Splats are taken of the raw words (a denormal is
                 * flushed by the multiply that reads it), as are its loads. */
                const __m128i a0 = raw(node), a1 = raw(node + 0x10), a2 = raw(node + 0x20), a3 = raw(node + 0x30);
                const __m128i w0 = flat(a0), w1 = flat(a1), w2 = flat(a2), w3 = flat(a3);
                const __m128i raw_b3 = raw(bone + 0x30), raw_b2 = raw(bone + 0x20);
                const __m128i b0 = ld(bone, vscr), b1 = ld(bone + 0x10, vscr), b2 = flat(raw_b2), b3 = flat(raw_b3);

                v3 = madd(b0, zero, SPLAT(w0, 0), vscr);
                v19 = madd(b1, zero, SPLAT(w0, 1), vscr);
                v8 = madd(b2, v3, SPLAT(w0, 2), vscr);
                v11 = madd(b3, v19, SPLAT(w0, 3), vscr);
                v8 = add(v8, v11, vscr);
                v1 = madd(b0, zero, SPLAT(w1, 0), vscr);
                v0 = madd(b1, zero, SPLAT(w1, 1), vscr);
                v11 = madd(b2, v1, SPLAT(w1, 2), vscr);
                v5 = madd(b3, v0, SPLAT(w1, 3), vscr);
                v5 = add(v11, v5, vscr);
                v0 = madd(b0, zero, SPLAT(w2, 0), vscr);
                v6 = madd(b1, zero, SPLAT(w2, 1), vscr);
                v2 = madd(b2, v0, SPLAT(w2, 2), vscr);
                v3 = madd(b3, v6, SPLAT(w2, 3), vscr);
                v9 = add(v2, v3, vscr);
                v12 = madd(b0, zero, SPLAT(w3, 0), vscr);
                v10 = madd(b1, zero, SPLAT(w3, 1), vscr);
                v6 = madd(b2, v12, SPLAT(w3, 2), vscr);
                v7 = madd(b3, v10, SPLAT(w3, 3), vscr);
                v4 = add(v6, v7, vscr);
                v3 = _mm_unpacklo_epi32(v8, v9);
                v2 = _mm_unpackhi_epi32(v8, v9);
                v1 = _mm_unpacklo_epi32(v5, v4);
                v11 = _mm_unpackhi_epi32(v5, v4);
                v13 = _mm_unpacklo_epi32(v3, v1);
                v9 = _mm_unpackhi_epi32(v3, v1);
                v0 = _mm_unpackhi_epi32(v2, v11);
                v8 = _mm_unpacklo_epi32(v2, v11);
                v17 = vmx_ld(&a3); v18 = SPLAT(v17, 1); v19 = SPLAT(v17, 0); v17 = SPLAT(v17, 3);
                raw16 = raw_b3; raw18 = raw_b2;
                const __m128i row[4] = { v13, v9, v8, v0 };
                uint32_t last[4];
                _mm_storeu_si128((__m128i*)last, v0);
                if (out) out->push_back({ (uint32_t)r9, { v13, v9, v8, v0 } });
                else store((uint32_t)r9, row);
                r7 = (uint32_t)_mm_extract_epi32(v8, 3);
                r10 = last[3]; r11 = last[1]; r0 = last[0];
                r8 = vm_read32(r6 + 0x8);
                any = true;
            }
        }
        r4 += 1;
        r5 += 0x160;
        field(4, ((uint32_t)r8 < (uint32_t)r4 ? 8u : (uint32_t)r8 > (uint32_t)r4 ? 4u : 2u) | so);
        if (!((uint32_t)r8 > (uint32_t)r4)) break;
    }
    c->gpr[0] = r0; c->gpr[4] = r4; c->gpr[5] = r5; c->gpr[7] = r7; c->gpr[8] = r8;
    c->gpr[9] = r9; c->gpr[10] = r10; c->gpr[11] = r11;
    c->cr = cr;
    if (!any) return;
    vmx_st(&c->vr[0], v0); vmx_st(&c->vr[1], v1); vmx_st(&c->vr[2], v2); vmx_st(&c->vr[3], v3);
    vmx_st(&c->vr[4], v4); vmx_st(&c->vr[5], v5); vmx_st(&c->vr[6], v6); vmx_st(&c->vr[7], v7);
    vmx_st(&c->vr[8], v8); vmx_st(&c->vr[9], v9); vmx_st(&c->vr[10], v10); vmx_st(&c->vr[11], v11);
    vmx_st(&c->vr[12], v12); vmx_st(&c->vr[13], v13);
    std::memcpy(&c->vr[16], &raw16, 16);
    vmx_st(&c->vr[17], v17);
    std::memcpy(&c->vr[18], &raw18, 16);
    vmx_st(&c->vr[19], v19);
}

struct pending { bool on; ppu_context want; std::vector<entry> entries; };
thread_local pending t_check;

}  // namespace

extern "C" int port_palette_loop(struct ppu_context* ctx)
{
    switch (palette_mode()) {
    case 1: palette(ctx, nullptr); return 1;
    case 2:
        t_check.entries.clear();
        t_check.want = *ctx;
        palette(&t_check.want, &t_check.entries);
        t_check.on = true;
        return 0;
    default: return 0;
    }
}

extern "C" void port_palette_done(struct ppu_context* ctx)
{
    static unsigned long loops, bones, bad;
    if (palette_mode() != 2 || !t_check.on) return;
    t_check.on = false;
    const ppu_context& w = t_check.want;
    const char* what = nullptr;
    for (const entry& e : t_check.entries) {
        uint32_t got[4];
        for (int i = 0; i < 16 && !what; i++) {
            _mm_storeu_si128((__m128i*)got, e.row[i / 4]);
            if (vm_read32((uint64_t)(uint32_t)(e.ea + i * 4)) != got[i % 4]) what = "palette entry";
        }
    }
    if (!what && std::memcmp(ctx->gpr, w.gpr, sizeof w.gpr)) what = "registers";
    if (!what && std::memcmp(ctx->vr, w.vr, sizeof w.vr)) what = "vector registers";
    if (!what && ctx->cr != w.cr) what = "cr";
    if (what && bad++ < 16) {
        std::fprintf(stderr, "[ppu-native] MISMATCH palette: %s", what);
        for (int i = 0; i < 32; i++) {
            if (ctx->gpr[i] != w.gpr[i])
                std::fprintf(stderr, " r%d %llx/%llx", i, (unsigned long long)ctx->gpr[i], (unsigned long long)w.gpr[i]);
            if (std::memcmp(&ctx->vr[i], &w.vr[i], 16)) std::fprintf(stderr, " v%d", i);
        }
        std::fprintf(stderr, " cr %08x/%08x\n", ctx->cr, w.cr);
    }
    bones += t_check.entries.size();
    if (++loops % 20000ul == 0)
        std::fprintf(stderr, "[ppu-native] palette: %lu loops, %lu bones, %lu mismatches\n", loops, bones, bad);
}
#else
extern "C" int port_palette_loop(struct ppu_context*) { return 0; }
extern "C" void port_palette_done(struct ppu_context*) {}
#endif
