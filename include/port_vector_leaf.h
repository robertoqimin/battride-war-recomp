#pragma once
/* Host-order vector operations for the functions scripts/build/vector_leaf.py
 * rewrites: a guest vector register is an __m128i whose 32-bit lanes are the
 * register's words as host integers (vmx_ld's form), so a run of operations
 * has no byte swaps between them. Results are those of include/ppu_vmx.h bit
 * for bit: the same flush (nj = VSCR[NJ]), NaN and compare rules. */
#include "ppu_vmx.h"

struct ppu_context;
extern "C" int port_vector_leaf_mode;   /* 0 lifted, 1 rewritten, 2 check */
extern "C" void port_vector_leaf_check(const char* name, void (*lifted)(struct ppu_context*),
                                       void (*vec_logged)(struct ppu_context*), struct ppu_context* ctx);
/* Check mode: the n bytes at ea are about to be written. */
extern "C" void port_vector_leaf_log(uint32_t ea, uint32_t n);

#if defined(__GNUC__) && defined(__SSE4_1__) && defined(__FMA__) && (!defined(_WIN32) || defined(__MINGW32__))
#define PORT_VECTOR_LEAF 1
#define PV_INL static inline __attribute__((always_inline))
#define PV_SWAP _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12)

PV_INL __m128i pv_flush(__m128i v, bool nj)
{
    if (!nj) return v;
    const __m128i den = _mm_cmpeq_epi32(_mm_and_si128(v, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128());
    return _mm_blendv_epi8(v, _mm_and_si128(v, _mm_set1_epi32((int)0x80000000u)), den);
}
PV_INL __m128i pv_fix(__m128i r, bool nj) { return pv_flush(vmx_vfix(r), nj); }
/* Inputs already flushed (the tool flushes those it cannot show to be). */
PV_INL __m128i pv_madd(__m128i a, __m128i b, __m128i c, bool nj)
{
    return pv_fix(_mm_castps_si128(_mm_fmadd_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(c), _mm_castsi128_ps(b))), nj);
}
PV_INL __m128i pv_nmsub(__m128i a, __m128i b, __m128i c, bool nj)
{
    const __m128i r = _mm_castps_si128(_mm_fmsub_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(c), _mm_castsi128_ps(b)));
    return pv_fix(_mm_xor_si128(r, _mm_set1_epi32((int)0x80000000u)), nj);
}
PV_INL __m128i pv_add(__m128i a, __m128i b, bool nj)
{
    return pv_flush(vmx_vvnan2(_mm_castps_si128(_mm_add_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b))), a, b), nj);
}
PV_INL __m128i pv_sub(__m128i a, __m128i b, bool nj)
{
    return pv_flush(vmx_vvnan2(_mm_castps_si128(_mm_sub_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b))), a, b), nj);
}
PV_INL __m128i pv_est(__m128i y, __m128 d, bool nj)
{
    __m128i r = vmx_vfix(_mm_castps_si128(_mm_div_ps(_mm_set1_ps(1.0f), d)));
    r = _mm_blendv_epi8(r, _mm_or_si128(y, _mm_set1_epi32(0x7FC00000)), vmx_visnan(y));
    return pv_flush(r, nj);
}
PV_INL __m128i pv_re(__m128i y, bool nj) { return pv_est(y, _mm_castsi128_ps(y), nj); }
PV_INL __m128i pv_rsqrte(__m128i y, bool nj) { return pv_est(y, _mm_sqrt_ps(_mm_castsi128_ps(y)), nj); }
PV_INL uint32_t pv_cr6(__m128i m)
{
    const int bits = _mm_movemask_ps(_mm_castsi128_ps(m));
    return (uint32_t)((bits == 0xF) << 3 | (bits == 0) << 1);
}
#define PV_CMP(op, a, b) _mm_castps_si128(op(_mm_castsi128_ps(a), _mm_castsi128_ps(b)))
PV_INL __m128i pv_sel(__m128i a, __m128i b, __m128i c) { return _mm_or_si128(_mm_andnot_si128(c, a), _mm_and_si128(b, c)); }

/* vperm: byte s of a, b in guest order is byte s^3 of their host words. */
PV_INL __m128i pv_perm(__m128i a, __m128i b, __m128i c)
{
    const __m128i at = _mm_xor_si128(_mm_and_si128(c, _mm_set1_epi8(0x1F)), _mm_set1_epi8(3));
    return _mm_blendv_epi8(_mm_shuffle_epi8(a, _mm_and_si128(at, _mm_set1_epi8(15))),
                           _mm_shuffle_epi8(b, _mm_and_si128(at, _mm_set1_epi8(15))), _mm_slli_epi16(at, 3));
}

/* lvx, stvx: sixteen bytes at a quadword address. */
PV_INL __m128i pv_lvx(const uint8_t* base, uint64_t ea)
{
    return _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(base + (uint32_t)(ea & ~0xFULL))), PV_SWAP);
}
PV_INL void pv_stvx(bool log, uint8_t* base, uint64_t ea, __m128i v)
{
    if (log) port_vector_leaf_log((uint32_t)(ea & ~0xFULL), 16);
    _mm_storeu_si128((__m128i*)(base + (uint32_t)(ea & ~0xFULL)), _mm_shuffle_epi8(v, PV_SWAP));
}
alignas(16) static const uint8_t pv_lane_in[4][16] = {
    { 0,1,2,3, 128,128,128,128, 128,128,128,128, 128,128,128,128 }, { 128,128,128,128, 0,1,2,3, 128,128,128,128, 128,128,128,128 },
    { 128,128,128,128, 128,128,128,128, 0,1,2,3, 128,128,128,128 }, { 128,128,128,128, 128,128,128,128, 128,128,128,128, 0,1,2,3 } };
alignas(16) static const uint8_t pv_lane_out[4][16] = {
    { 0,1,2,3, 128,128,128,128, 128,128,128,128, 128,128,128,128 }, { 4,5,6,7, 128,128,128,128, 128,128,128,128, 128,128,128,128 },
    { 8,9,10,11, 128,128,128,128, 128,128,128,128, 128,128,128,128 }, { 12,13,14,15, 128,128,128,128, 128,128,128,128, 128,128,128,128 } };
/* lvewx as lifted: the word in its lane, the other lanes zero. */
PV_INL __m128i pv_lvewx(const uint8_t* base, uint64_t ea)
{
    const uint32_t a = (uint32_t)(ea & ~3ULL);
    const uint32_t w = __builtin_bswap32(__atomic_load_n((const uint32_t*)(base + a), __ATOMIC_RELAXED));
    return _mm_shuffle_epi8(_mm_cvtsi32_si128((int)w), *(const __m128i*)pv_lane_in[(a >> 2) & 3u]);
}
PV_INL void pv_stvewx(bool log, uint8_t* base, uint64_t ea, __m128i v)
{
    const uint32_t a = (uint32_t)(ea & ~3ULL);
    if (log) port_vector_leaf_log(a, 4);
    const uint32_t w = (uint32_t)_mm_cvtsi128_si32(_mm_shuffle_epi8(v, *(const __m128i*)pv_lane_out[(a >> 2) & 3u]));
    __atomic_store_n((uint32_t*)(base + a), __builtin_bswap32(w), __ATOMIC_RELAXED);
}
/* lvlx: the bytes from ea to the end of its quadword, then zeros. */
PV_INL __m128i pv_lvlx(const uint8_t* base, uint64_t ea)
{
    const __m128i raw = _mm_loadu_si128((const __m128i*)(base + (uint32_t)(ea & ~0xFULL)));
    const __m128i at = _mm_add_epi8(_mm_set1_epi8((char)(ea & 0xF)), PV_SWAP);       /* byte sh + i */
    const __m128i past = _mm_cmpgt_epi8(at, _mm_set1_epi8(15));
    return _mm_shuffle_epi8(raw, _mm_or_si128(at, past));
}
/* vm_write*, logged: macros, as the chunk may redefine the accessors. */
#define pv_write(log, bits, ea, v) do { const uint64_t _pv_ea = (ea); \
    if (log) port_vector_leaf_log((uint32_t)_pv_ea, (bits) / 8); vm_write##bits(_pv_ea, (v)); } while (0)
#endif
