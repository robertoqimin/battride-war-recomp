/* The fast path of include/port_ppu_memory.h for every translated store.
 *
 * Five hot generated chunks compile their guest stores inline through
 * port_ppu_memory.h; the rest call the runtime's vm_write8/16/32/64
 * (ppu_loader.cpp via loader_bridge.cpp), which check the write watches, the
 * bounds, null-page stores, SPU reservations and the raw SPU registers on every
 * store. Inlining more chunks was measured and rejected (larger executable, more
 * long frames: docs/PERFORMANCE.md). Instead the linker routes the calls here
 * (-Wl,--wrap): one small out-of-line function per width that stores directly
 * under the same conditions as port_ppu_store_fast() and hands everything else
 * -- active diagnostics, low/null, unaligned, out-of-range, raw SPU windows,
 * reserved lines -- to the original accessor. The translated code itself is
 * unchanged, so its GCC profiles still apply.
 *
 * STG02 fighting, interleaved A/B, 3 pairs: 57.4 fps against 56.1, worst 5 s
 * 46.9 against 45.7 (the main thread builds the frame's commands in chunk 020,
 * which has no inline path). The diagnostics, null-sweep and bounds conditions
 * are one compare against port_ppu_store_end (include/port_ppu_store_gate.h):
 * worst 5 s 56.3 against 54.7. */
#include <stdint.h>
extern uint8_t* vm_base;
#ifdef PORT_VM_FIXED_ADDR
#define VM_AT(ea) ((uint8_t*)(uintptr_t)(PORT_VM_FIXED_ADDR) + (ea))   /* as in the lifted code (PORT_VM_FIXED) */
#else
#define VM_AT(ea) (vm_base + (ea))
#endif
#if defined(__ELF__)
#define PORT_DIRECT __attribute__((visibility("hidden")))      /* the address itself, not a GOT entry */
#else
#define PORT_DIRECT
#endif
extern uint32_t port_ppu_store_span PORT_DIRECT;               /* port_ppu_store_end - 0x10000 */
extern uint32_t g_barrier_sync_watch;
extern unsigned char port_spu_coh_bitmap_data[] PORT_DIRECT;   /* spu_coherency_bridge.c */
void __real_vm_write8(uint64_t a, uint8_t v);
void __real_vm_write16(uint64_t a, uint16_t v);
void __real_vm_write32(uint64_t a, uint32_t v);
void __real_vm_write64(uint64_t a, uint64_t v);
/* The bitmap is all zero until the first reservation, and spu_coh_reserve
 * sets a bit before it arms: the armed flag would tell nothing more. */
static inline __attribute__((always_inline)) int store_fast(uint32_t ea, uint32_t n)
{
    if (__builtin_expect(g_barrier_sync_watch | (ea & (n - 1u)), 0) ||
        __builtin_expect(ea - 0x10000u >= port_ppu_store_span, 0)) return 0;
    return !((__atomic_load_n(&port_spu_coh_bitmap_data[ea >> 10], __ATOMIC_RELAXED) >> ((ea >> 7) & 7u)) & 1u);
}
void __wrap_vm_write8(uint64_t a, uint8_t v) { const uint32_t ea = (uint32_t)a; if (!store_fast(ea, 1)) { __real_vm_write8(a, v); return; } __atomic_store_n(VM_AT(ea), v, __ATOMIC_RELAXED); }
void __wrap_vm_write16(uint64_t a, uint16_t v) { const uint32_t ea = (uint32_t)a; if (!store_fast(ea, 2)) { __real_vm_write16(a, v); return; } __atomic_store_n((uint16_t*)(VM_AT(ea)), __builtin_bswap16(v), __ATOMIC_RELAXED); }
void __wrap_vm_write32(uint64_t a, uint32_t v) { const uint32_t ea = (uint32_t)a; if (!store_fast(ea, 4)) { __real_vm_write32(a, v); return; } __atomic_store_n((uint32_t*)(VM_AT(ea)), __builtin_bswap32(v), __ATOMIC_RELAXED); }
void __wrap_vm_write64(uint64_t a, uint64_t v) { const uint32_t ea = (uint32_t)a; if (!store_fast(ea, 8)) { __real_vm_write64(a, v); return; } __atomic_store_n((uint64_t*)(VM_AT(ea)), __builtin_bswap64(v), __ATOMIC_RELAXED); }
