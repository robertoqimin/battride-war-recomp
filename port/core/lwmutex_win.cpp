/* sys_lwmutex without a kernel call when nobody waits (Windows).
 *
 * The SDK backs each guest lwmutex with a kernel semaphore: every lock is a
 * WaitForSingleObject(sem, 0) and every unlock a ReleaseSemaphore, two system
 * calls even when the mutex is free. In crowded STG02 combat those calls were
 * about 6% of runTaskMain's samples (docs/PERFORMANCE.md, "runTaskMain on
 * Windows"), the thread that limits the frame rate there.
 *
 * Here each mutex is a three-state word (0 free, 1 locked, 2 locked with
 * waiters) in a table keyed by guest address, in the usual futex pattern: a
 * free lock and an unlock with no waiters are one atomic instruction; only a
 * contended lock sleeps (WaitOnAddress) and only an unlock that saw waiters
 * wakes one (WakeByAddressSingle). Like the semaphore, it can be released by
 * any thread: the guest hands lwmutex ownership between threads.
 *
 * Everything the guest can see is the SDK's: the owner and recursion fields at
 * +0x00 and +0x0C, stamped the same way, the recursive re-lock, the lock
 * timeout in r4 (ETIMEDOUT 0x8001000B), and trylock's 0x8001000B when taken.
 * The port's blocking lwcond (stubs.cpp) releases and retakes the mutex
 * through these handlers. sys_lwmutex_destroy stays the SDK's no-op.
 *
 * Installed by port_register_hle_early only together with that lwcond (the
 * SDK's lwcond takes the SDK's semaphore directly); PORT_LWMUTEX_SDK=1 keeps
 * the SDK's lwmutex. */
#ifdef _WIN32
#include "ppu_recomp.h"
#include "ps3emu/nid.h"
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" void ps3_hle_register_ctx(uint32_t, const char*, void (*)(ppu_context*));

namespace {
constexpr uint32_t kOwner = 0x00, kAttr = 0x08, kRecur = 0x0C;
constexpr uint32_t kTimedOut = 0x8001000Bu;
constexpr uint32_t kSlots = 65536;   /* the SDK's table size */

struct Slot { std::atomic<uint32_t> addr{0}; std::atomic<int32_t> state{0}; };
Slot s_slots[kSlots];

/* The mutex's word, created free on first use; nullptr when the table is
 * full, which (like the SDK) leaves that mutex unlocked. */
std::atomic<int32_t>* word(uint32_t addr)
{
    if (!addr) return nullptr;
    const uint32_t h = addr * 2654435761u;
    for (uint32_t i = 0; i < kSlots; i++) {
        Slot& s = s_slots[(h + i) & (kSlots - 1)];
        uint32_t cur = s.addr.load(std::memory_order_acquire);
        if (cur == addr) return &s.state;
        if (cur == 0) {
            if (s.addr.compare_exchange_strong(cur, addr, std::memory_order_acq_rel)) return &s.state;
            if (cur == addr) return &s.state;   /* another thread created it */
        }
    }
    return nullptr;
}

uint32_t self_of(const ppu_context* c)
{
    return (uint32_t)c->thread_id ? (uint32_t)c->thread_id : 0x7FFFFFFEu;   /* the SDK's LWM_SELF */
}

bool try_take(std::atomic<int32_t>* w)
{
    int32_t free_ = 0;
    return w->compare_exchange_strong(free_, 1, std::memory_order_acquire);
}

/* Blocks until taken (true) or until the timeout in microseconds, 0 meaning
 * none, runs out (false). */
bool take(std::atomic<int32_t>* w, uint64_t timeout_us, const ppu_context* c, uint32_t lwm)
{
    for (int i = 0; i < 64; i++) {           /* guest critical sections are short */
        if (w->load(std::memory_order_relaxed) == 0 && try_take(w)) return true;
        YieldProcessor();
    }
    const ULONGLONG start = GetTickCount64();
    const ULONGLONG deadline = timeout_us ? start + (timeout_us + 999) / 1000 : 0;
    ULONGLONG next_report = start + 5000;
    for (;;) {
        if (w->exchange(2, std::memory_order_acquire) == 0) return true;
        const ULONGLONG now = GetTickCount64();
        if (now >= next_report) {            /* a wait this long is a hang: name it */
            std::fprintf(stderr, "[port-lwmutex] tid=%llu waiting %llu ms on lwmutex %08X (owner %u recursion %u)\n",
                         (unsigned long long)c->thread_id, now - start, lwm,
                         vm_read32(lwm + kOwner), vm_read32(lwm + kRecur));
            next_report = now + 5000;
        }
        DWORD ms = (DWORD)(next_report - now);
        if (timeout_us) {
            if (now >= deadline) return false;   /* the word stays 2: one spare wake, harmless */
            if (deadline - now < ms) ms = (DWORD)(deadline - now);
        }
        int32_t two = 2;
        WaitOnAddress(w, &two, sizeof two, ms);
    }
}

void release(std::atomic<int32_t>* w)
{
    if (w->exchange(0, std::memory_order_release) == 2) WakeByAddressSingle(w);
}

void stamp(ppu_context* c, uint32_t lwm)
{
    vm_write32(lwm + kOwner, self_of(c));
    vm_write32(lwm + kRecur, 1);
    c->gpr[3] = 0;
}

bool relock(ppu_context* c, uint32_t lwm)
{
    /* Only the holder ever stamps owner = self, so this check is race-free. */
    if (vm_read32(lwm + kOwner) != self_of(c) || vm_read32(lwm + kRecur) == 0) return false;
    vm_write32(lwm + kRecur, vm_read32(lwm + kRecur) + 1);
    c->gpr[3] = 0;
    return true;
}

void lwm_create(ppu_context* c)
{
    const uint32_t lwm = (uint32_t)c->gpr[3], attr = (uint32_t)c->gpr[4];
    vm_write32(lwm + kOwner, 0);
    vm_write32(lwm + 0x04, 0);
    vm_write32(lwm + kAttr, attr ? vm_read32(attr) : 0);
    vm_write32(lwm + kRecur, 0);
    vm_write32(lwm + 0x10, 0);
    vm_write32(lwm + 0x14, 0);
    /* A recreate at a reused address starts free, as the SDK forces its
     * semaphore signalled. */
    if (std::atomic<int32_t>* w = word(lwm)) if (w->exchange(0) == 2) WakeByAddressAll(w);
    c->gpr[3] = 0;
}

void lwm_lock(ppu_context* c)
{
    const uint32_t lwm = (uint32_t)c->gpr[3];
    std::atomic<int32_t>* w = word(lwm);
    if (w) {
        if (relock(c, lwm)) return;
        if (!try_take(w) && !take(w, c->gpr[4], c, lwm)) { c->gpr[3] = (uint64_t)(int64_t)(int32_t)kTimedOut; return; }
    }
    stamp(c, lwm);
}

void lwm_trylock(ppu_context* c)
{
    const uint32_t lwm = (uint32_t)c->gpr[3];
    std::atomic<int32_t>* w = word(lwm);
    if (w) {
        if (relock(c, lwm)) return;
        if (!try_take(w)) { c->gpr[3] = (uint64_t)(int64_t)(int32_t)kTimedOut; return; }
    }
    stamp(c, lwm);
}

void lwm_unlock(ppu_context* c)
{
    const uint32_t lwm = (uint32_t)c->gpr[3];
    const uint32_t rc = vm_read32(lwm + kRecur);
    if (rc > 1) { vm_write32(lwm + kRecur, rc - 1); c->gpr[3] = 0; return; }
    vm_write32(lwm + kRecur, 0);
    vm_write32(lwm + kOwner, 0);
    if (std::atomic<int32_t>* w = word(lwm)) release(w);   /* a free mutex stays free */
    c->gpr[3] = 0;
}
}

extern "C" void port_register_lwmutex(void)
{
    const char* sdk = std::getenv("PORT_LWMUTEX_SDK");
    if (sdk && *sdk && *sdk != '0') return;
    ps3_hle_register_ctx(ps3_compute_nid("sys_lwmutex_create"), "sys_lwmutex_create", lwm_create);
    ps3_hle_register_ctx(ps3_compute_nid("sys_lwmutex_lock"), "sys_lwmutex_lock", lwm_lock);
    ps3_hle_register_ctx(ps3_compute_nid("sys_lwmutex_trylock"), "sys_lwmutex_trylock", lwm_trylock);
    ps3_hle_register_ctx(ps3_compute_nid("sys_lwmutex_unlock"), "sys_lwmutex_unlock", lwm_unlock);
    std::fprintf(stderr, "[port] user-space sys_lwmutex installed\n");
}
#endif
