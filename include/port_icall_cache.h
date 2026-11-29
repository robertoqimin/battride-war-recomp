#pragma once
/* The last targets of indirect calls, per guest thread, in front of the
 * address -> function hash (loader_bridge.cpp). The hash is two arrays of 3 MB
 * together, so a lookup missed the cache twice; a direct-mapped slot here is
 * one line. `generation` is the registry's count of changes: a thread whose
 * count is old starts over, so a function registered over another is seen. */
#include <stdint.h>

template <class Fn, unsigned Slots = 1024>
struct port_icall_cache {
    struct slot { uint32_t addr; Fn fn; };
    uint32_t generation;                /* zero-initialised: thread-local, no constructor */
    slot slots[Slots];

    static unsigned index(uint32_t addr) { return ((addr >> 2) ^ (addr >> 12)) % Slots; }

    /* The function at addr, or null: not known here. Address 0 never hits. */
    Fn find(uint32_t addr, uint32_t now)
    {
        if (__builtin_expect(generation != now, 0)) return nullptr;
        const slot& s = slots[index(addr)];
        return s.addr == addr && addr ? s.fn : nullptr;
    }
    void put(uint32_t addr, Fn fn, uint32_t now)
    {
        if (generation != now) {
            for (slot& s : slots) s = {};
            generation = now;
        }
        slots[index(addr)] = { addr, fn };
    }
};
