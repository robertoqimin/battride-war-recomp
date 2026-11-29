// The native bone-palette loop (port/core/palette_native.cpp) against the
// lifted loop of this machine's own generated sources (test_ppu_palette.sh
// cuts it out of src/recomp): random matrices with NaNs, infinities and
// denormals, skipped bones, both VSCR[NJ] modes, reserved lines.
#include "../port/core/palette_native.cpp"
#undef NDEBUG
#include <cassert>
#include <math.h>
#include <random>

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
static unsigned long slow;
static uint32_t rd(uint32_t a) { uint32_t v; std::memcpy(&v, &memory[a], 4); return __builtin_bswap32(v); }
static void wr(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(&memory[a], &v, 4); }
extern "C" uint32_t vm_read32(uint64_t a) { return (uint32_t)a + 4ull <= memory.size() ? rd((uint32_t)a) : 0; }
extern "C" void vm_write32(uint64_t a, uint32_t v) { slow++; if ((uint32_t)a + 4ull <= memory.size()) wr((uint32_t)a, v); }
#define vm_read32 vm_read32_inl
#define vm_write32 port_vm_write32
#define port_palette_loop(ctx) 0
#define port_palette_done(ctx) ((void)0)
#include "lifted_palette.inc"

int main()
{
    std::mt19937 rng(3);
    const uint32_t list = 0x20000, bones = 0x22000, nodes = 0x40000, pal = 0x60000, sp = 0x80000, zero = 0x90000;
    const auto f32 = [&rng]() -> uint32_t {
        const uint32_t k = rng() % 100;
        if (k < 2) return 0x7F800001u + rng() % 0x7FFFFF;                 // NaN
        if (k < 3) return 0xFF800000u | (rng() & 0x7FFFFF);               // NaN or -inf
        if (k < 4) return 0x7F800000u;
        if (k < 7) return (rng() & 0x807FFFFFu);                          // denormal
        if (k < 9) return (rng() & 0x80000000u);
        if (k < 12) return rng();
        const float f = ((int)(rng() % 20001) - 10000) / 997.0f;
        uint32_t v; std::memcpy(&v, &f, 4); return v;
    };
    unsigned long done = 0, skipped = 0;
    for (int n = 0; n < 20000; n++) {
        const uint32_t count = 1 + rng() % 24;
        const bool tame = rng() & 1u;
        wr(list, bones); wr(list + 8, count);
        for (uint32_t i = 0; i < 16; i += 4) wr(zero + i, rng() % 50 ? 0x80000000u * (rng() & 1u) : f32());
        for (uint32_t b = 0; b < count; b++) {
            const uint32_t bone = bones + b * 0x160, node = nodes + (rng() % 64) * 0x140;
            const bool null = rng() % 10 == 0;
            wr(bone + 0x10, null ? 0 : node);
            wr(node + 0x114, rng() % 10 ? rng() % 64 : 0x80000000u | rng());
            for (uint32_t i = 0; i < 64; i += 4) {
                wr(bone + 0x60 + i, tame ? 0x3F800000u + (rng() & 0xFFFFF) : f32());
                wr(node + 0xC0 + i, tame ? 0x3F800000u + (rng() & 0xFFFFF) : f32());
            }
        }
        armed = rng() % 4 == 0;
        for (uint32_t l = pal >> 7; l < (pal + 0x2000) >> 7; l++)
            bits[l >> 3] = (unsigned char)(rng() & rng());
        ppu_context want{};
        for (auto& r : want.gpr) r = (uint64_t)rng() << 32 | rng();
        for (auto& v : want.vr) for (int i = 0; i < 4; i++) { const uint32_t w = rng(); std::memcpy((char*)&v + i * 4, &w, 4); }
        want.cr = rng(); want.xer = rng() & 0x80000000u; want.vscr = (rng() & 1u) << 16;
        want.gpr[1] = sp; want.gpr[2] = 0; want.gpr[6] = list; want.gpr[17] = zero;
        want.gpr[29] = pal + (rng() % 8 ? 0 : 4 * (rng() % 16));       // sometimes unaligned entries
        want.gpr[4] = want.gpr[5] = 0; want.gpr[8] = count; want.ctr = 0xA0;
        const uint64_t off[][2] = { {23,0xB0},{22,0xC0},{21,0xD0},{20,0xE0},{27,0x10},{26,0x20},{3,0x30},{19,0x170},
                                    {25,0x180},{12,0x190},{24,0x1A0},{16,0x70},{15,0x80},{14,0x90} };
        for (const auto& o : off) want.gpr[o[0]] = o[1];
        ppu_context got = want;
        const std::vector<uint8_t> start(memory);
        lifted_palette(&want);
        std::vector<uint8_t> after(memory);
        memory = start; vm_base = memory.data();
        palette(&got, nullptr);
        std::memcpy(&memory[sp], &after[sp], 0x240);                   // the dead scratch
        if (std::memcmp(&want, &got, sizeof want) || memory != after) {
            for (int i = 0; i < 32; i++) {
                if (want.gpr[i] != got.gpr[i]) std::printf("r%d %llx/%llx ", i, (unsigned long long)want.gpr[i], (unsigned long long)got.gpr[i]);
                if (std::memcmp(&want.vr[i], &got.vr[i], 16)) std::printf("v%d ", i);
            }
            std::printf("n %d count %u cr %08x/%08x memory %s\n", n, count, want.cr, got.cr, memory == after ? "same" : "differs");
            return 1;
        }
        for (uint32_t b = 0; b < count; b++) {
            const uint32_t node = rd(bones + b * 0x160 + 0x10);
            if (node && (int32_t)rd(node + 0x114) >= 0) done++; else skipped++;
        }
    }
    std::printf("palette: %lu bones, %lu skipped, %lu stores by the full accessor; all as lifted\n", done, skipped, slow / 2);
    assert(done > 100000 && skipped > 10000 && slow > 1000);
    return 0;
}
