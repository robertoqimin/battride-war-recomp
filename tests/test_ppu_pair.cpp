// The collision pair test's early reject (port/core/ppu_native.cpp) against
// the lifted function of this machine's own generated sources (test_ppu_pair.sh
// cuts it out of src/recomp): random colliders, every reject and the pass.
#define PORT_FN_NATIVE_LOOKUP func_test_lookup
#define PORT_FN_PAIR_TEST func_test_pair
#include "../port/core/ppu_native.cpp"
#undef NDEBUG
#include <cassert>
#include <random>
#include <vector>

static std::vector<uint8_t> memory(1u << 20);
static unsigned char bits[(1u << 20) / 128 / 8];
static int armed;
extern "C" {
uint8_t* vm_base = memory.data();
uint32_t ppu_vm_size = (uint32_t)memory.size(), ppu_hle_inject_base = 0x30000;
int vm_inline_ok = 1, port_ppu_store_inline_ok = 1;
uint32_t g_null_sweep_hi = 0, g_barrier_sync_watch = 0, port_ppu_store_end = 1u << 20;
const unsigned char* port_ppu_coh_bits = bits;
const int* port_ppu_coh_on = &armed;
}
#undef vm_read32
#undef vm_write32
#undef vm_write64
#undef vm_read64
#undef vm_raw_ld16
#undef vm_raw_st16
static uint32_t rd(uint32_t a) { uint32_t v; std::memcpy(&v, &memory[a], 4); return __builtin_bswap32(v); }
static void wr(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(&memory[a], &v, 4); }
extern "C" uint32_t vm_read32(uint64_t a) { return (uint32_t)a + 4ull <= memory.size() ? rd((uint32_t)a) : 0; }
extern "C" void vm_write32(uint64_t a, uint32_t v) { if ((uint32_t)a + 4ull <= memory.size()) wr((uint32_t)a, v); }
extern "C" void vm_write64(uint64_t a, uint64_t v) { vm_write32(a, (uint32_t)(v >> 32)); vm_write32(a + 4, (uint32_t)v); }
extern "C" uint64_t vm_read64(uint64_t a) { return (uint64_t)vm_read32(a) << 32 | vm_read32(a + 4); }
void port_lifted_native_lookup(ppu_context*) { std::abort(); }

#define vm_read32 vm_read32_inl
#define vm_write32 port_vm_write32
#define vm_write64 port_vm_write64
static bool reached;                    // the lifted function got to the shapes
[[maybe_unused]] static void pair_stub(ppu_context* c) { reached = true; c->gpr[3] = 0; }
#define DRAIN_TRAMPOLINE(ctx) ((void)0)
#include "lifted_pair.inc"
void port_lifted_pair_test(ppu_context* c) { PAIR_LIFTED(c); }

int main()
{
    std::mt19937 rng(7);
    const uint32_t A = 0x20000, B = 0x21000, shape_a = 0x22000, shape_b = 0x22100, sp = 0x40000;
    unsigned long at[6] = {}, passed = 0;
    for (int n = 0; n < 400000; n++) {
        for (uint32_t o : { 0x70u, 0x78u, 0x7Cu, 0x98u, 0x68u }) { wr(A + o, rng()); wr(B + o, rng()); }
        if (rng() % 4) wr(A + 0x70, rd(A + 0x70) | 0x60000);        // bits 13, 14
        if (rng() % 4) wr(B + 0x70, rd(B + 0x70) | 0x40000);
        for (uint32_t o : { 0x11Cu, 0x12Cu })
            for (uint32_t i = 0; i < 16; i += 4) {
                wr(A + o + i, rng() % 6 ? 0 : (rng() % 8 ? 1u << (rng() % 32) : 0xFFFFFFFFu));
                wr(B + o + i, rng() % 6 ? 0 : (rng() % 8 ? 1u << (rng() % 32) : 0xFFFFFFFFu));
            }
        if (rng() & 1u) { wr(A + 0x11C, 0xFFFFFFFF); wr(B + 0x11C, 0xFFFFFFFF); }
        if (rng() % 8) { const uint32_t i = rng() % 4 * 4, v = 1u << (rng() % 32); wr(A + 0x12C + i, v); wr(B + 0x12C + i, v); }
        if (rng() & 1u) wr(B + 0x98, rd(A + 0x98));
        wr(B + 0x68, rng() % 8 ? rng() % 128 : 0u - rng() % 128);
        for (uint32_t i = 0; i < 16; i += 4) wr(A + 0x9C + i, rng() & rng() & rng());
        wr(A + 0x64, rng() % 8 ? shape_a : 0); wr(B + 0x64, shape_b);
        for (uint32_t s : { shape_a, shape_b }) { wr(s + 4, 0); wr(s + 8, 2); }
        ppu_context want{};
        for (auto& r : want.gpr) r = (uint64_t)rng() << 32 | rng();
        want.cr = rng(); want.xer = rng() & 0xE0000000u; want.lr = rng(); want.ctr = rng();
        want.gpr[1] = sp; want.gpr[3] = A; want.gpr[4] = rng() % 16 ? B : 0;
        ppu_context got = want;
        const ppu_context entry = want;
        int where = -1;
        const std::vector<uint8_t> before(memory.begin() + A, memory.begin() + A + 0x3000);
        const bool rejected = pair_rejected(&got, &where);
        assert(std::equal(before.begin(), before.end(), memory.begin() + A));   // only reads
        reached = false;
        PAIR_LIFTED(&want);
        assert(rejected == !reached);
        if (!rejected) { passed++; assert(!std::memcmp(&got, &entry, sizeof got)); continue; }
        at[where]++;
        if (std::memcmp(&want, &got, sizeof want)) {
            for (int i = 0; i < 32; i++)
                if (want.gpr[i] != got.gpr[i]) std::printf("r%d %llx/%llx\n", i, (unsigned long long)want.gpr[i], (unsigned long long)got.gpr[i]);
            std::printf("at %d cr %08x/%08x xer %x/%x\n", where, want.cr, got.cr, (unsigned)want.xer, (unsigned)got.xer);
            return 1;
        }
    }
    std::printf("pair test: passed %lu, rejected: null %lu, flags %lu, masks %lu, owner %lu, ignore bit %lu, no shapes %lu; all as lifted\n",
                passed, at[0], at[1], at[2], at[3], at[4], at[5]);
    std::fflush(stdout);
    assert(passed > 1000);
    for (unsigned long x : at) assert(x > 1000);
    return 0;
}
