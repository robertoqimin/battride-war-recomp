// The list lookup's cache (port/core/ppu_native.cpp) against the plain walk,
// on a synthetic list: tail inserts with keys from a counter, removals that
// clear the links (head, middle, tail), removed entries and nodes reused,
// slot collisions, two managers, a cleared list, keys never in the list.
#define PORT_FN_NATIVE_LOOKUP func_test_lookup
#include "../port/core/ppu_native.cpp"
#undef NDEBUG
#include <cassert>
#include <random>
#include <vector>

static std::vector<uint8_t> memory(1u << 22);
static unsigned char bits[(1u << 22) / 128 / 8];
static int armed;
extern "C" {
uint8_t* vm_base = memory.data();
uint32_t ppu_vm_size = (uint32_t)memory.size(), ppu_hle_inject_base = 0x30000;
int vm_inline_ok = 1, port_ppu_store_inline_ok = 1;
uint32_t g_null_sweep_hi = 0, g_barrier_sync_watch = 0, port_ppu_store_end = 1u << 22;
const unsigned char* port_ppu_coh_bits = bits;
const int* port_ppu_coh_on = &armed;
}
#undef vm_read32
#undef vm_write32
static uint32_t rd(uint32_t a) { uint32_t v; std::memcpy(&v, &memory[a], 4); return __builtin_bswap32(v); }
static void wr(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(&memory[a], &v, 4); }
extern "C" uint32_t vm_read32(uint64_t a) { return (uint32_t)a + 4ull <= memory.size() ? rd((uint32_t)a) : 0; }
extern "C" void vm_write32(uint64_t a, uint32_t v) { if ((uint32_t)a + 4ull <= memory.size()) wr((uint32_t)a, v); }
void port_lifted_native_lookup(ppu_context*) { std::abort(); }

static const uint32_t kSp = 0x20000, kMgr[2] = { 0x21000, 0x22000 };
static uint32_t counter[2] = { 1, 1 };
static std::vector<uint32_t> list[2], free_entries, free_nodes;

static void insert(int m)
{
    if (free_entries.empty()) return;
    const uint32_t e = free_entries.back(), n = free_nodes.back(), head = kMgr[m] + 0x104;
    free_entries.pop_back(); free_nodes.pop_back();
    wr(n + 0xC, counter[m]++);
    wr(e, n); wr(e + 8, 0);
    if (!rd(head)) { wr(head, e); wr(head + 4, e); wr(e + 4, 0); }
    else { const uint32_t t = rd(head + 4); wr(t + 8, e); wr(e + 4, t); wr(head + 4, e); }
    list[m].push_back(e);
}

static void remove(int m, size_t i)
{
    const uint32_t e = list[m][i], p = rd(e + 4), n = rd(e + 8), head = kMgr[m] + 0x104;
    wr(e + 4, 0); wr(e + 8, 0);
    if (p) wr(p + 8, n);
    if (n) wr(n + 4, p);
    if (rd(head) == e) wr(head, n);
    if (rd(head + 4) == e) wr(head + 4, p);
    free_nodes.push_back(rd(e)); free_entries.push_back(e);
    list[m].erase(list[m].begin() + (long)i);
}

static void compare(int m, uint32_t key, std::mt19937& rng)
{
    ppu_context got{};
    for (auto& r : got.gpr) r = rng();
    got.cr = rng(); got.xer = (uint64_t)(rng() & 1u) << 31;
    got.gpr[1] = kSp; got.gpr[3] = kMgr[m]; got.gpr[4] = (uint64_t)(int64_t)(int32_t)key;
    ppu_context want = got;
    static lookup_slot saved[kLookupSlots];
    std::memcpy(saved, t_lookup, sizeof saved);
    std::memset(t_lookup, 0, sizeof t_lookup);          // nothing cached: walks
    g_lookup_count = false;
    native_lookup(&want);
    const uint32_t a = rd(kSp - 4), b = rd(kSp - 0xC);
    std::memcpy(t_lookup, saved, sizeof saved);
    g_lookup_count = true;
    native_lookup(&got);
    assert(!std::memcmp(&want, &got, sizeof want) && a == rd(kSp - 4) && b == rd(kSp - 0xC));
}

int main()
{
    std::mt19937 rng(1);
    for (uint32_t i = 0; i < 600; i++) {
        free_entries.push_back(0x100000 + i * 0x10);
        free_nodes.push_back(0x200000 + i * 0x40);
    }
    for (int step = 0; step < 300000; step++) {
        const int m = (int)(rng() & 1u);
        const uint32_t op = rng() % 100;
        if (op < 12) insert(m);
        else if (op < 20 && !list[m].empty()) {
            const size_t n = list[m].size(), at = rng() % 4;
            const size_t i = at == 0 ? 0 : at == 1 ? n - 1 : rng() % n;
            const uint32_t key = rd(rd(list[m][i]) + 0xC);
            compare(m, key, rng);           // cached, then removed: must not answer
            remove(m, i);
            compare(m, key, rng);
            if (rng() & 1u) { insert(m); compare(m, key, rng); }   // the memory reused
        } else if (step % 20011 == 0) {
            while (!list[m].empty()) remove(m, 0);
        } else if (op < 25) compare(m, rng() % 4 ? counter[m] - rng() % 5000u : 0xFFFFFFFFu, rng);
        else if (!list[m].empty()) compare(m, rd(rd(list[m][rng() % list[m].size()]) + 0xC), rng);
    }
    const lookup_stats& g = g_lookup;
    std::printf("lookup cache: %lu lookups, %lu hits, %lu refused, %lu walked, %lu not found, all equal to the walk\n",
                g.calls, g.hits, g.stale, g.walks, g.missed);
    assert(g.hits > 10000 && g.stale > 1000 && g.walks > 1000 && g.missed > 1000);
    return 0;
}
