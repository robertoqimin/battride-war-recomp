// The indirect-call cache (include/port_icall_cache.h) against a plain map:
// random lookups, functions registered and registered over, colliding slots,
// and several threads each with its own cache.
#include "port_icall_cache.h"
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

typedef void (*fn)(void*);
static thread_local port_icall_cache<fn> t_cache;
static std::unordered_map<uint32_t, fn> registry;
static std::shared_mutex lock;
static uint32_t generation = 1;

static void set(uint32_t addr, fn f)
{
    std::unique_lock g(lock);
    registry[addr] = f;
    __atomic_fetch_add(&generation, 1, __ATOMIC_RELEASE);
}

static void worker(unsigned seed, unsigned long* hits)
{
    std::mt19937 rng(seed);
    for (int n = 0; n < 2000000; n++) {
        // a few hot addresses, some that share a slot, some never registered
        const uint32_t r = rng() % 100;
        const uint32_t addr = r < 70 ? 0x10000 + (rng() % 64) * 4 : r < 90 ? 0x10000 + (rng() % 64) * 0x401000 / 256 * 4 : rng() % 8 ? rng() & 0x7FFFFC : 0;
        std::shared_lock g(lock);               // as a call: the registry does not change under one lookup
        const uint32_t now = __atomic_load_n(&generation, __ATOMIC_ACQUIRE);
        const auto it = registry.find(addr);
        const fn want = it == registry.end() ? nullptr : it->second;
        const fn got = t_cache.find(addr, now);
        if (got) { assert(got == want); ++*hits; }
        else if (want && addr) t_cache.put(addr, want, now);
        if (seed == 1 && rng() % 5000 == 0) { g.unlock(); set(0x10000 + (rng() % 64) * 4, (fn)(uintptr_t)(0x1000 + rng() % 1000000)); }
    }
}

int main()
{
    for (uint32_t i = 0; i < 64; i++) set(0x10000 + i * 4, (fn)(uintptr_t)(0x1000 + i));
    for (uint32_t i = 0; i < 64; i++) set(0x10000 + i * 0x401000 / 256 * 4, (fn)(uintptr_t)(0x9000 + i));
    assert(!t_cache.find(0, generation));
    unsigned long hits[4] = {};
    std::vector<std::thread> t;
    for (unsigned i = 0; i < 4; i++) t.emplace_back(worker, i + 1, &hits[i]);
    for (auto& x : t) x.join();
    for (unsigned long h : hits) assert(h > 100000);
    std::printf("indirect-call cache: 4 threads, 8,000,000 lookups, %lu hits, all as the registry\n", hits[0] + hits[1] + hits[2] + hits[3]);
    return 0;
}
