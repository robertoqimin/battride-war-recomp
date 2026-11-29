/* Native replacements for hot translated PPU functions.
 *
 * Each is the lifted function written again with the guest registers in
 * locals instead of ctx, its condition-register updates folded, and the
 * guest stack slots it writes and reads back kept in locals and stored once
 * on the way out. On return every register, the condition register and those
 * stack slots hold exactly what the lifted function leaves; every other guest
 * load is the same vm_read32 in the same order. include/port_ppu_native.h
 * makes the lifted definitions weak so these take every call.
 *
 * PORT_PPU_NATIVE=0 runs the lifted functions; PORT_PPU_NATIVE=check runs
 * both on each call, keeps the lifted result and reports any difference.
 * PORT_PPU_PAIR_TEST=0 runs the lifted pair test only (see pair_rejected).
 * PORT_PPU_LOOKUP_CACHE=0 walks the list on every lookup (see below); in
 * check mode the lookup's counters are reported too. */
#include "port_ppu_memory.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

/* The function's name in this edition's lift (func_004B5120 in BLJS10220;
 * recompile.json, set by CMake). */
#ifndef PORT_FN_NATIVE_LOOKUP
#error "PORT_FN_NATIVE_LOOKUP: the lifted name of the native lookup (set by CMake)"
#endif
#define PORT_STR_(x) #x
#define PORT_STR(x) PORT_STR_(x)

void port_lifted_native_lookup(ppu_context* ctx);
#ifdef PORT_FN_PAIR_TEST
void port_lifted_pair_test(ppu_context* ctx);
#endif

namespace {

int native_mode()
{
    static int mode = -1;               /* benign race: same value either way */
    if (mode < 0) {
        const char* v = std::getenv("PORT_PPU_NATIVE");
        mode = !v ? 1 : !std::strcmp(v, "check") ? 2 : std::atoi(v) ? 1 : 0;
    }
    return mode;
}

/* The last entry found for a key, per guest thread, checked against guest
 * memory on every use. Why a checked entry is what the walk would return:
 *  - the list is doubly linked (entry+4 previous, entry+8 next) and removal
 *    clears both links and relinks the neighbours, so "previous->next is this
 *    entry" holds only while the entry is in the list;
 *  - entries are only added at the tail and keys come from a counter in the
 *    manager (+0x4C), so no entry with the same key can get in front of it.
 * A lookup that fails any check walks, as before. Not-found lookups are not
 * cached: nothing in the list proves them. */
struct lookup_slot { uint32_t manager, key, entry, node; };
constexpr uint32_t kLookupSlots = 2048;        /* keys are consecutive: low bits */
thread_local lookup_slot t_lookup[kLookupSlots];

struct lookup_stats { unsigned long calls, first, hits, stale, walks, missed, steps; };
lookup_stats g_lookup;                 /* check mode only */
bool g_lookup_count;

bool lookup_cache_on()
{
    static int on = -1;                 /* benign race: same value either way */
    if (on < 0) {
        const char* v = std::getenv("PORT_PPU_LOOKUP_CACHE");
        on = !v || std::atoi(v) != 0;
    }
    return on != 0;
}

/* Compare two sign-extended words into CR field `shift`, with XER[SO]. */
#define CMPW(shift, a, b) do { const int64_t _a = (a), _b = (b); \
    cr = (cr & ~(0xFu << (shift))) | \
         ((((_a < _b) ? 8u : (_a > _b) ? 4u : 2u) | so) << (shift)); } while (0)

/* Find, in the list headed at r3+0x104, the entry whose node (entry+0) has
 * key r4 at node+0xC: r3 = the node, or 0. Entries link through entry+8; a
 * null link reads as 1, the end. 22.5% of the runTaskMain thread in STG02
 * combat when lifted: every step stored the current entry to sp-4 and loaded
 * it back, and stored 1 to sp-0xC, through the guarded accessors. */
void native_lookup(ppu_context* ctx)
{
    uint64_t r0 = ctx->gpr[0], r3 = ctx->gpr[3], r5 = ctx->gpr[5], r6 = ctx->gpr[6];
    uint64_t r7 = ctx->gpr[7], r8 = ctx->gpr[8], r9 = ctx->gpr[9], r10;
    uint64_t r11 = ctx->gpr[11], r12 = ctx->gpr[12];
    const uint64_t r4 = ctx->gpr[4], sp = ctx->gpr[1];
    const uint32_t so = (ctx->xer >> 31) & 1u;
    uint32_t cr = ctx->cr;
    uint32_t slot4;                     /* [sp-4]; [sp-0xC] is always 1 */
    const uint32_t manager = (uint32_t)r3, key = (uint32_t)r4;
    lookup_slot* slot = nullptr;
    unsigned long steps = 1;
    const bool count = g_lookup_count;
    if (count) g_lookup.calls++;

    r10 = r3;
    r0 = vm_read32(r10 + 0x104); r10 += 0x104;
    CMPW(0, (int32_t)r0, 0);
    if ((cr >> 1) & 1) goto L51D8;
L5130:
    slot4 = (uint32_t)r0;
    r9 = slot4;
    r0 = 1;
    CMPW(28, (int32_t)r0, (int32_t)r9);
    if ((cr >> 29) & 1) goto L51C4;
    r11 = r9 & 0xFFFFFFFFull;          /* rldicl r11,r9,0,32 */
    r3 = vm_read32(r11 + 0x0);
    r5 = vm_read32(r3 + 0xC);
    CMPW(24, (int32_t)r5, (int32_t)r4);
    if ((cr >> 25) & 1) {
        if (count) g_lookup.first++;
        goto out;
    }
    if (lookup_cache_on()) {
        slot = &t_lookup[key % kLookupSlots];
        if (slot->entry && slot->key == key && slot->manager == manager) {
            const uint32_t entry = slot->entry, node = slot->node;
            uint32_t prev;
            if (vm_read32(entry) == node && vm_read32((uint64_t)node + 0xC) == key &&
                (prev = vm_read32((uint64_t)entry + 4)) != 0 && prev != 0xFFFFFFFFu &&
                vm_read32((uint64_t)prev + 8) == entry) {
                /* The registers the walk leaves on reaching this entry. */
                CMPW(4, (int32_t)prev, (int64_t)-1);
                CMPW(0, (int32_t)entry, 0);
                CMPW(28, 1, (int32_t)entry);
                CMPW(24, (int32_t)key, (int32_t)key);
                r3 = node; r8 = 1; r9 = r11 = entry; r12 = key;
                slot4 = entry;
                if (count) g_lookup.hits++;
                goto out;
            }
            if (count) g_lookup.stale++;
        }
    }
    goto L5198;
L5160:
    r9 = vm_read32(r11 + 0x8);
    CMPW(0, (int32_t)r9, 0);
    if ((cr >> 1) & 1) goto L51CC;
    slot4 = (uint32_t)r9;
L5170:
    r9 = slot4;
    r8 = 1;
    CMPW(28, (int32_t)r8, (int32_t)r9);
    r11 = r9 & 0xFFFFFFFFull;          /* rldicl r11,r9,0,32 */
    if ((cr >> 29) & 1) goto L51C4;
L5188:
    r3 = vm_read32(r11 + 0x0);
    r12 = vm_read32(r3 + 0xC);
    CMPW(24, (int32_t)r12, (int32_t)r4);
    steps++;
    if ((cr >> 25) & 1) {
        if (slot) *slot = { manager, key, (uint32_t)r11, (uint32_t)r3 };
        if (count) { g_lookup.walks++; g_lookup.steps += steps; }
        goto out;
    }
L5198:
    r3 = slot4;
    CMPW(4, (int32_t)r3, (int64_t)-1);
    if (!((cr >> 5) & 1)) goto L5160;
    r6 = vm_read32(r10 + 0x0);
    r8 = 1;
    slot4 = (uint32_t)r6;
    r9 = slot4;
    CMPW(28, (int32_t)r8, (int32_t)r9);
    r11 = r9 & 0xFFFFFFFFull;          /* rldicl r11,r9,0,32 */
    if (!((cr >> 29) & 1)) goto L5188;
L51C4:
    r3 = 0;
    if (count) { g_lookup.missed++; g_lookup.steps += steps; }
    goto out;
L51CC:
    r7 = 1;
    slot4 = (uint32_t)r7;
    goto L5170;
L51D8:
    r0 = 1;
    goto L5130;
out:
    ctx->gpr[0] = r0; ctx->gpr[3] = r3; ctx->gpr[5] = r5; ctx->gpr[6] = r6;
    ctx->gpr[7] = r7; ctx->gpr[8] = r8; ctx->gpr[9] = r9; ctx->gpr[10] = r10;
    ctx->gpr[11] = r11; ctx->gpr[12] = r12;
    ctx->cr = cr;
    vm_write32(sp + -0x4, slot4);
    vm_write32(sp + -0xC, 1u);
}

#undef CMPW

/* PORT_PPU_NATIVE=check: the lifted function and then the native one from the
 * same registers; the lifted result is kept. */
void check(const char* name, void (*lifted)(ppu_context*), void (*native)(ppu_context*),
           ppu_context* ctx)
{
    static unsigned long calls, bad;
    g_lookup_count = true;
    const uint64_t sp = ctx->gpr[1];
    ppu_context want = *ctx, got = *ctx;
    lifted(&want);
    const uint32_t want4 = vm_read32(sp - 0x4), wantC = vm_read32(sp - 0xC);
    native(&got);
    const uint32_t got4 = vm_read32(sp - 0x4), gotC = vm_read32(sp - 0xC);
    if ((std::memcmp(&want, &got, sizeof want) || want4 != got4 || wantC != gotC) && bad++ < 16)
        std::fprintf(stderr, "[ppu-native] MISMATCH %s: r3 %llx/%llx cr %08x/%08x sp-4 %08x/%08x\n", name,
                     (unsigned long long)want.gpr[3], (unsigned long long)got.gpr[3],
                     want.cr, got.cr, want4, got4);
    if (++calls % 1000000ul == 0) {
        std::fprintf(stderr, "[ppu-native] check %s: %lu calls, %lu mismatches\n", name, calls, bad);
        const lookup_stats& g = g_lookup;
        std::fprintf(stderr, "[ppu-native] lookup: %lu calls, %lu at the head, %lu cache hits, %lu stale, "
                     "%lu walked and found, %lu not found, %lu entries walked\n",
                     g.calls, g.first, g.hits, g.stale, g.walks, g.missed, g.steps);
    }
    vm_write32(sp - 0x4, want4);
    vm_write32(sp - 0xC, wantC);
    *ctx = want;
}

#ifdef PORT_FN_PAIR_TEST
#define CMPW(shift, a, b) do { const int64_t _a = (a), _b = (b); \
    cr = (cr & ~(0xFu << (shift))) | \
         ((((_a < _b) ? 8u : (_a > _b) ? 4u : 2u) | ((xer >> 31) & 1u)) << (shift)); } while (0)
#define CR_EQ(shift) ((cr >> ((shift) + 1)) & 1u)

/* srawi, n in 1..31: XER[CA] as the lifted helper sets it. */
inline uint64_t sraw(uint32_t* xer, int32_t v, int n)
{
    const uint32_t ca = v < 0 && ((uint32_t)v & ((1u << n) - 1u)) ? 1u : 0u;
    *xer = (*xer & ~(1u << 29)) | (ca << 29);
    return (uint64_t)(int64_t)(v >> n);
}

struct pair_stats { unsigned long calls, at[8], passed; };
pair_stats g_pair;                     /* check mode only */

/* The collision pair test's early tests (func_0042D188 in BLJS10220: r3 and
 * r4 are the two colliders): null, category flags, the two 128-bit masks,
 * same owner, the ignore bit and an empty shape list. The lifted function
 * saves nineteen registers to the guest stack before the first of them. This
 * only reads guest memory. A rejected pair: true, with the volatile registers,
 * cr and xer the lifted function leaves in `c` (r3 = 0; the saved registers
 * are unchanged, and the dead frame below the stack pointer is not written).
 * Otherwise false and `c` is untouched. */
bool pair_rejected(ppu_context* c, int* where)
{
    uint64_t r0 = c->lr, r3 = c->gpr[3], r4 = c->gpr[4], r5 = c->gpr[5], r6 = c->gpr[6];
    uint64_t r7 = c->gpr[7], r8 = c->gpr[8], r9 = c->gpr[9], r10 = c->gpr[10];
    uint64_t r11 = c->gpr[11], r12 = c->gpr[12];
    const uint64_t a = r3, b = r4;
    uint32_t xer = c->xer;
    uint32_t cr = c->cr;
    int at = 0;

    CMPW(0, (int32_t)r4, 0);
    if (CR_EQ(0)) goto reject;
    at = 1;
    r4 = vm_read32(a + 0x78);
    r3 = r4 & 1;
    CMPW(28, (int32_t)r3, 0);
    if (!CR_EQ(28)) {
        r6 = vm_read32(b + 0x7C);
        r5 = r6 & 1;
        CMPW(24, (int32_t)r5, 0);
        if (!CR_EQ(24)) {
            r8 = vm_read32(a + 0x70);
            r7 = r8 & 0x40000;
            CMPW(4, (int32_t)r7, 0);
            if (CR_EQ(4)) goto reject;
            r10 = vm_read32(b + 0x70);
            r9 = r10 & 0x40000;
            CMPW(0, (int32_t)r9, 0);
            if (CR_EQ(0)) goto reject;
        }
    }
    at = 2;
    {   /* The mask test it calls: group a against group b, two masks. */
        const uint64_t ma = (uint32_t)(a + 0x11C), mb = (uint32_t)(b + 0x11C);
        const uint64_t na = (uint32_t)(a + 0x12C), nb = (uint32_t)(b + 0x12C);
        r12 = a + 0x12C;
        r4 = mb; r5 = na; r6 = nb;
        r0 = vm_read32(ma); r11 = r5; r9 = vm_read32(mb); r10 = r0 & r9;
        CMPW(28, (int32_t)r10, 0);
        if (!CR_EQ(28)) goto second;
        r8 = vm_read32(ma + 4); r7 = vm_read32(mb + 4); r5 = r8 & r7;
        CMPW(24, (int32_t)r5, 0);
        if (!CR_EQ(24)) goto second;
        r9 = vm_read32(ma + 8); r5 = 0; r10 = vm_read32(mb + 8); r12 = r9 & r10;
        CMPW(4, (int32_t)r12, 0);
        if (!CR_EQ(4)) goto second;
        r0 = vm_read32(ma + 0xC); r7 = vm_read32(mb + 0xC); r3 = r0 & r7;
        CMPW(0, (int32_t)r3, 0);
        if (CR_EQ(0)) goto masked;
    second:
        r12 = vm_read32(na); r5 = 1; r8 = vm_read32(nb); r4 = r12 & r8;
        CMPW(28, (int32_t)r4, 0);
        if (!CR_EQ(28)) goto masked;
        r3 = vm_read32(na + 4); r9 = vm_read32(nb + 4); r10 = r3 & r9;
        CMPW(24, (int32_t)r10, 0);
        if (!CR_EQ(24)) goto masked;
        r0 = vm_read32(na + 8); r4 = vm_read32(nb + 8); r7 = r0 & r4;
        CMPW(4, (int32_t)r7, 0);
        if (!CR_EQ(4)) goto masked;
        r12 = vm_read32(na + 0xC); r10 = vm_read32(nb + 0xC); r8 = r12 & r10;
        r5 = sraw(&xer, (int32_t)r8, 31);
        r6 = r5 ^ r8; r11 = r5 - r6;
        r5 = (r11 >> 31) & 1;
    masked:
        r3 = (int64_t)(int32_t)r5;
    }
    CMPW(28, (int32_t)r3, 0);
    if (CR_EQ(28)) goto reject;
    at = 3;
    r3 = vm_read32(a + 0x70) & 0x20000;
    CMPW(24, (int32_t)r3, 0);
    if (!CR_EQ(24)) {
        const uint32_t owner = vm_read32(a + 0x98);
        r9 = vm_read32(b + 0x98);
        CMPW(4, (int32_t)r9, (int32_t)owner);
        if (CR_EQ(4)) {
            CMPW(0, (int32_t)r9, 0);
            if (!((cr >> 3) & 1)) goto reject;
        }
    }
    at = 4;
    {   /* Bit b+0x68 of the bit array at a+0x9C. */
        const uint64_t index = vm_read32(b + 0x68);
        uint64_t word = sraw(&xer, (int32_t)index, 5);
        { const uint64_t ca = (xer >> 29) & 1, sum = word + ca;
          xer = (xer & ~(1u << 29)) | ((sum < word) ? (1u << 29) : 0); word = sum; }
        const uint64_t bit = index - (uint32_t)((uint32_t)word << 5);
        const uint64_t mask = (uint64_t)((bit & 0x20) ? 0u : (1u << (bit & 0x1F)));
        const uint64_t at_ = (uint32_t)a + (int64_t)(int32_t)((uint64_t)(uint32_t)((uint32_t)word << 2) + 0x90);
        CMPW(28, (int32_t)(mask & vm_read32(at_ + 0xC)), 0);
        if (!CR_EQ(28)) goto reject;
    }
    at = 5;
    CMPW(24, (int32_t)vm_read32(a + 0x64), 0);
    if (CR_EQ(24)) goto reject;
    return false;
reject:
    c->gpr[0] = r0; c->gpr[3] = 0; c->gpr[4] = r4; c->gpr[5] = r5; c->gpr[6] = r6;
    c->gpr[7] = r7; c->gpr[8] = r8; c->gpr[9] = r9; c->gpr[10] = r10;
    c->gpr[11] = r11; c->gpr[12] = r12;
    c->cr = cr; c->xer = xer;
    *where = at;
    return true;
}
#undef CR_EQ
#undef CMPW

bool pair_test_on()
{
    static int on = -1;                 /* benign race: same value either way */
    if (on < 0) {
        const char* v = std::getenv("PORT_PPU_PAIR_TEST");
        on = !v || std::atoi(v) != 0;
    }
    return on != 0;
}

/* PORT_PPU_NATIVE=check: the decision on a copy first (it only reads), then
 * the lifted function; a rejected pair must leave the same registers. */
void check_pair(ppu_context* ctx)
{
    static unsigned long bad;
    ppu_context got = *ctx;
    int where = 0;
    const bool rejected = pair_rejected(&got, &where);
    port_lifted_pair_test(ctx);
    if (rejected) {
        g_pair.at[where]++;
        if (std::memcmp(ctx, &got, sizeof got) && bad++ < 16) {
            std::fprintf(stderr, "[ppu-native] MISMATCH pair test at %d: cr %08x/%08x", where, ctx->cr, got.cr);
            for (int i = 0; i < 32; i++)
                if (ctx->gpr[i] != got.gpr[i])
                    std::fprintf(stderr, " r%d %llx/%llx", i, (unsigned long long)ctx->gpr[i],
                                 (unsigned long long)got.gpr[i]);
            std::fprintf(stderr, "\n");
        }
    } else g_pair.passed++;
    if (++g_pair.calls % 1000000ul == 0)
        std::fprintf(stderr, "[ppu-native] pair test: %lu calls, %lu mismatches, %lu passed on; rejected: null %lu, "
                     "flags %lu, masks %lu, owner %lu, ignore bit %lu, no shapes %lu\n", g_pair.calls, bad,
                     g_pair.passed, g_pair.at[0], g_pair.at[1], g_pair.at[2], g_pair.at[3], g_pair.at[4], g_pair.at[5]);
}
#endif

}  // namespace

void PORT_FN_NATIVE_LOOKUP(ppu_context* ctx)
{
    switch (native_mode()) {
    case 1:  native_lookup(ctx); break;
    case 0:  port_lifted_native_lookup(ctx); break;
    default: check(PORT_STR(PORT_FN_NATIVE_LOOKUP), port_lifted_native_lookup, native_lookup, ctx); break;
    }
}

#ifdef PORT_FN_PAIR_TEST
void PORT_FN_PAIR_TEST(ppu_context* ctx)
{
    int where;
    switch (native_mode()) {
    case 1:  if (pair_test_on() && pair_rejected(ctx, &where)) return;
             port_lifted_pair_test(ctx); break;
    case 0:  port_lifted_pair_test(ctx); break;
    default: check_pair(ctx); break;
    }
}
#endif
