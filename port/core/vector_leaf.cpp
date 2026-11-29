/* Run-time side of the functions scripts/build/vector_leaf.py rewrites.
 *
 * PORT_PPU_VECTOR=0 (or PORT_PPU_NATIVE=0) runs the lifted functions;
 * PORT_PPU_NATIVE=check runs the rewritten form with its stores logged, undoes
 * them, runs the lifted form, whose result stays, and compares the registers
 * and every byte the rewritten form wrote. The functions call nothing, so the
 * log is all they do to memory. */
#include "ppu_recomp.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" int port_vector_leaf_mode;
int port_vector_leaf_mode = [] {
    const char* p = std::getenv("PORT_PPU_VECTOR");
    const char* v = std::getenv("PORT_PPU_NATIVE");
    const int native = !v ? 1 : !std::strcmp(v, "check") ? 2 : std::atoi(v) ? 1 : 0;
    return p && !std::atoi(p) ? 0 : native;
}();

namespace {
struct entry { uint32_t ea, n; uint8_t old[16], now[16]; };
thread_local std::vector<entry> t_log;
}  // namespace

extern "C" void port_vector_leaf_log(uint32_t ea, uint32_t n)
{
    entry e = { ea, n, {}, {} };
    std::memcpy(e.old, vm_base + ea, n);
    t_log.push_back(e);
}

extern "C" void port_vector_leaf_check(const char* name, void (*lifted)(ppu_context*), void (*vec_logged)(ppu_context*),
                                       ppu_context* ctx)
{
    static thread_local unsigned long calls, bad, stores;
    ppu_context got = *ctx;
    t_log.clear();
    vec_logged(&got);
    for (entry& e : t_log) std::memcpy(e.now, vm_base + e.ea, e.n);        /* the final bytes */
    for (size_t i = t_log.size(); i-- > 0;) std::memcpy(vm_base + t_log[i].ea, t_log[i].old, t_log[i].n);
    lifted(ctx);
    const char* what = nullptr;
    uint32_t at = 0;
    for (const entry& e : t_log)
        if (std::memcmp(vm_base + e.ea, e.now, e.n)) { what = "memory"; at = e.ea; break; }
    if (std::memcmp(ctx, &got, sizeof got)) what = "registers";
    if (what && bad++ < 8) {
        std::fprintf(stderr, "[ppu-native] MISMATCH %s: %s %08x", name, what, at);
        for (int i = 0; i < 32; i++) {
            if (ctx->gpr[i] != got.gpr[i]) std::fprintf(stderr, " r%d", i);
            if (std::memcmp(&ctx->fpr[i], &got.fpr[i], 8)) std::fprintf(stderr, " f%d", i);
            if (std::memcmp(&ctx->vr[i], &got.vr[i], 16)) std::fprintf(stderr, " v%d", i);
        }
        std::fprintf(stderr, " cr %08x/%08x\n", ctx->cr, got.cr);
    }
    stores += t_log.size();
    if (++calls % 500000ul == 0)
        std::fprintf(stderr, "[ppu-native] vector leaf: %lu calls, %lu stores, %lu mismatches\n", calls, stores, bad);
}
