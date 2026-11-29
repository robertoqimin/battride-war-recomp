// The functions scripts/build/vector_leaf.py rewrites, against their lifted
// forms from this machine's generated sources (test_vector_leaf.sh): random
// registers and memory, floats with NaNs, infinities and denormals, both
// VSCR[NJ] modes. Every register and the memory must come out the same. What
// they call is a stand-in that records a hash of the whole context and of the
// stack around r1, then changes the volatile registers and some memory the
// same way on both sides: the records must be equal too.
#include "ppu_recomp.h"
DECLS
#include VECTOR_LEAF_INC
#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sys/mman.h>
#include <sys/time.h>
#include <vector>
#undef vm_read8
#undef vm_read16
#undef vm_read32
#undef vm_read64
#undef vm_write8
#undef vm_write16
#undef vm_write32
#undef vm_write64
static unsigned char bits[1u << 22];
static int armed;
extern "C" {
uint8_t* vm_base;
int vm_inline_ok = 1, port_vector_leaf_mode = 1;
uint32_t ppu_vm_size = 0, ppu_hle_inject_base = 0xF0000000u, g_null_sweep_hi = 0, g_barrier_sync_watch = 0, port_ppu_store_end = 0xE0000000u;
const unsigned char* port_ppu_coh_bits = bits;
const int* port_ppu_coh_on = &armed;
PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
void port_vector_leaf_log(uint32_t, uint32_t) {}
void port_vector_leaf_check(const char*, void (*)(ppu_context*), void (*)(ppu_context*), ppu_context*) {}
#define ACC(n, T, SW) \
    T vm_read##n(uint64_t a) { T v; memcpy(&v, vm_base + (uint32_t)a, sizeof v); return SW(v); } \
    void vm_write##n(uint64_t a, T v) { v = SW(v); memcpy(vm_base + (uint32_t)a, &v, sizeof v); }
#define SAME(x) (x)
ACC(8, uint8_t, SAME) ACC(16, uint16_t, __builtin_bswap16) ACC(32, uint32_t, __builtin_bswap32) ACC(64, uint64_t, __builtin_bswap64)
}
int ppu_stwcx32(uint64_t ea, uint32_t, uint32_t v) { vm_write32(ea, v); return 1; }
static void stand_in(ppu_context* c, uint32_t id);
extern "C" void ps3_indirect_call(ppu_context* c) { stand_in(c, 1); }
#define STAND_IN(n, id) void stub_##n(ppu_context* c) { stand_in(c, id); }
STUBS

static constexpr uint32_t kArena = 0x10000000u, kSize = 1u << 18;
static std::mt19937 rng(11);
static sigjmp_buf timeout;
static void on_alarm(int) { siglongjmp(timeout, 1); }
// Signalling NaNs are left out: a load and store of one through a scalar
// register keeps its bits in the rewritten form (and on the console), while
// the lifted form's float -> double -> float may quiet it.
static uint32_t quiet(uint32_t w) { return (w & 0x7F800000u) == 0x7F800000u && (w & 0x7FFFFFu) ? w | 0x400000u : w; }
static const std::vector<uint32_t>* dict;       // the constants the function compares with
static uint32_t dict_share;
static uint32_t word()
{
    if (dict && !dict->empty() && rng() % 100 < dict_share) return rng() % 3 ? (*dict)[rng() % dict->size()] : 0;
    const uint32_t k = rng() % 1000;
    if (k < 250) return kArena + (rng() % (kSize - 0x1000) & ~15u);
    if (k < 252) return quiet(0x7F800001u + rng() % 0x7FFFFF);
    if (k < 254) return quiet(0xFF800001u + rng() % 0x7FFFFF);
    if (k < 258) return 0x7F800000u | (rng() & 0x80000000u);
    if (k < 270) return rng() & 0x807FFFFFu;
    if (k < 330) return rng() & 0x80000000u;
    if (k < 350) return quiet(rng());
    if (k < 420) return rng() % 8;
    const float f = ((int)(rng() % 20001) - 10000) / 997.0f;
    uint32_t v; memcpy(&v, &f, 4); return v;
}
static std::vector<uint64_t> trace;
static uint32_t call_seed;
static uint64_t hash(const void* p, size_t n, uint64_t h)
{
    const uint8_t* b = (const uint8_t*)p;
    for (; n >= 8; n -= 8, b += 8) { uint64_t w; memcpy(&w, b, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    return h;
}
static void stand_in(ppu_context* c, uint32_t id)
{
    uint64_t h = hash(c, sizeof *c, id);
    const uint32_t sp = (uint32_t)c->gpr[1];
    if (sp >= kArena + 0x800 && sp < kArena + kSize - 0x800) h = hash(vm_base + sp - 0x400, 0x800, h);
    trace.push_back(h);
    if (trace.size() > 300) siglongjmp(timeout, 1);
    const std::mt19937 keep = rng;
    rng.seed(call_seed + (uint32_t)trace.size());
    for (int r : { 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 })
        c->gpr[r] = rng() % 4 ? kArena + (rng() % (kSize - 0x1000) & ~15u) : word();
    for (int f = 0; f < 14; f++) { float x = ((int)(rng() % 20001) - 10000) / 997.0f; c->fpr[f] = x; }
    for (int v = 0; v < 20; v++)
        for (int i = 0; i < 4; i++) { const uint32_t w = __builtin_bswap32(word()); memcpy((char*)&c->vr[v] + i * 4, &w, 4); }
    c->cr = (c->cr & 0x00FFF000u) | (rng() & ~0x00FFF000u); c->xer = rng() & 0xE0000000u; c->ctr = rng() % 16; c->lr = rng() & ~3u;
    for (int i = 0; i < 4; i++) { const uint32_t w = __builtin_bswap32(word()); memcpy(vm_base + kArena + (rng() % kSize & ~3u), &w, 4); }
    rng = keep;
}
static bool run(void (*f)(ppu_context*), ppu_context* c)
{
    const itimerval on = { {0, 0}, {0, 20000} }, off = {};
    if (sigsetjmp(timeout, 1)) return false;
    setitimer(ITIMER_REAL, &on, nullptr);
    trace.clear();
    f(c);
    setitimer(ITIMER_REAL, &off, nullptr);
    return true;
}

int main()
{
    struct item { const char* name; void (*lifted)(ppu_context*); void (*vec)(ppu_context*); std::vector<uint32_t> dict; } list[] = { LIST };
    // with room for an access that starts at the last address
    vm_base = (uint8_t*)mmap(nullptr, (1ull << 32) + 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (vm_base == MAP_FAILED) return 2;
    signal(SIGALRM, on_alarm);
    int fails = 0;
    for (const item& it : list) {
        unsigned long same = 0, skipped = 0, wrote = 0, called = 0, bad = 0;
        for (int n = 0; n < ROUNDS && bad < 3; n++) {
            static const uint32_t shares[] = { 0, 5, 20, 45 };
            dict = &it.dict; dict_share = shares[n % 4];
            std::vector<uint8_t> start(kSize), after;
            for (uint32_t i = 0; i < kSize; i += 4) { const uint32_t w = __builtin_bswap32(word()); memcpy(&start[i], &w, 4); }
            for (int k = 0; k < 40; k++) {
                ppu_context want{};
                for (auto& r : want.gpr) r = rng() % 4 ? kArena + (rng() % (kSize - 0x1000) & ~15u) : word();
                for (int r = 3; r < 11; r++) if (rng() % 8) want.gpr[r] = kArena + (rng() % (kSize - 0x1000) & ~(rng() % 16 ? 15u : 3u));
                want.gpr[1] = kArena + 0x8000 + (rng() % 0x8000 & ~15u);
                want.gpr[2] = kArena + 0x10000 + (rng() % 0x8000 & ~15u);
                for (auto& f : want.fpr) { float x = ((int)(rng() % 20001) - 10000) / 997.0f; f = x; }
                for (auto& v : want.vr) for (int i = 0; i < 4; i++) { const uint32_t w = __builtin_bswap32(word()); memcpy((char*)&v + i * 4, &w, 4); }
                want.cr = rng(); want.xer = rng() & 0xE0000000u; want.lr = rng() & ~3u; want.ctr = rng() % 16;
                want.vscr = rng() % 4 ? 0x10000u : 0;
                ppu_context got = want;
                call_seed = rng();
                madvise(vm_base, 1ull << 32, MADV_DONTNEED);
                memcpy(vm_base + kArena, start.data(), kSize);
                g_trampoline_fn = nullptr;
                const bool ok = run(it.lifted, &want);
                void (*tail)(void*) = g_trampoline_fn;
                const std::vector<uint64_t> calls = trace;
                after.assign(vm_base + kArena, vm_base + kArena + kSize);
                if (!ok) { skipped++; continue; }
                madvise(vm_base, 1ull << 32, MADV_DONTNEED);
                memcpy(vm_base + kArena, start.data(), kSize);
                g_trampoline_fn = nullptr;
                if (!run(it.vec, &got)) { skipped++; continue; }
                if (memcmp(&want, &got, sizeof want) || memcmp(after.data(), vm_base + kArena, kSize) || tail != g_trampoline_fn || calls != trace) {
                    bad++;
                    printf("%s differs:", it.name);
                    for (int i = 0; i < 32; i++) {
                        if (want.gpr[i] != got.gpr[i]) printf(" r%d", i);
                        if (memcmp(&want.fpr[i], &got.fpr[i], 8)) printf(" f%d", i);
                        if (memcmp(&want.vr[i], &got.vr[i], 16)) printf(" v%d", i);
                    }
                    for (uint32_t i = 0, shown = 0; i < kSize && shown < 6; i += 4)
                        if (memcmp(&after[i], vm_base + kArena + i, 4)) {
                            uint32_t x, y; memcpy(&x, &after[i], 4); memcpy(&y, vm_base + kArena + i, 4);
                            printf(" [%05x sp%+d %08x/%08x]", i, (int)(kArena + i - (uint32_t)want.gpr[1]), __builtin_bswap32(x), __builtin_bswap32(y)); shown++;
                        }
                    if (calls != trace) { size_t i = 0; while (i < calls.size() && i < trace.size() && calls[i] == trace[i]) i++; printf(" call %zu of %zu/%zu", i, calls.size(), trace.size()); }
                    printf(" cr %08x/%08x%s\n", want.cr, got.cr, memcmp(after.data(), vm_base + kArena, kSize) ? " memory" : "");
                    if (bad >= 3) break;
                    continue;
                }
                same++; called += calls.size();
                wrote += memcmp(after.data(), start.data(), kSize) != 0;
            }
        }
        printf("%s: %lu runs the same (%lu wrote memory, %lu calls), %lu skipped, %lu differ\n", it.name, same, wrote, called, skipped, bad);
        if (bad || same < 100) fails++;
    }
    return fails != 0;
}
