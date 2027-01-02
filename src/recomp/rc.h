/* SPDX-License-Identifier: MPL-2.0 */
/* The runtime interface of recompiled game code (bloodborne-recomp's docs/RECOMPILATION.md): what the C written by
 * tools/recomp/bbrecomp.c includes, and what the program (the game, tools/recomp/replay.c) gives it.
 *
 * A recompiled function takes the guest CPU state at the function's entry (its return address on
 * top of the guest stack) and returns with cpu->rip at the address it returned to, as the guest
 * code does. Guest registers live in locals inside; the CPU flags are computed lazily (RcFlags):
 * clang drops what no instruction reads. */
#ifndef BB_RECOMP_RC_H
#define BB_RECOMP_RC_H
#include "../cpu/cpu_internal.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define BB_RECOMP_API_VERSION 5u
#define BB_RECOMP_INIT "bb_recomp_init"

typedef struct {
    uint32_t version;
    uint64_t image_base;
    /* Runs the guest instruction at cpu->rip (the interpreter); returns the next rip. */
    uint64_t (*step)(BbCpu *cpu);
    /* A call of guest `target` returning to `next` (nothing pushed yet); cpu->rip is `next` after. */
    void (*call)(BbCpu *cpu, uint64_t target, uint64_t next);
    /* A tail call of cpu->rip (the function's return address on top of the stack); cpu->rip is
     * where it returned to after. */
    void (*tail)(BbCpu *cpu);
    /* The rest of the function from cpu->rip in the translator (its return address at entry_rsp);
     * cpu->rip is where it returned to after. */
    void (*bail)(BbCpu *cpu, uint64_t entry_rsp);
    /* Code generated with BB_RECOMP_TRACE=1 calls this before each instruction (its image
     * offset, the guest registers): tools/recomp/replay.c --lockstep. NULL elsewhere. */
    void (*trace)(uint64_t offset, const uint64_t r[16], const BbCpu *cpu);
    /* Non-zero when address is host code (outside all guest code ranges), not a guest function or
     * trap stub. */
    int (*is_host)(uint64_t address);
} RcApi;

#ifndef BB_CPU_TRACE_H
typedef void (*RcFn)(BbCpu *cpu);
#endif
/* A recompiled function: its image offset and size, and the hash of the code it was generated
 * from (bbcpu_recomp_hash): a function the game's patches changed is left to the translator. The
 * hash reads a registered live patch site (bbcpu_recomp_allow_patch) as its original bytes, so a
 * function holding one stays recompiled; the library lists the sites it reads live in its
 * zero-terminated `uint64_t bb_recomp_live_sites[]` (image offset << 8 | size), and a registered
 * site it does not list is excluded instead.
 * `direct`: the slot the library's own calls of it go through, NULL until the program sets it to
 * `fn` (the functions it runs); empty, they go through RcApi.call. */
typedef struct { uint64_t offset, size, hash; RcFn fn; RcFn *direct; } RcFunction;
/* The library's entry point: keeps `api`, returns its functions. */
typedef const RcFunction *(*RcInit)(const RcApi *api, size_t *count);

/* ---- for generated code ---- */

/* Lazy flags: the last flag-setting operation and its operands, or FK_CPU (in cpu->flags). */
enum { FK_CPU, FK_ADD, FK_SUB, FK_LOGIC, FK_INC, FK_DEC };
static inline uint64_t rc_mask(int size) { return size >= 8 ? ~UINT64_C(0) : (UINT64_C(1) << (size * 8)) - 1; }

/* RFLAGS from the lazy state (as the interpreter computes them). */
static inline uint64_t rc_flags(int kind, uint64_t a, uint64_t b, uint64_t r, int size, int saved_cf,
                                uint64_t cpu_flags) {
    if (kind == FK_CPU) return cpu_flags;
    const uint64_t m = rc_mask(size), sign = UINT64_C(1) << (size * 8 - 1);
    a &= m; b &= m; r &= m;
    uint64_t f = cpu_flags & ~(uint64_t)F_ARITH;
    int cf = 0, of = 0, af = 0;
    switch (kind) {
    case FK_ADD: cf = r < a; of = ((a ^ r) & (b ^ r) & sign) != 0; af = ((a ^ b ^ r) & 0x10) != 0; break;
    case FK_SUB: cf = a < b; of = ((a ^ b) & (a ^ r) & sign) != 0; af = ((a ^ b ^ r) & 0x10) != 0; break;
    case FK_INC: cf = saved_cf; of = r == sign; af = ((a ^ 1 ^ r) & 0x10) != 0; break;
    case FK_DEC: cf = saved_cf; of = r == sign - 1; af = ((a ^ 1 ^ r) & 0x10) != 0; break;
    default: break; /* FK_LOGIC: CF, OF, AF clear */
    }
    if (cf) f |= F_CF;
    if (of) f |= F_OF;
    if (af) f |= F_AF;
    if (!r) f |= F_ZF;
    if (r & sign) f |= F_SF;
    if (!__builtin_parity((unsigned)(r & 0xff))) f |= F_PF;
    return f;
}

/* Condition code cc (0 o, 1 no, 2 b, 3 nb, 4 z, ... 15 nle) of the lazy state. */
static inline __attribute__((always_inline)) int rc_cond(int cc, int kind, uint64_t a, uint64_t b, uint64_t r,
                                                         int size, int saved_cf, uint64_t cpu_flags) {
    int v;
    if (kind == FK_CPU) {
        switch (cc >> 1) {
        case 0: v = !!(cpu_flags & F_OF); break;
        case 1: v = !!(cpu_flags & F_CF); break;
        case 2: v = !!(cpu_flags & F_ZF); break;
        case 3: v = !!(cpu_flags & (F_CF | F_ZF)); break;
        case 4: v = !!(cpu_flags & F_SF); break;
        case 5: v = !!(cpu_flags & F_PF); break;
        case 6: v = !!(cpu_flags & F_SF) != !!(cpu_flags & F_OF); break;
        default: v = !!(cpu_flags & F_ZF) || (!!(cpu_flags & F_SF) != !!(cpu_flags & F_OF)); break;
        }
        return (cc & 1) ? !v : v;
    }
    const uint64_t m = rc_mask(size), sign = UINT64_C(1) << (size * 8 - 1);
    r &= m;
    switch (cc >> 1) {
    case 2: v = (r == 0); break;
    case 4: v = (r & sign) != 0; break;
    case 5: v = !__builtin_parity((unsigned)(r & 0xff)); break;
    case 1:
        a &= m; b &= m;
        v = kind == FK_SUB ? (a < b) : kind == FK_ADD ? (r < a) : kind == FK_LOGIC ? 0 : saved_cf;
        break;
    case 3:
        a &= m; b &= m;
        v = kind == FK_SUB ? (a <= b) : kind == FK_ADD ? (r < a || r == 0) : kind == FK_LOGIC ? (r == 0) : (saved_cf || r == 0);
        break;
    case 0:
        a &= m; b &= m;
        v = kind == FK_SUB ? (((a ^ b) & (a ^ r) & sign) != 0)
          : kind == FK_ADD ? (((a ^ r) & (b ^ r) & sign) != 0)
          : kind == FK_INC ? (r == sign)
          : kind == FK_DEC ? (r == sign - 1) : 0;
        break;
    case 6:
        if (kind == FK_SUB) { a &= m; b &= m; v = ((a ^ sign) < (b ^ sign)); }
        else if (kind == FK_LOGIC) v = (r & sign) != 0;
        else {
            a &= m; b &= m;
            const int sf = (r & sign) != 0;
            const int of = kind == FK_ADD ? (((a ^ r) & (b ^ r) & sign) != 0)
                         : kind == FK_INC ? (r == sign)
                         : kind == FK_DEC ? (r == sign - 1) : 0;
            v = sf != of;
        }
        break;
    default:
        if (kind == FK_SUB) { a &= m; b &= m; v = ((a ^ sign) <= (b ^ sign)); }
        else if (kind == FK_LOGIC) v = (r == 0) || ((r & sign) != 0);
        else {
            a &= m; b &= m;
            const int sf = (r & sign) != 0;
            const int of = kind == FK_ADD ? (((a ^ r) & (b ^ r) & sign) != 0)
                         : kind == FK_INC ? (r == sign)
                         : kind == FK_DEC ? (r == sign - 1) : 0;
            v = (r == 0) || (sf != of);
        }
        break;
    }
    return (cc & 1) ? !v : v;
}

/* Guest memory: x86 ordering between threads (bb_load/bb_store: acquire/release), or plain for
 * immutable .rodata (rc_ld_ro/rc_vld_ro), BB_RECOMP_TSO=stack relaxations (private frame slots,
 * callee-save areas, unconditional direct return addresses, and read-only GLOB_DAT GOT slots),
 * and relaxed non-sync functions (BB_RECOMP_TSO=sync).
 * The stack keeps x86 ordering too, return addresses included (other threads read and write
 * structures on it: a job reports into its creator's stack), except for the sites and frames the
 * generator has checked do not escape.
 * On ARMv8.3+ (RCPC), ldapr enforces exact x86-TSO load-acquire without the stlr->ldar SC stall. */
typedef uint16_t __attribute__((aligned(1))) rc_u16_u;
typedef uint32_t __attribute__((aligned(1))) rc_u32_u;
typedef uint64_t __attribute__((aligned(1))) rc_u64_u;
static inline uint64_t rc_ld_plain(uint64_t address, int size) {
    switch (size) {
    case 1: return *(const volatile uint8_t *)(uintptr_t)address;
    case 2: return *(const volatile rc_u16_u *)(uintptr_t)address;
    case 4: return *(const volatile rc_u32_u *)(uintptr_t)address;
    default: return *(const volatile rc_u64_u *)(uintptr_t)address;
    }
}
static inline void rc_st_plain(uint64_t address, int size, uint64_t value) {
    switch (size) {
    case 1: *(volatile uint8_t *)(uintptr_t)address = (uint8_t)value; break;
    case 2: *(volatile rc_u16_u *)(uintptr_t)address = (uint16_t)value; break;
    case 4: *(volatile rc_u32_u *)(uintptr_t)address = (uint32_t)value; break;
    default: *(volatile rc_u64_u *)(uintptr_t)address = value; break;
    }
}
static inline int32_t rc_ld_disp32(uint64_t address) {
    int32_t v;
    memcpy(&v, (const void *)(uintptr_t)address, 4);
    return v;
}
static inline BbVec rc_vld_live(uint64_t address, int size) {
    BbVec v;
    memset(&v, 0, sizeof(v));
    if (size == 4) { v.d[0] = *(const volatile rc_u32_u *)(uintptr_t)address; return v; }
    if (size == 8) { v.q[0] = *(const volatile rc_u64_u *)(uintptr_t)address; return v; }
    memcpy(v.b, (const void *)(uintptr_t)address, (size_t)size);
    return v;
}
static inline uint64_t rc_ld_ro(uint64_t address, int size) {
    switch (size) {
    case 1: return *(const uint8_t *)(uintptr_t)address;
    case 2: { uint16_t v; memcpy(&v, (const void *)(uintptr_t)address, 2); return v; }
    case 4: { uint32_t v; memcpy(&v, (const void *)(uintptr_t)address, 4); return v; }
    default: { uint64_t v; memcpy(&v, (const void *)(uintptr_t)address, 8); return v; }
    }
}
/* Non-volatile unaligned helpers for provably thread-private stack slots (TSO_STACK_PRIV,
 * callee_save_private, and direct call/ret return address slots under BB_RECOMP_TSO=stack).
 * Unlike rc_ld_plain/rc_st_plain (which remain volatile for live-redirect disp32 and GOT slots),
 * these let the compiler apply forwarding, SROA, and dead-store elimination. */
static inline uint64_t rc_ld_stack(uint64_t address, int size) {
    switch (size) {
    case 1: return *(const uint8_t *)(uintptr_t)address;
    case 2: { uint16_t v; memcpy(&v, (const void *)(uintptr_t)address, 2); return v; }
    case 4: { uint32_t v; memcpy(&v, (const void *)(uintptr_t)address, 4); return v; }
    default: { uint64_t v; memcpy(&v, (const void *)(uintptr_t)address, 8); return v; }
    }
}
static inline void rc_st_stack(uint64_t address, int size, uint64_t value) {
    switch (size) {
    case 1: *(uint8_t *)(uintptr_t)address = (uint8_t)value; break;
    case 2: { uint16_t v = (uint16_t)value; memcpy((void *)(uintptr_t)address, &v, 2); break; }
    case 4: { uint32_t v = (uint32_t)value; memcpy((void *)(uintptr_t)address, &v, 4); break; }
    default: memcpy((void *)(uintptr_t)address, &value, 8); break;
    }
}
/* Outlined cold slow paths for unaligned atomic-ordered loads/stores so aligned fast paths stay
 * compact per translation unit without introducing new external symbols. */
#if defined(__aarch64__) && defined(__clang__)
#define RC_PRESERVE_ALL __attribute__((preserve_all))
#else
#define RC_PRESERVE_ALL
#endif
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL uint64_t rc_ld_unaligned_2(uint64_t address) {
#if defined(__aarch64__)
#if defined(__APPLE__) && defined(__ARM_ARCH_8_4__)
    if (__builtin_expect((address & 15u) <= 14u, 1)) {
        uint64_t v;
        __asm__ volatile("ldaprh %w0, [%1]" : "=r"(v) : "r"(address) : "memory");
        return v;
    }
#endif
    uint64_t v;
    __asm__ volatile("ldrh %w0, [%1]\n\tdmb ishld" : "=r"(v) : "r"(address) : "memory");
    return v;
#else
    uint16_t v; memcpy(&v, (const void *)(uintptr_t)address, 2); return v;
#endif
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL uint64_t rc_ld_unaligned_4(uint64_t address) {
#if defined(__aarch64__)
#if defined(__APPLE__) && defined(__ARM_ARCH_8_4__)
    if (__builtin_expect((address & 15u) <= 12u, 1)) {
        uint64_t v;
        __asm__ volatile("ldapr %w0, [%1]" : "=r"(v) : "r"(address) : "memory");
        return v;
    }
#endif
    uint64_t v;
    __asm__ volatile("ldr %w0, [%1]\n\tdmb ishld" : "=r"(v) : "r"(address) : "memory");
    return v;
#else
    uint32_t v; memcpy(&v, (const void *)(uintptr_t)address, 4); return v;
#endif
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL uint64_t rc_ld_unaligned_8(uint64_t address) {
#if defined(__aarch64__)
#if defined(__APPLE__) && defined(__ARM_ARCH_8_4__)
    if (__builtin_expect((address & 15u) <= 8u, 1)) {
        uint64_t v;
        __asm__ volatile("ldapr %0, [%1]" : "=r"(v) : "r"(address) : "memory");
        return v;
    }
#endif
    uint64_t v;
    __asm__ volatile("ldr %0, [%1]\n\tdmb ishld" : "=r"(v) : "r"(address) : "memory");
    return v;
#else
    uint64_t v; memcpy(&v, (const void *)(uintptr_t)address, 8); return v;
#endif
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL void rc_st_unaligned_2(uint64_t address, uint64_t value) {
#if defined(__aarch64__)
#if defined(__APPLE__) && defined(__ARM_ARCH_8_4__)
    if (__builtin_expect((address & 15u) <= 14u, 1)) {
        __asm__ volatile("stlrh %w0, [%1]" :: "r"(value), "r"(address) : "memory");
        return;
    }
#endif
    __asm__ volatile("dmb ish\n\tstrh %w0, [%1]" :: "r"(value), "r"(address) : "memory");
#else
    uint16_t v = (uint16_t)value; memcpy((void *)(uintptr_t)address, &v, 2);
#endif
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL void rc_st_unaligned_4(uint64_t address, uint64_t value) {
#if defined(__aarch64__)
#if defined(__APPLE__) && defined(__ARM_ARCH_8_4__)
    if (__builtin_expect((address & 15u) <= 12u, 1)) {
        __asm__ volatile("stlr %w0, [%1]" :: "r"(value), "r"(address) : "memory");
        return;
    }
#endif
    __asm__ volatile("dmb ish\n\tstr %w0, [%1]" :: "r"(value), "r"(address) : "memory");
#else
    uint32_t v = (uint32_t)value; memcpy((void *)(uintptr_t)address, &v, 4);
#endif
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL void rc_st_unaligned_8(uint64_t address, uint64_t value) {
#if defined(__aarch64__)
#if defined(__APPLE__) && defined(__ARM_ARCH_8_4__)
    if (__builtin_expect((address & 15u) <= 8u, 1)) {
        __asm__ volatile("stlr %0, [%1]" :: "r"(value), "r"(address) : "memory");
        return;
    }
#endif
    __asm__ volatile("dmb ish\n\tstr %0, [%1]" :: "r"(value), "r"(address) : "memory");
#else
    memcpy((void *)(uintptr_t)address, &value, 8);
#endif
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL uint64_t rc_ld_unaligned(uint64_t address, int size) {
    switch (size) {
    case 1: {
#if defined(__aarch64__)
        uint64_t v;
        __asm__ volatile("ldrb %w0, [%1]\n\tdmb ishld" : "=r"(v) : "r"(address) : "memory");
        return v;
#else
        return *(const uint8_t *)(uintptr_t)address;
#endif
    }
    case 2: return rc_ld_unaligned_2(address);
    case 4: return rc_ld_unaligned_4(address);
    default: return rc_ld_unaligned_8(address);
    }
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL void rc_st_unaligned(uint64_t address, int size, uint64_t value) {
    switch (size) {
    case 1:
#if defined(__aarch64__)
        __asm__ volatile("dmb ish\n\tstrb %w0, [%1]" :: "r"(value), "r"(address) : "memory");
#else
        *(uint8_t *)(uintptr_t)address = (uint8_t)value;
#endif
        break;
    case 2: rc_st_unaligned_2(address, value); break;
    case 4: rc_st_unaligned_4(address, value); break;
    default: rc_st_unaligned_8(address, value); break;
    }
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL void rc_v16_st_unaligned(uint64_t address, uint64_t lo, uint64_t hi) {
#if defined(__aarch64__)
    bb_fence_store();
#endif
    memcpy((void *)(uintptr_t)address, &lo, 8);
    memcpy((void *)(uintptr_t)(address + 8), &hi, 8);
}
/* Non-volatile pure loads for compile-time constant .rodata / ro_got offsets (no "memory" clobber)
 * so LLVM can CSE, hoist, and reorder them across stores and barriers. */
static inline uint64_t rc_ld_ro_const(uint64_t address, int size) {
#if defined(__aarch64__)
    uint64_t v = 0;
    switch (size) {
    case 1: __asm__("ldrb %w0, [%1]" : "=r"(v) : "r"(address)); return v;
    case 2: __asm__("ldrh %w0, [%1]" : "=r"(v) : "r"(address)); return v;
    case 4: __asm__("ldr %w0, [%1]" : "=r"(v) : "r"(address)); return v;
    default: __asm__("ldr %0, [%1]" : "=r"(v) : "r"(address)); return v;
    }
#else
    return rc_ld_ro(address, size);
#endif
}
/* bb_load/bb_store with outlined cold unaligned slow paths: ldapr* with RCPC, else ldar*. */
static inline uint64_t rc_ld_tso(uint64_t address, int size) {
#if defined(__aarch64__)
    if (size == 1) return __atomic_load_n((const uint8_t *)(uintptr_t)address, __ATOMIC_ACQUIRE);
    if (__builtin_expect(!(address & (uint64_t)(size - 1)), 1)) {
        switch (size) {
        case 2: return __atomic_load_n((const uint16_t *)(uintptr_t)address, __ATOMIC_ACQUIRE);
        case 4: return __atomic_load_n((const uint32_t *)(uintptr_t)address, __ATOMIC_ACQUIRE);
        default: return __atomic_load_n((const uint64_t *)(uintptr_t)address, __ATOMIC_ACQUIRE);
        }
    }
    switch (size) {
    case 2: return rc_ld_unaligned_2(address);
    case 4: return rc_ld_unaligned_4(address);
    default: return rc_ld_unaligned_8(address);
    }
#else
    return bb_load(address, size);
#endif
}
static inline void rc_st_tso(uint64_t address, int size, uint64_t value) {
#if defined(__aarch64__)
    if (size == 1) { __atomic_store_n((uint8_t *)(uintptr_t)address, (uint8_t)value, __ATOMIC_RELEASE); return; }
    if (__builtin_expect(!(address & (uint64_t)(size - 1)), 1)) {
        switch (size) {
        case 2: __atomic_store_n((uint16_t *)(uintptr_t)address, (uint16_t)value, __ATOMIC_RELEASE); return;
        case 4: __atomic_store_n((uint32_t *)(uintptr_t)address, (uint32_t)value, __ATOMIC_RELEASE); return;
        default: __atomic_store_n((uint64_t *)(uintptr_t)address, value, __ATOMIC_RELEASE); return;
        }
    }
    switch (size) {
    case 2: rc_st_unaligned_2(address, value); return;
    case 4: rc_st_unaligned_4(address, value); return;
    default: rc_st_unaligned_8(address, value); return;
    }
#else
    bb_store(address, size, value);
#endif
}
static inline uint64_t rc_ld(uint64_t address, int size) { return rc_ld_tso(address, size); }
static inline void rc_st(uint64_t address, int size, uint64_t value) { rc_st_tso(address, size, value); }
static inline uint64_t rc_lds(uint64_t address, int size) { return rc_ld_tso(address, size); }
static inline void rc_sts(uint64_t address, int size, uint64_t value) { rc_st_tso(address, size, value); }
static inline void rc_fence_stst(void) {
#if defined(__aarch64__)
    __asm__ volatile("dmb ishst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

/* Cold unaligned compare-and-exchange fallback for ARM64: avoids SIGBUS on unaligned
 * CAS instructions without adding external symbol dependencies. Uses aligned 8-byte CAS
 * within a single 8-byte word, aligned 16-byte ldaxp/stlxp within a single 16-byte granule,
 * and traps on 16-byte-granule-crossing split locks (unsupported lock-free on ARM64). */
#if defined(__aarch64__)
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL int
rc_cas_unaligned(uint64_t address, int size, uint64_t expected, uint64_t desired, uint64_t *seen) {
    const uint64_t m = rc_mask(size);
    expected &= m;
    desired &= m;
    const unsigned off = (unsigned)(address & 7u);
    if (__builtin_expect(off + (unsigned)size <= 8u, 1)) {
        uint64_t *p = (uint64_t *)(uintptr_t)(address & ~UINT64_C(7));
        const unsigned sh = off * 8u;
        const uint64_t sm = m << sh;
        uint64_t cur = __atomic_load_n(p, __ATOMIC_SEQ_CST);
        for (;;) {
            const uint64_t val = (cur & sm) >> sh;
            *seen = val;
            if (val != expected) return 0;
            const uint64_t next = (cur & ~sm) | (desired << sh);
            if (__atomic_compare_exchange_n(p, &cur, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                return 1;
        }
    }
    const unsigned off16 = (unsigned)(address & 15u);
    if (__builtin_expect(off16 + (unsigned)size <= 16u, 1)) {
        uint64_t *p = (uint64_t *)(uintptr_t)(address & ~UINT64_C(15));
        const unsigned sh = off16 * 8u;
        const unsigned rsh = 64u - sh;
        const uint64_t lo_mask = m << sh;
        const uint64_t hi_mask = m >> rsh;
        for (;;) {
            uint64_t lo, hi;
            uint32_t st;
            __asm__ volatile("ldaxp %0, %1, [%2]" : "=r"(lo), "=r"(hi) : "r"(p) : "memory");
            const uint64_t val = ((lo >> sh) | (hi << rsh)) & m;
            if (val != expected) {
                __asm__ volatile("clrex" ::: "memory");
                *seen = val;
                return 0;
            }
            const uint64_t nlo = (lo & ~lo_mask) | ((desired << sh) & lo_mask);
            const uint64_t nhi = (hi & ~hi_mask) | ((desired >> rsh) & hi_mask);
            __asm__ volatile("stlxp %w0, %1, %2, [%3]"
                             : "=&r"(st) : "r"(nlo), "r"(nhi), "r"(p) : "memory");
            if (!st) {
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                *seen = val;
                return 1;
            }
        }
    }
    __builtin_trap();
}
#endif

/* One atomic compare-and-exchange (lock prefixes; the interpreter's atomic_cas): *seen gets the
 * value the operation found. */
static inline int rc_cas(uint64_t address, int size, uint64_t expected, uint64_t desired, uint64_t *seen) {
#if defined(__aarch64__)
    if (size != 1 && __builtin_expect((address & (uint64_t)(size - 1)) != 0, 0))
        return rc_cas_unaligned(address, size, expected, desired, seen);
#endif
    int ok;
    switch (size) {
    case 1: { uint8_t e = (uint8_t)expected; ok = __atomic_compare_exchange_n((uint8_t *)address, &e, (uint8_t)desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); *seen = e; break; }
    case 2: { uint16_t e = (uint16_t)expected; ok = __atomic_compare_exchange_n((uint16_t *)address, &e, (uint16_t)desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); *seen = e; break; }
    case 4: { uint32_t e = (uint32_t)expected; ok = __atomic_compare_exchange_n((uint32_t *)address, &e, (uint32_t)desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); *seen = e; break; }
    default: { uint64_t e = expected; ok = __atomic_compare_exchange_n((uint64_t *)address, &e, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); *seen = e; break; }
    }
    return ok;
}

/* SZP of a result into flags f (the interpreter's set_szp). */
static inline uint64_t rc_szp(uint64_t f, uint64_t r, int size) {
    r &= rc_mask(size);
    f &= ~(uint64_t)(F_ZF | F_SF | F_PF);
    if (!r) f |= F_ZF;
    if (r & (UINT64_C(1) << (size * 8 - 1))) f |= F_SF;
    if (!__builtin_parity((unsigned)(r & 0xff))) f |= F_PF;
    return f;
}

/* Flags after adc (sub = 0) or sbb (sub = 1) of a and b with carry giving r (the interpreter's). */
static inline uint64_t rc_carry_flags(uint64_t f, int sub, uint64_t a, uint64_t b, uint64_t carry, uint64_t r, int size) {
    const uint64_t m = rc_mask(size), sign = UINT64_C(1) << (size * 8 - 1);
    a &= m; b &= m; r &= m;
    f &= ~(uint64_t)F_ARITH;
    if (sub ? (carry ? a <= b : a < b) : (carry ? r <= a : r < a)) f |= F_CF;
    if (sub ? ((a ^ b) & (a ^ r) & sign) : ((a ^ r) & (b ^ r) & sign)) f |= F_OF;
    if ((a ^ b ^ r) & 0x10) f |= F_AF;
    return rc_szp(f, r, size);
}

/* Float to integer conversions (the interpreter's cvt_f2i32/64): out of range, the "integer
 * indefinite"; rounding from mxcsr unless truncating. */
static inline double rc_round_mxcsr(double x, uint32_t mxcsr) {
    switch ((mxcsr >> 13) & 3) {
    case 0: return __builtin_nearbyint(x);
    case 1: return __builtin_floor(x);
    case 2: return __builtin_ceil(x);
    default: return x;
    }
}
static inline int32_t rc_f2i32(double x, int truncate, uint32_t mxcsr) {
    if (x != x || x >= 2147483648.0 || x < -2147483648.0) return INT32_MIN;
    return (int32_t)(truncate ? x : rc_round_mxcsr(x, mxcsr));
}
static inline int64_t rc_f2i64(double x, int truncate, uint32_t mxcsr) {
    if (x != x || x >= 9223372036854775808.0 || x < -9223372036854775808.0) return INT64_MIN;
    return (int64_t)(truncate ? x : rc_round_mxcsr(x, mxcsr));
}

/* Flags after shl/shr/sar of `a` by `count` (masked, non-zero) giving `r` (the interpreter's). */
static inline uint64_t rc_shift_flags(uint64_t f, int kind, uint64_t a, unsigned count, uint64_t r, int size) {
    const int bits = size * 8;
    const uint64_t sign = UINT64_C(1) << (bits - 1);
    int cf;
    f &= ~(uint64_t)(F_CF | F_OF);
    if (kind == 0) { /* shl */
        cf = count <= (unsigned)bits && ((a >> (bits - count)) & 1);
        if (((r & sign) != 0) != cf) f |= F_OF;
    } else if (kind == 1) { /* shr */
        cf = (int)((a >> (count - 1)) & 1);
        if (a & sign) f |= F_OF;
    } else { /* sar: a sign-extended */
        cf = (int)(((int64_t)a >> (count - 1)) & 1);
    }
    if (cf) f |= F_CF;
    return rc_szp(f, r, size);
}

/* Vector operands (the interpreter's vread/vwrite): memory loads and stores with x86 ordering;
 * a register destination gets `bytes`, VEX forms zeros above them. */
static inline BbVec rc_vld_plain(uint64_t address, int size) {
    BbVec v;
    memset(&v, 0, sizeof(v));
    memcpy(v.b, (const void *)address, (size_t)size);
    return v;
}
static inline void rc_vst_plain(uint64_t address, int size, BbVec v) {
    memcpy((void *)address, v.b, (size_t)size);
}
static inline BbVec rc_vld_ro(uint64_t address, int size) { return rc_vld_plain(address, size); }
static inline BbVec rc_vld(uint64_t address, int size) {
    BbVec v;
    memset(&v, 0, sizeof(v));
    if (size == 4) { v.d[0] = (uint32_t)rc_ld_tso(address, 4); return v; }
    if (size == 8) { v.q[0] = rc_ld_tso(address, 8); return v; }
    memcpy(v.b, (const void *)address, (size_t)size);
    bb_fence_load();
    return v;
}
static inline void rc_vst(uint64_t address, int size, BbVec v) {
    if (size == 4) { rc_st_tso(address, 4, v.d[0]); return; }
    if (size == 8) { rc_st_tso(address, 8, v.q[0]); return; }
#if defined(__aarch64__)
    if (size == 16) {
        if (__builtin_expect(!(address & 7), 1)) {
            __atomic_store_n((uint64_t *)(uintptr_t)address, v.q[0], __ATOMIC_RELEASE);
            __atomic_store_n((uint64_t *)(uintptr_t)(address + 8), v.q[1], __ATOMIC_RELEASE);
            return;
        }
        rc_v16_st_unaligned(address, v.q[0], v.q[1]);
        return;
    }
#endif
    bb_fence_store();
    memcpy((void *)(uintptr_t)address, v.b, (size_t)size);
}
/* Store-store ordered vector store (dmb ishst on arm64): valid only when strictly preceded in
 * straight-line code by a full store barrier (dmb ish) with no intervening shared loads. */
static inline void rc_vst_st(uint64_t address, int size, BbVec v) {
    if (size == 4) { rc_st_tso(address, 4, v.d[0]); return; }
    if (size == 8) { rc_st_tso(address, 8, v.q[0]); return; }
    rc_fence_stst();
    memcpy((void *)(uintptr_t)address, v.b, (size_t)size);
}

/* Native 128-bit vector representation and value-returning helpers for functions with zero
 * 256-bit YMM ops and zero non-VEX SSE ops. Upper 128 bits in BbVec are zeroed only when
 * spilling a dirty xv[k] back to c->v[k]. */
typedef uint8_t  rc_v16u8 __attribute__((ext_vector_type(16)));
typedef int8_t   rc_v16i8 __attribute__((ext_vector_type(16)));
typedef uint16_t rc_v8u16 __attribute__((ext_vector_type(8)));
typedef int16_t  rc_v8i16 __attribute__((ext_vector_type(8)));
typedef uint32_t rc_v4u   __attribute__((ext_vector_type(4)));
typedef int32_t  rc_v4i   __attribute__((ext_vector_type(4)));
typedef float    rc_v4f   __attribute__((ext_vector_type(4)));
typedef double   rc_v2d   __attribute__((ext_vector_type(2)));
typedef uint64_t rc_v2u64 __attribute__((ext_vector_type(2)));
typedef int64_t  rc_v2i64 __attribute__((ext_vector_type(2)));

static inline rc_v4f rc_v16_as_f(rc_v4u v) { rc_v4f r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_f(rc_v4f v) { rc_v4u r; memcpy(&r, &v, 16); return r; }
static inline rc_v2d rc_v16_as_d(rc_v4u v) { rc_v2d r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_d(rc_v2d v) { rc_v4u r; memcpy(&r, &v, 16); return r; }
static inline rc_v2u64 rc_v16_as_u64(rc_v4u v) { rc_v2u64 r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_u64(rc_v2u64 v) { rc_v4u r; memcpy(&r, &v, 16); return r; }
static inline rc_v2i64 rc_v16_as_i64(rc_v4u v) { rc_v2i64 r; memcpy(&r, &v, 16); return r; }
static inline rc_v4i rc_v16_as_i32(rc_v4u v) { rc_v4i r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_i32(rc_v4i v) { rc_v4u r; memcpy(&r, &v, 16); return r; }
static inline rc_v8u16 rc_v16_as_u16(rc_v4u v) { rc_v8u16 r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_u16(rc_v8u16 v) { rc_v4u r; memcpy(&r, &v, 16); return r; }
static inline rc_v8i16 rc_v16_as_i16(rc_v4u v) { rc_v8i16 r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_i16(rc_v8i16 v) { rc_v4u r; memcpy(&r, &v, 16); return r; }
static inline rc_v16u8 rc_v16_as_u8(rc_v4u v) { rc_v16u8 r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_u8(rc_v16u8 v) { rc_v4u r; memcpy(&r, &v, 16); return r; }
static inline rc_v16i8 rc_v16_as_i8(rc_v4u v) { rc_v16i8 r; memcpy(&r, &v, 16); return r; }
static inline rc_v4u rc_v16_from_i8(rc_v16i8 v) { rc_v4u r; memcpy(&r, &v, 16); return r; }

static inline rc_v4u rc_v16_zero(void) { return (rc_v4u){0, 0, 0, 0}; }
static inline rc_v4u rc_v16_unpack(const BbVec *src) {
    rc_v4u v;
    memcpy(&v, src->b, 16);
    return v;
}
static inline rc_v4u rc_v16_unpack_hi(const BbVec *src) {
    rc_v4u v;
    memcpy(&v, src->b + 16, 16);
    return v;
}
static inline void rc_v16_pack_zero(BbVec *dst, rc_v4u v) {
    memcpy(dst->b, &v, 16);
    dst->q[2] = 0;
    dst->q[3] = 0;
}
static inline void rc_v16_pack_lohi(BbVec *dst, rc_v4u lo, rc_v4u hi) {
    memcpy(dst->b, &lo, 16);
    memcpy(dst->b + 16, &hi, 16);
}
static inline void rc_v32_ld_plain_into(uint64_t address, rc_v4u *lo, rc_v4u *hi) {
    memcpy(lo, (const void *)(uintptr_t)address, 16);
    memcpy(hi, (const void *)(uintptr_t)(address + 16), 16);
}
static inline void rc_v32_ld_ro_into(uint64_t address, rc_v4u *lo, rc_v4u *hi) {
    rc_v32_ld_plain_into(address, lo, hi);
}
static inline void rc_v32_ld_ro_const_into(uint64_t address, rc_v4u *lo, rc_v4u *hi) {
#if defined(__aarch64__)
    rc_v4u a, b;
    __asm__("ldp %q0, %q1, [%2]" : "=w"(a), "=w"(b) : "r"(address));
    *lo = a;
    *hi = b;
#else
    rc_v32_ld_plain_into(address, lo, hi);
#endif
}
static inline void rc_v32_ld_into(uint64_t address, rc_v4u *lo, rc_v4u *hi) {
    rc_v4u a, b;
    memcpy(&a, (const void *)(uintptr_t)address, 16);
    memcpy(&b, (const void *)(uintptr_t)(address + 16), 16);
    bb_fence_load();
    *lo = a;
    *hi = b;
}
static inline void rc_v32_st_plain(uint64_t address, rc_v4u lo, rc_v4u hi) {
    memcpy((void *)(uintptr_t)address, &lo, 16);
    memcpy((void *)(uintptr_t)(address + 16), &hi, 16);
}
static inline void rc_v32_st(uint64_t address, rc_v4u lo, rc_v4u hi) {
    bb_fence_store();
    memcpy((void *)(uintptr_t)address, &lo, 16);
    memcpy((void *)(uintptr_t)(address + 16), &hi, 16);
}
static inline void rc_v32_st_st(uint64_t address, rc_v4u lo, rc_v4u hi) {
    rc_fence_stst();
    memcpy((void *)(uintptr_t)address, &lo, 16);
    memcpy((void *)(uintptr_t)(address + 16), &hi, 16);
}
static inline rc_v4u rc_v16_blendps(rc_v4u a, rc_v4u b, int imm) {
    return (rc_v4u){(imm & 1) ? b[0] : a[0], (imm & 2) ? b[1] : a[1],
                    (imm & 4) ? b[2] : a[2], (imm & 8) ? b[3] : a[3]};
}
static inline rc_v4u rc_v16_blendpd(rc_v4u a, rc_v4u b, int imm) {
    const rc_v2u64 aq = rc_v16_as_u64(a), bq = rc_v16_as_u64(b);
    return rc_v16_from_u64((rc_v2u64){(imm & 1) ? bq[0] : aq[0], (imm & 2) ? bq[1] : aq[1]});
}
static inline BbVec rc_v16_to_vec(rc_v4u v) {
    BbVec r;
    memset(&r, 0, sizeof(r));
    memcpy(r.b, &v, 16);
    return r;
}
static inline rc_v4u rc_v16_from_vec(BbVec v) {
    return rc_v16_unpack(&v);
}
static inline rc_v4u rc_v16_gpr(uint64_t value) {
    return rc_v16_from_u64((rc_v2u64){value, 0});
}
static inline rc_v4u rc_v16_ld_plain(uint64_t address, int size) {
    if (size == 4) { uint32_t x; memcpy(&x, (const void *)(uintptr_t)address, 4); return (rc_v4u){x, 0, 0, 0}; }
    if (size == 8) { uint64_t x; memcpy(&x, (const void *)(uintptr_t)address, 8); return rc_v16_from_u64((rc_v2u64){x, 0}); }
    rc_v4u v; memcpy(&v, (const void *)(uintptr_t)address, 16); return v;
}
static inline rc_v4u rc_v16_ld_ro(uint64_t address, int size) { return rc_v16_ld_plain(address, size); }
static inline rc_v4u rc_v16_ld_ro_const(uint64_t address, int size) {
#if defined(__aarch64__)
    rc_v4u v;
    if (size == 4) { __asm__("ldr %s0, [%1]" : "=w"(v) : "r"(address)); return v; }
    if (size == 8) { __asm__("ldr %d0, [%1]" : "=w"(v) : "r"(address)); return v; }
    __asm__("ldr %q0, [%1]" : "=w"(v) : "r"(address));
    return v;
#else
    return rc_v16_ld_ro(address, size);
#endif
}
static inline rc_v4u rc_v16_ld_live(uint64_t address, int size) {
    if (size == 4) return (rc_v4u){*(const volatile rc_u32_u *)(uintptr_t)address, 0, 0, 0};
    if (size == 8) return rc_v16_from_u64((rc_v2u64){*(const volatile rc_u64_u *)(uintptr_t)address, 0});
    rc_v4u v; memcpy(&v, (const void *)(uintptr_t)address, 16); return v;
}
static __attribute__((noinline, cold, unused)) RC_PRESERVE_ALL rc_v4u rc_v16_ld_unaligned(uint64_t address) {
    rc_v4u v;
    memcpy(&v, (const void *)(uintptr_t)address, 16);
#if defined(__aarch64__)
    bb_fence_load();
#endif
    return v;
}
static inline rc_v4u rc_v16_ld(uint64_t address, int size) {
    if (size == 4) return (rc_v4u){(uint32_t)rc_ld_tso(address, 4), 0, 0, 0};
    if (size == 8) return rc_v16_from_u64((rc_v2u64){rc_ld_tso(address, 8), 0});
#if defined(__aarch64__)
    if (__builtin_expect(!(address & 7), 1)) {
        const uint64_t lo = __atomic_load_n((const uint64_t *)(uintptr_t)address, __ATOMIC_ACQUIRE);
        const uint64_t hi = __atomic_load_n((const uint64_t *)(uintptr_t)(address + 8), __ATOMIC_ACQUIRE);
        return rc_v16_from_u64((rc_v2u64){lo, hi});
    }
    return rc_v16_ld_unaligned(address);
#else
    rc_v4u v; memcpy(&v, (const void *)(uintptr_t)address, 16); bb_fence_load(); return v;
#endif
}
static inline void rc_v16_st_plain(uint64_t address, int size, rc_v4u v) {
    if (size == 4) { uint32_t x = v[0]; memcpy((void *)(uintptr_t)address, &x, 4); return; }
    if (size == 8) { uint64_t x = rc_v16_as_u64(v)[0]; memcpy((void *)(uintptr_t)address, &x, 8); return; }
    memcpy((void *)(uintptr_t)address, &v, 16);
}
static inline void rc_v16_st(uint64_t address, int size, rc_v4u v) {
    if (size == 4) { rc_st_tso(address, 4, v[0]); return; }
    if (size == 8) { rc_st_tso(address, 8, rc_v16_as_u64(v)[0]); return; }
#if defined(__aarch64__)
    if (__builtin_expect(!(address & 7), 1)) {
        const rc_v2u64 q = rc_v16_as_u64(v);
        __atomic_store_n((uint64_t *)(uintptr_t)address, q[0], __ATOMIC_RELEASE);
        __atomic_store_n((uint64_t *)(uintptr_t)(address + 8), q[1], __ATOMIC_RELEASE);
        return;
    }
    {
        const rc_v2u64 q = rc_v16_as_u64(v);
        rc_v16_st_unaligned(address, q[0], q[1]);
        return;
    }
#else
    bb_fence_store();
    memcpy((void *)(uintptr_t)address, &v, 16);
#endif
}
static inline void rc_v16_st_st(uint64_t address, int size, rc_v4u v) {
    if (size == 4) { rc_st_tso(address, 4, v[0]); return; }
    if (size == 8) { rc_st_tso(address, 8, rc_v16_as_u64(v)[0]); return; }
    rc_fence_stst();
    memcpy((void *)(uintptr_t)address, &v, 16);
}

static inline rc_v4u rc_v16_addps(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    rc_v4u r;
    __asm__("fadd %0.4s, %1.4s, %2.4s" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    return rc_v16_from_f(rc_v16_as_f(a) + rc_v16_as_f(b));
#endif
}
static inline rc_v4u rc_v16_subps(rc_v4u a, rc_v4u b) { return rc_v16_from_f(rc_v16_as_f(a) - rc_v16_as_f(b)); }
static inline rc_v4u rc_v16_mulps(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    rc_v4u r;
    __asm__("fmul %0.4s, %1.4s, %2.4s" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    return rc_v16_from_f(rc_v16_as_f(a) * rc_v16_as_f(b));
#endif
}
static inline rc_v4u rc_v16_divps(rc_v4u a, rc_v4u b) { return rc_v16_from_f(rc_v16_as_f(a) / rc_v16_as_f(b)); }
static inline rc_v4u rc_v16_minps(rc_v4u a, rc_v4u b) {
    const rc_v4f af = rc_v16_as_f(a), bf = rc_v16_as_f(b);
#if defined(__aarch64__)
    const float32x4_t av = (float32x4_t)af, bv = (float32x4_t)bf;
    return (rc_v4u)vbslq_f32(vcltq_f32(av, bv), av, bv);
#else
    return rc_v16_from_f((rc_v4f){af[0] < bf[0] ? af[0] : bf[0], af[1] < bf[1] ? af[1] : bf[1],
                                  af[2] < bf[2] ? af[2] : bf[2], af[3] < bf[3] ? af[3] : bf[3]});
#endif
}
static inline rc_v4u rc_v16_maxps(rc_v4u a, rc_v4u b) {
    const rc_v4f af = rc_v16_as_f(a), bf = rc_v16_as_f(b);
#if defined(__aarch64__)
    const float32x4_t av = (float32x4_t)af, bv = (float32x4_t)bf;
    return (rc_v4u)vbslq_f32(vcgtq_f32(av, bv), av, bv);
#else
    return rc_v16_from_f((rc_v4f){af[0] > bf[0] ? af[0] : bf[0], af[1] > bf[1] ? af[1] : bf[1],
                                  af[2] > bf[2] ? af[2] : bf[2], af[3] > bf[3] ? af[3] : bf[3]});
#endif
}
static inline rc_v4u rc_v16_addpd(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    rc_v4u r;
    __asm__("fadd %0.2d, %1.2d, %2.2d" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    return rc_v16_from_d(rc_v16_as_d(a) + rc_v16_as_d(b));
#endif
}
static inline rc_v4u rc_v16_subpd(rc_v4u a, rc_v4u b) { return rc_v16_from_d(rc_v16_as_d(a) - rc_v16_as_d(b)); }
static inline rc_v4u rc_v16_mulpd(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    rc_v4u r;
    __asm__("fmul %0.2d, %1.2d, %2.2d" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    return rc_v16_from_d(rc_v16_as_d(a) * rc_v16_as_d(b));
#endif
}
static inline rc_v4u rc_v16_divpd(rc_v4u a, rc_v4u b) { return rc_v16_from_d(rc_v16_as_d(a) / rc_v16_as_d(b)); }
static inline rc_v4u rc_v16_minpd(rc_v4u a, rc_v4u b) {
    const rc_v2d ad = rc_v16_as_d(a), bd = rc_v16_as_d(b);
#if defined(__aarch64__)
    const float64x2_t av = (float64x2_t)ad, bv = (float64x2_t)bd;
    return (rc_v4u)vbslq_f64(vcltq_f64(av, bv), av, bv);
#else
    return rc_v16_from_d((rc_v2d){ad[0] < bd[0] ? ad[0] : bd[0], ad[1] < bd[1] ? ad[1] : bd[1]});
#endif
}
static inline rc_v4u rc_v16_maxpd(rc_v4u a, rc_v4u b) {
    const rc_v2d ad = rc_v16_as_d(a), bd = rc_v16_as_d(b);
#if defined(__aarch64__)
    const float64x2_t av = (float64x2_t)ad, bv = (float64x2_t)bd;
    return (rc_v4u)vbslq_f64(vcgtq_f64(av, bv), av, bv);
#else
    return rc_v16_from_d((rc_v2d){ad[0] > bd[0] ? ad[0] : bd[0], ad[1] > bd[1] ? ad[1] : bd[1]});
#endif
}
static inline rc_v4u rc_v16_addss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); r[0] += rc_v16_as_f(b)[0]; return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_subss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); r[0] -= rc_v16_as_f(b)[0]; return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_mulss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); r[0] *= rc_v16_as_f(b)[0]; return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_divss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); r[0] /= rc_v16_as_f(b)[0]; return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_minss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); const float y = rc_v16_as_f(b)[0]; r[0] = r[0] < y ? r[0] : y; return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_maxss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); const float y = rc_v16_as_f(b)[0]; r[0] = r[0] > y ? r[0] : y; return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_addsd(rc_v4u a, rc_v4u b) { rc_v2d r = rc_v16_as_d(a); r[0] += rc_v16_as_d(b)[0]; return rc_v16_from_d(r); }
static inline rc_v4u rc_v16_subsd(rc_v4u a, rc_v4u b) { rc_v2d r = rc_v16_as_d(a); r[0] -= rc_v16_as_d(b)[0]; return rc_v16_from_d(r); }
static inline rc_v4u rc_v16_mulsd(rc_v4u a, rc_v4u b) { rc_v2d r = rc_v16_as_d(a); r[0] *= rc_v16_as_d(b)[0]; return rc_v16_from_d(r); }
static inline rc_v4u rc_v16_divsd(rc_v4u a, rc_v4u b) { rc_v2d r = rc_v16_as_d(a); r[0] /= rc_v16_as_d(b)[0]; return rc_v16_from_d(r); }
static inline rc_v4u rc_v16_minsd(rc_v4u a, rc_v4u b) { rc_v2d r = rc_v16_as_d(a); const double y = rc_v16_as_d(b)[0]; r[0] = r[0] < y ? r[0] : y; return rc_v16_from_d(r); }
static inline rc_v4u rc_v16_maxsd(rc_v4u a, rc_v4u b) { rc_v2d r = rc_v16_as_d(a); const double y = rc_v16_as_d(b)[0]; r[0] = r[0] > y ? r[0] : y; return rc_v16_from_d(r); }

static inline rc_v4u rc_v16_and(rc_v4u a, rc_v4u b) { return a & b; }
static inline rc_v4u rc_v16_andn(rc_v4u a, rc_v4u b) { return (~a) & b; }
static inline rc_v4u rc_v16_or(rc_v4u a, rc_v4u b) { return a | b; }
static inline rc_v4u rc_v16_xor(rc_v4u a, rc_v4u b) { return a ^ b; }

static inline rc_v4u rc_v16_movss_rr(rc_v4u a, rc_v4u b) { return (rc_v4u){b[0], a[1], a[2], a[3]}; }
static inline rc_v4u rc_v16_movsd_rr(rc_v4u a, rc_v4u b) {
    return rc_v16_from_u64((rc_v2u64){rc_v16_as_u64(b)[0], rc_v16_as_u64(a)[1]});
}
static inline rc_v4u rc_v16_movshdup(rc_v4u a) { return (rc_v4u){a[1], a[1], a[3], a[3]}; }
static inline rc_v4u rc_v16_movsldup(rc_v4u a) { return (rc_v4u){a[0], a[0], a[2], a[2]}; }
static inline rc_v4u rc_v16_movddup(rc_v4u a) { const uint64_t q = rc_v16_as_u64(a)[0]; return rc_v16_from_u64((rc_v2u64){q, q}); }
static inline rc_v4u rc_v16_bcast_d(rc_v4u a) { const uint32_t d = a[0]; return (rc_v4u){d, d, d, d}; }
static inline rc_v4u rc_v16_bcast_q(rc_v4u a) { const uint64_t q = rc_v16_as_u64(a)[0]; return rc_v16_from_u64((rc_v2u64){q, q}); }
static inline rc_v4u rc_v16_bcast_w(rc_v4u a) { const uint16_t w = rc_v16_as_u16(a)[0]; return rc_v16_from_u16((rc_v8u16){w, w, w, w, w, w, w, w}); }
static inline rc_v4u rc_v16_bcast_b(rc_v4u a) { const uint8_t b = rc_v16_as_u8(a)[0]; return rc_v16_from_u8((rc_v16u8){b, b, b, b, b, b, b, b, b, b, b, b, b, b, b, b}); }
static inline rc_v4u rc_v16_shufps(rc_v4u a, rc_v4u b, int imm) {
    return (rc_v4u){a[imm & 3], a[(imm >> 2) & 3], b[(imm >> 4) & 3], b[(imm >> 6) & 3]};
}
static inline rc_v4u rc_v16_pshufd(rc_v4u a, int imm) {
    return (rc_v4u){a[imm & 3], a[(imm >> 2) & 3], a[(imm >> 4) & 3], a[(imm >> 6) & 3]};
}
static inline rc_v4u rc_v16_pshufb(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    return (rc_v4u)vqtbl1q_u8((uint8x16_t)a, vandq_u8((uint8x16_t)b, vdupq_n_u8(0x8f)));
#else
    const rc_v16u8 ab = rc_v16_as_u8(a), bb = rc_v16_as_u8(b);
    rc_v16u8 r;
    for (int i = 0; i < 16; ++i) r[i] = (bb[i] & 0x80) ? 0 : ab[bb[i] & 15];
    return rc_v16_from_u8(r);
#endif
}
static inline rc_v4u rc_v16_palignr(rc_v4u a, rc_v4u b, int imm) {
    const unsigned n = (unsigned)imm & 0xffu;
    if (n == 0) return b;
    if (n == 16) return a;
    if (n >= 32) return rc_v16_zero();
#if defined(__aarch64__)
    const uint8x16_t lo = (uint8x16_t)b, hi = (uint8x16_t)a, z = vdupq_n_u8(0);
    switch (n) {
    case 1: return (rc_v4u)vextq_u8(lo, hi, 1);
    case 2: return (rc_v4u)vextq_u8(lo, hi, 2);
    case 3: return (rc_v4u)vextq_u8(lo, hi, 3);
    case 4: return (rc_v4u)vextq_u8(lo, hi, 4);
    case 5: return (rc_v4u)vextq_u8(lo, hi, 5);
    case 6: return (rc_v4u)vextq_u8(lo, hi, 6);
    case 7: return (rc_v4u)vextq_u8(lo, hi, 7);
    case 8: return (rc_v4u)vextq_u8(lo, hi, 8);
    case 9: return (rc_v4u)vextq_u8(lo, hi, 9);
    case 10: return (rc_v4u)vextq_u8(lo, hi, 10);
    case 11: return (rc_v4u)vextq_u8(lo, hi, 11);
    case 12: return (rc_v4u)vextq_u8(lo, hi, 12);
    case 13: return (rc_v4u)vextq_u8(lo, hi, 13);
    case 14: return (rc_v4u)vextq_u8(lo, hi, 14);
    case 15: return (rc_v4u)vextq_u8(lo, hi, 15);
    case 17: return (rc_v4u)vextq_u8(hi, z, 1);
    case 18: return (rc_v4u)vextq_u8(hi, z, 2);
    case 19: return (rc_v4u)vextq_u8(hi, z, 3);
    case 20: return (rc_v4u)vextq_u8(hi, z, 4);
    case 21: return (rc_v4u)vextq_u8(hi, z, 5);
    case 22: return (rc_v4u)vextq_u8(hi, z, 6);
    case 23: return (rc_v4u)vextq_u8(hi, z, 7);
    case 24: return (rc_v4u)vextq_u8(hi, z, 8);
    case 25: return (rc_v4u)vextq_u8(hi, z, 9);
    case 26: return (rc_v4u)vextq_u8(hi, z, 10);
    case 27: return (rc_v4u)vextq_u8(hi, z, 11);
    case 28: return (rc_v4u)vextq_u8(hi, z, 12);
    case 29: return (rc_v4u)vextq_u8(hi, z, 13);
    case 30: return (rc_v4u)vextq_u8(hi, z, 14);
    case 31: return (rc_v4u)vextq_u8(hi, z, 15);
    default: return rc_v16_zero();
    }
#else
    const rc_v16u8 ab = rc_v16_as_u8(a), bb = rc_v16_as_u8(b);
    uint8_t cat[32];
    memcpy(cat, &bb, 16);
    memcpy(cat + 16, &ab, 16);
    rc_v16u8 r;
    for (unsigned i = 0; i < 16; ++i) r[i] = (i + n < 32) ? cat[i + n] : 0;
    return rc_v16_from_u8(r);
#endif
}
static inline rc_v4u rc_v16_psrld_imm(rc_v4u a, int imm) {
    const unsigned n = (unsigned)imm & 0xffu;
    if (n == 0) return a;
    if (n >= 32) return rc_v16_zero();
    return a >> (rc_v4u){n, n, n, n};
}
static inline rc_v4u rc_v16_pslld_imm(rc_v4u a, int imm) {
    const unsigned n = (unsigned)imm & 0xffu;
    if (n == 0) return a;
    if (n >= 32) return rc_v16_zero();
    return a << (rc_v4u){n, n, n, n};
}
static inline rc_v4u rc_v16_psrad_imm(rc_v4u a, int imm) {
    const unsigned n = (unsigned)imm & 0xffu;
    if (n == 0) return a;
    const int32_t s = (int32_t)(n > 31 ? 31 : n);
    return rc_v16_from_i32(rc_v16_as_i32(a) >> (rc_v4i){s, s, s, s});
}
static inline rc_v4u rc_v16_pslldq_imm(rc_v4u a, int imm) {
    const unsigned n = (unsigned)imm & 0xffu;
    if (n == 0) return a;
    if (n >= 16) return rc_v16_zero();
#if defined(__aarch64__)
    const uint8x16_t v = (uint8x16_t)a, z = vdupq_n_u8(0);
    switch (n) {
    case 1: return (rc_v4u)vextq_u8(z, v, 15);
    case 2: return (rc_v4u)vextq_u8(z, v, 14);
    case 3: return (rc_v4u)vextq_u8(z, v, 13);
    case 4: return (rc_v4u)vextq_u8(z, v, 12);
    case 5: return (rc_v4u)vextq_u8(z, v, 11);
    case 6: return (rc_v4u)vextq_u8(z, v, 10);
    case 7: return (rc_v4u)vextq_u8(z, v, 9);
    case 8: return (rc_v4u)vextq_u8(z, v, 8);
    case 9: return (rc_v4u)vextq_u8(z, v, 7);
    case 10: return (rc_v4u)vextq_u8(z, v, 6);
    case 11: return (rc_v4u)vextq_u8(z, v, 5);
    case 12: return (rc_v4u)vextq_u8(z, v, 4);
    case 13: return (rc_v4u)vextq_u8(z, v, 3);
    case 14: return (rc_v4u)vextq_u8(z, v, 2);
    case 15: return (rc_v4u)vextq_u8(z, v, 1);
    default: return rc_v16_zero();
    }
#else
    const rc_v16u8 ab = rc_v16_as_u8(a);
    rc_v16u8 r;
    for (unsigned i = 0; i < 16; ++i) r[i] = (i >= n) ? ab[i - n] : 0;
    return rc_v16_from_u8(r);
#endif
}
static inline rc_v4u rc_v16_psrldq_imm(rc_v4u a, int imm) {
    const unsigned n = (unsigned)imm & 0xffu;
    if (n == 0) return a;
    if (n >= 16) return rc_v16_zero();
#if defined(__aarch64__)
    const uint8x16_t v = (uint8x16_t)a, z = vdupq_n_u8(0);
    switch (n) {
    case 1: return (rc_v4u)vextq_u8(v, z, 1);
    case 2: return (rc_v4u)vextq_u8(v, z, 2);
    case 3: return (rc_v4u)vextq_u8(v, z, 3);
    case 4: return (rc_v4u)vextq_u8(v, z, 4);
    case 5: return (rc_v4u)vextq_u8(v, z, 5);
    case 6: return (rc_v4u)vextq_u8(v, z, 6);
    case 7: return (rc_v4u)vextq_u8(v, z, 7);
    case 8: return (rc_v4u)vextq_u8(v, z, 8);
    case 9: return (rc_v4u)vextq_u8(v, z, 9);
    case 10: return (rc_v4u)vextq_u8(v, z, 10);
    case 11: return (rc_v4u)vextq_u8(v, z, 11);
    case 12: return (rc_v4u)vextq_u8(v, z, 12);
    case 13: return (rc_v4u)vextq_u8(v, z, 13);
    case 14: return (rc_v4u)vextq_u8(v, z, 14);
    case 15: return (rc_v4u)vextq_u8(v, z, 15);
    default: return rc_v16_zero();
    }
#else
    const rc_v16u8 ab = rc_v16_as_u8(a);
    rc_v16u8 r;
    for (unsigned i = 0; i < 16; ++i) r[i] = (i + n < 16) ? ab[i + n] : 0;
    return rc_v16_from_u8(r);
#endif
}
static inline rc_v4u rc_v16_cvtdq2ps(rc_v4u a) {
#if defined(__aarch64__)
    return (rc_v4u)vcvtq_f32_s32((int32x4_t)a);
#else
    const rc_v4i x = rc_v16_as_i32(a);
    return rc_v16_from_f((rc_v4f){(float)x[0], (float)x[1], (float)x[2], (float)x[3]});
#endif
}
static inline rc_v4u rc_v16_cvttps2dq(rc_v4u a) {
#if defined(__aarch64__)
    const float32x4_t af = (float32x4_t)a;
    const uint32x4_t ok = vandq_u32(vcgeq_f32(af, vdupq_n_f32(-2147483648.0f)),
                                    vcltq_f32(af, vdupq_n_f32(2147483648.0f)));
    return (rc_v4u)vbslq_s32(ok, vcvtq_s32_f32(af), vdupq_n_s32(INT32_MIN));
#else
    const rc_v4f af = rc_v16_as_f(a);
    rc_v4i r;
    for (int i = 0; i < 4; ++i) {
        const float x = af[i];
        r[i] = (x >= -2147483648.0f && x < 2147483648.0f) ? (int32_t)x : INT32_MIN;
    }
    return rc_v16_from_i32(r);
#endif
}
static inline rc_v4u rc_v16_insertps(rc_v4u dst, rc_v4u src, int imm8, int is_mem) {
    const int src_sel = is_mem ? 0 : ((imm8 >> 6) & 3);
    const int dst_sel = (imm8 >> 4) & 3;
    rc_v4u r = dst;
    r[dst_sel] = src[src_sel];
    if (imm8 & 1) r[0] = 0;
    if (imm8 & 2) r[1] = 0;
    if (imm8 & 4) r[2] = 0;
    if (imm8 & 8) r[3] = 0;
    return r;
}
static inline rc_v4u rc_v16_shufpd(rc_v4u a, rc_v4u b, int imm) {
    const rc_v2u64 aq = rc_v16_as_u64(a), bq = rc_v16_as_u64(b);
    return rc_v16_from_u64((rc_v2u64){aq[imm & 1], bq[(imm >> 1) & 1]});
}
static inline rc_v4u rc_v16_unpcklps(rc_v4u a, rc_v4u b) { return (rc_v4u){a[0], b[0], a[1], b[1]}; }
static inline rc_v4u rc_v16_unpckhps(rc_v4u a, rc_v4u b) { return (rc_v4u){a[2], b[2], a[3], b[3]}; }
static inline rc_v4u rc_v16_unpcklpd(rc_v4u a, rc_v4u b) { return rc_v16_from_u64((rc_v2u64){rc_v16_as_u64(a)[0], rc_v16_as_u64(b)[0]}); }
static inline rc_v4u rc_v16_unpckhpd(rc_v4u a, rc_v4u b) { return rc_v16_from_u64((rc_v2u64){rc_v16_as_u64(a)[1], rc_v16_as_u64(b)[1]}); }
static inline rc_v4u rc_v16_movlhps(rc_v4u a, rc_v4u b) { return rc_v16_from_u64((rc_v2u64){rc_v16_as_u64(a)[0], rc_v16_as_u64(b)[0]}); }
static inline rc_v4u rc_v16_movhlps(rc_v4u a, rc_v4u b) { return rc_v16_from_u64((rc_v2u64){rc_v16_as_u64(b)[1], rc_v16_as_u64(a)[1]}); }

static inline rc_v4u rc_v16_blendvps(rc_v4u a, rc_v4u b, rc_v4u mk) {
#if defined(__aarch64__)
    const uint32x4_t m = (uint32x4_t)vshrq_n_s32((int32x4_t)mk, 31);
    return (rc_v4u)vbslq_u32(m, (uint32x4_t)b, (uint32x4_t)a);
#else
    return (rc_v4u){(mk[0] >> 31) ? b[0] : a[0], (mk[1] >> 31) ? b[1] : a[1],
                    (mk[2] >> 31) ? b[2] : a[2], (mk[3] >> 31) ? b[3] : a[3]};
#endif
}
static inline rc_v4u rc_v16_blendvpd(rc_v4u a, rc_v4u b, rc_v4u mk) {
#if defined(__aarch64__)
    const uint64x2_t m = (uint64x2_t)vshrq_n_s64((int64x2_t)mk, 63);
    return (rc_v4u)vbslq_u64(m, (uint64x2_t)b, (uint64x2_t)a);
#else
    const rc_v2u64 aq = rc_v16_as_u64(a), bq = rc_v16_as_u64(b), mq = rc_v16_as_u64(mk);
    return rc_v16_from_u64((rc_v2u64){(mq[0] >> 63) ? bq[0] : aq[0], (mq[1] >> 63) ? bq[1] : aq[1]});
#endif
}
static inline rc_v4u rc_v16_pblendvb(rc_v4u a, rc_v4u b, rc_v4u mk) {
#if defined(__aarch64__)
    const uint8x16_t m = (uint8x16_t)vshrq_n_s8((int8x16_t)mk, 7);
    return (rc_v4u)vbslq_u8(m, (uint8x16_t)b, (uint8x16_t)a);
#else
    const rc_v16u8 ab = rc_v16_as_u8(a), bb = rc_v16_as_u8(b), mb = rc_v16_as_u8(mk);
    rc_v16u8 r;
    for (int i = 0; i < 16; ++i) r[i] = (mb[i] & 0x80) ? bb[i] : ab[i];
    return rc_v16_from_u8(r);
#endif
}

static inline uint32_t rc_v16_movmskps(rc_v4u v) {
#if defined(__aarch64__)
    const uint32x4_t s = vshrq_n_u32((uint32x4_t)v, 31);
    const uint32x4_t m = {1u, 2u, 4u, 8u};
    return vaddvq_u32(s * m);
#else
    return (v[0] >> 31) | ((v[1] >> 31) << 1) | ((v[2] >> 31) << 2) | ((v[3] >> 31) << 3);
#endif
}
static inline uint32_t rc_v16_movmskpd(rc_v4u v) {
    const rc_v2u64 q = rc_v16_as_u64(v);
    return (uint32_t)((q[0] >> 63) | ((q[1] >> 63) << 1));
}
static inline uint32_t rc_v16_pmovmskb(rc_v4u v) {
#if defined(__aarch64__)
    static const uint8_t sh[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x16_t b = vshrq_n_u8((uint8x16_t)v, 7) & vld1q_u8(sh);
    return (uint32_t)vaddv_u8(vget_low_u8(b)) | ((uint32_t)vaddv_u8(vget_high_u8(b)) << 8);
#else
    const rc_v16u8 b = rc_v16_as_u8(v);
    uint32_t m = 0;
    for (int i = 0; i < 16; ++i) m |= (uint32_t)(b[i] >> 7) << i;
    return m;
#endif
}

/* Clang vector comparisons yield an all-ones or all-zero lane. */
#define RC_INT_MINMAX(suffix, type) \
    static inline rc_v4u rc_v16_pmin##suffix(rc_v4u a, rc_v4u b) { \
        return (rc_v4u)__builtin_elementwise_min((type)a, (type)b); \
    } \
    static inline rc_v4u rc_v16_pmax##suffix(rc_v4u a, rc_v4u b) { \
        return (rc_v4u)__builtin_elementwise_max((type)a, (type)b); \
    }
RC_INT_MINMAX(sb, rc_v16i8)
RC_INT_MINMAX(ub, rc_v16u8)
RC_INT_MINMAX(sw, rc_v8i16)
RC_INT_MINMAX(uw, rc_v8u16)
RC_INT_MINMAX(sd, rc_v4i)
RC_INT_MINMAX(ud, rc_v4u)
RC_INT_MINMAX(sq, rc_v2i64)
RC_INT_MINMAX(uq, rc_v2u64)
#undef RC_INT_MINMAX

static inline rc_v4u rc_v16_pcmpgtb(rc_v4u a, rc_v4u b) { return (rc_v4u)((rc_v16i8)a > (rc_v16i8)b); }
static inline rc_v4u rc_v16_pcmpgtw(rc_v4u a, rc_v4u b) { return (rc_v4u)((rc_v8i16)a > (rc_v8i16)b); }
static inline rc_v4u rc_v16_pcmpgtd(rc_v4u a, rc_v4u b) { return (rc_v4u)((rc_v4i)a > (rc_v4i)b); }
static inline rc_v4u rc_v16_pcmpgtq(rc_v4u a, rc_v4u b) { return (rc_v4u)((rc_v2i64)a > (rc_v2i64)b); }

#if defined(__aarch64__)
#define RC_ZIP(suffix, type, bits) \
    static inline rc_v4u rc_v16_punpckl##suffix(rc_v4u a, rc_v4u b) { \
        return (rc_v4u)vzip1q_u##bits((type)a, (type)b); \
    } \
    static inline rc_v4u rc_v16_punpckh##suffix(rc_v4u a, rc_v4u b) { \
        return (rc_v4u)vzip2q_u##bits((type)a, (type)b); \
    }
#else
#define RC_ZIP(suffix, type, bits) \
    static inline rc_v4u rc_v16_zip##suffix(rc_v4u a, rc_v4u b, int start) { \
        type x = (type)a, y = (type)b, z; \
        for (int i = 0; i < 64 / bits; ++i) { z[2*i] = x[start+i]; z[2*i+1] = y[start+i]; } \
        return (rc_v4u)z; \
    } \
    static inline rc_v4u rc_v16_punpckl##suffix(rc_v4u a, rc_v4u b) { return rc_v16_zip##suffix(a, b, 0); } \
    static inline rc_v4u rc_v16_punpckh##suffix(rc_v4u a, rc_v4u b) { return rc_v16_zip##suffix(a, b, 64 / bits); }
#endif
RC_ZIP(bw, rc_v16u8, 8)
RC_ZIP(wd, rc_v8u16, 16)
RC_ZIP(dq, rc_v4u, 32)
RC_ZIP(qdq, rc_v2u64, 64)
#undef RC_ZIP

static inline uint64_t rc_v16_test(uint64_t flags, rc_v4u a, rc_v4u b, uint64_t mask) {
    const rc_v2u64 x = rc_v16_as_u64(a & b), y = rc_v16_as_u64(~a & b);
    return (flags & ~(uint64_t)F_ARITH) | (((x[0] | x[1]) & mask) ? 0 : F_ZF) |
           (((y[0] | y[1]) & mask) ? 0 : F_CF);
}

static inline rc_v4u rc_v16_haddps(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    return (rc_v4u)vpaddq_f32((float32x4_t)a, (float32x4_t)b);
#else
    const rc_v4f x = rc_v16_as_f(a), y = rc_v16_as_f(b);
    return rc_v16_from_f((rc_v4f){x[0]+x[1], x[2]+x[3], y[0]+y[1], y[2]+y[3]});
#endif
}
static inline rc_v4u rc_v16_haddpd(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    return (rc_v4u)vpaddq_f64((float64x2_t)a, (float64x2_t)b);
#else
    const rc_v2d x = rc_v16_as_d(a), y = rc_v16_as_d(b);
    return rc_v16_from_d((rc_v2d){x[0]+x[1], y[0]+y[1]});
#endif
}
static inline rc_v4u rc_v16_hsubps(rc_v4u a, rc_v4u b) {
    return rc_v16_subps(__builtin_shufflevector(a, b, 0, 2, 4, 6),
                        __builtin_shufflevector(a, b, 1, 3, 5, 7));
}

static inline rc_v4u rc_v16_paddd(rc_v4u a, rc_v4u b) { return a + b; }
static inline rc_v4u rc_v16_psubd(rc_v4u a, rc_v4u b) { return a - b; }
static inline rc_v4u rc_v16_paddq(rc_v4u a, rc_v4u b) { return rc_v16_from_u64(rc_v16_as_u64(a) + rc_v16_as_u64(b)); }
static inline rc_v4u rc_v16_psubq(rc_v4u a, rc_v4u b) { return rc_v16_from_u64(rc_v16_as_u64(a) - rc_v16_as_u64(b)); }
static inline rc_v4u rc_v16_pcmpeqb(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    return (rc_v4u)vceqq_u8((uint8x16_t)a, (uint8x16_t)b);
#else
    const rc_v16u8 x = rc_v16_as_u8(a), y = rc_v16_as_u8(b);
    rc_v16u8 r; for (int i = 0; i < 16; ++i) r[i] = x[i] == y[i] ? 0xff : 0;
    return rc_v16_from_u8(r);
#endif
}
static inline rc_v4u rc_v16_pcmpeqd(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    return (rc_v4u)vceqq_u32((uint32x4_t)a, (uint32x4_t)b);
#else
    return (rc_v4u){a[0] == b[0] ? ~0u : 0, a[1] == b[1] ? ~0u : 0, a[2] == b[2] ? ~0u : 0, a[3] == b[3] ? ~0u : 0};
#endif
}
static inline rc_v4u rc_v16_pcmpeqq(rc_v4u a, rc_v4u b) {
#if defined(__aarch64__)
    return (rc_v4u)vceqq_u64((uint64x2_t)a, (uint64x2_t)b);
#else
    const rc_v2u64 x = rc_v16_as_u64(a), y = rc_v16_as_u64(b);
    return rc_v16_from_u64((rc_v2u64){x[0] == y[0] ? ~0ull : 0, x[1] == y[1] ? ~0ull : 0});
#endif
}
static inline rc_v4u rc_v16_sqrtps(rc_v4u a) {
#if defined(__aarch64__)
    return (rc_v4u)vsqrtq_f32((float32x4_t)a);
#else
    const rc_v4f x = rc_v16_as_f(a);
    return rc_v16_from_f((rc_v4f){__builtin_sqrtf(x[0]), __builtin_sqrtf(x[1]), __builtin_sqrtf(x[2]), __builtin_sqrtf(x[3])});
#endif
}
static inline rc_v4u rc_v16_sqrtpd(rc_v4u a) {
#if defined(__aarch64__)
    return (rc_v4u)vsqrtq_f64((float64x2_t)a);
#else
    const rc_v2d x = rc_v16_as_d(a);
    return rc_v16_from_d((rc_v2d){__builtin_sqrt(x[0]), __builtin_sqrt(x[1])});
#endif
}
static inline rc_v4u rc_v16_sqrtss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); r[0] = __builtin_sqrtf(rc_v16_as_f(b)[0]); return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_sqrtsd(rc_v4u a, rc_v4u b) { rc_v2d r = rc_v16_as_d(a); r[0] = __builtin_sqrt(rc_v16_as_d(b)[0]); return rc_v16_from_d(r); }
static inline rc_v4u rc_v16_rcpps(rc_v4u a) {
#if defined(__aarch64__)
    return (rc_v4u)vdivq_f32(vdupq_n_f32(1.0f), (float32x4_t)a);
#else
    const rc_v4f x = rc_v16_as_f(a);
    return rc_v16_from_f((rc_v4f){1.0f / x[0], 1.0f / x[1], 1.0f / x[2], 1.0f / x[3]});
#endif
}
static inline rc_v4u rc_v16_rsqrtps(rc_v4u a) {
#if defined(__aarch64__)
    return (rc_v4u)vdivq_f32(vdupq_n_f32(1.0f), vsqrtq_f32((float32x4_t)a));
#else
    const rc_v4f x = rc_v16_as_f(rc_v16_sqrtps(a));
    return rc_v16_from_f((rc_v4f){1.0f / x[0], 1.0f / x[1], 1.0f / x[2], 1.0f / x[3]});
#endif
}
static inline rc_v4u rc_v16_rcpss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); r[0] = 1.0f / rc_v16_as_f(b)[0]; return rc_v16_from_f(r); }
static inline rc_v4u rc_v16_rsqrtss(rc_v4u a, rc_v4u b) { rc_v4f r = rc_v16_as_f(a); r[0] = 1.0f / __builtin_sqrtf(rc_v16_as_f(b)[0]); return rc_v16_from_f(r); }
static inline float rc_v16_fadd_s(float a, float b) {
#if defined(__aarch64__)
    float r;
    __asm__("fadd %s0, %s1, %s2" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    return a + b;
#endif
}
static inline double rc_v16_fadd_d(double a, double b) {
#if defined(__aarch64__)
    double r;
    __asm__("fadd %d0, %d1, %d2" : "=w"(r) : "w"(a), "w"(b));
    return r;
#else
    return a + b;
#endif
}
static inline rc_v4u rc_v16_dpps(rc_v4u a, rc_v4u b, int imm) {
#if defined(__aarch64__)
    const uint32x4_t bits = {1, 2, 4, 8};
    const uint32x4_t src = vtstq_u32(vdupq_n_u32((unsigned)imm >> 4), bits);
    const uint32x4_t dst = vtstq_u32(vdupq_n_u32((unsigned)imm), bits);
    /* Suppress masked NaNs and 0 * infinity before multiplication. */
    const float32x4_t p = (float32x4_t)rc_v16_mulps((rc_v4u)vandq_u32(a, src),
                                                     (rc_v4u)vandq_u32(b, src));
    const float32x4_t pairs = vpaddq_f32(p, p);
    return (rc_v4u)vandq_u32(vreinterpretq_u32_f32(vpaddq_f32(pairs, pairs)), dst);
#else
    const rc_v4f p = rc_v16_as_f(rc_v16_mulps(a, b));
    const float p0 = (imm & 0x10) ? p[0] : 0.0f;
    const float p1 = (imm & 0x20) ? p[1] : 0.0f;
    const float p2 = (imm & 0x40) ? p[2] : 0.0f;
    const float p3 = (imm & 0x80) ? p[3] : 0.0f;
    const float sum = rc_v16_fadd_s(rc_v16_fadd_s(p0, p1), rc_v16_fadd_s(p2, p3));
    return rc_v16_from_f((rc_v4f){(imm & 1) ? sum : 0.0f, (imm & 2) ? sum : 0.0f,
                                  (imm & 4) ? sum : 0.0f, (imm & 8) ? sum : 0.0f});
#endif
}
static inline rc_v4u rc_v16_dppd(rc_v4u a, rc_v4u b, int imm) {
    const rc_v2d p = rc_v16_as_d(rc_v16_mulpd(a, b));
    const double sum = rc_v16_fadd_d((imm & 0x10) ? p[0] : 0.0, (imm & 0x20) ? p[1] : 0.0);
    return rc_v16_from_d((rc_v2d){(imm & 1) ? sum : 0.0, (imm & 2) ? sum : 0.0});
}
static inline uint64_t rc_wcslen(uint64_t a) {
    const rc_u16_u *p = (const rc_u16_u *)(uintptr_t)a, *e = p;
    while (*e) ++e;
    return (uint64_t)(e - p);
}
static inline int32_t rc_wmemcmp(uint64_t a, uint64_t b, uint64_t n) {
    const rc_u16_u *x = (const rc_u16_u *)(uintptr_t)a, *y = (const rc_u16_u *)(uintptr_t)b;
    for (uint64_t i = 0; i < n; ++i)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
static inline int32_t rc_wcscmp(uint64_t a, uint64_t b) {
    const rc_u16_u *x = (const rc_u16_u *)(uintptr_t)a, *y = (const rc_u16_u *)(uintptr_t)b;
    for (; *x == *y; ++x, ++y)
        if (!*x) return 0;
    return *x < *y ? -1 : 1;
}
static inline uint64_t rc_wcschr(uint64_t a, uint32_t ch) {
    const rc_u16_u *p = (const rc_u16_u *)(uintptr_t)a;
    for (;; ++p) {
        if (*p == (uint16_t)ch) return (uint64_t)(uintptr_t)p;
        if (!*p) return 0;
    }
}
static inline uint64_t rc_wcsrchr(uint64_t a, uint32_t ch) {
    const rc_u16_u *p = (const rc_u16_u *)(uintptr_t)a, *found = NULL;
    for (;; ++p) {
        if (*p == (uint16_t)ch) found = p;
        if (!*p) return (uint64_t)(uintptr_t)found;
    }
}
static inline void rc_vset(BbVec *d, BbVec v, int bytes, int vex) {
    memcpy(d->b, v.b, (size_t)bytes);
    if (vex && bytes < 32) memset(d->b + bytes, 0, (size_t)(32 - bytes));
}
static inline BbVec rc_vgpr(uint64_t value) {
    BbVec v;
    memset(&v, 0, sizeof(v));
    v.q[0] = value;
    return v;
}

/* cmpps predicates (the interpreter's fcompare). */
static inline int rc_fcompare(double a, double b, int predicate) {
    const int unordered = a != a || b != b;
    int r;
    switch (predicate & 7) {
    case 0: r = !unordered && a == b; break;
    case 1: r = !unordered && a < b; break;
    case 2: r = !unordered && a <= b; break;
    case 3: r = unordered; break;
    case 4: r = unordered || a != b; break;
    case 5: r = unordered || !(a < b); break;
    case 6: r = unordered || !(a <= b); break;
    default: r = !unordered; break;
    }
    if (predicate & 8) {
        switch (predicate & 7) {
        case 0: r = unordered || a == b; break;
        case 1: r = unordered || !(a >= b); break;
        case 2: r = unordered || !(a > b); break;
        case 3: r = 0; break;
        case 4: r = !unordered && a != b; break;
        case 5: r = !unordered && a >= b; break;
        case 6: r = !unordered && a > b; break;
        default: r = 1; break;
        }
    }
    return r;
}

static inline rc_v4u rc_v16_cmpps(rc_v4u a, rc_v4u b, int pred) {
#if defined(__aarch64__)
    const float32x4_t av = (float32x4_t)a, bv = (float32x4_t)b;
    switch (pred & 15) {
    case 0: return (rc_v4u)vceqq_f32(av, bv);
    case 1: return (rc_v4u)vcltq_f32(av, bv);
    case 2: return (rc_v4u)vcleq_f32(av, bv);
    case 3: return (rc_v4u)~(vceqq_f32(av, av) & vceqq_f32(bv, bv));
    case 4: return (rc_v4u)~vceqq_f32(av, bv);
    case 5: return (rc_v4u)~vcltq_f32(av, bv);
    case 6: return (rc_v4u)~vcleq_f32(av, bv);
    case 7: return (rc_v4u)(vceqq_f32(av, av) & vceqq_f32(bv, bv));
    case 9: return (rc_v4u)~vcgeq_f32(av, bv);
    case 10: return (rc_v4u)~vcgtq_f32(av, bv);
    case 11: return (rc_v4u){0, 0, 0, 0};
    case 13: return (rc_v4u)vcgeq_f32(av, bv);
    case 14: return (rc_v4u)vcgtq_f32(av, bv);
    case 15: return (rc_v4u){~0u, ~0u, ~0u, ~0u};
    default: break;
    }
#endif
    const rc_v4f af = rc_v16_as_f(a), bf = rc_v16_as_f(b);
    return (rc_v4u){rc_fcompare(af[0], bf[0], pred) ? ~0u : 0, rc_fcompare(af[1], bf[1], pred) ? ~0u : 0,
                    rc_fcompare(af[2], bf[2], pred) ? ~0u : 0, rc_fcompare(af[3], bf[3], pred) ? ~0u : 0};
}
static inline rc_v4u rc_v16_cmppd(rc_v4u a, rc_v4u b, int pred) {
#if defined(__aarch64__)
    const float64x2_t av = (float64x2_t)a, bv = (float64x2_t)b;
    switch (pred & 15) {
    case 0: return (rc_v4u)vceqq_f64(av, bv);
    case 1: return (rc_v4u)vcltq_f64(av, bv);
    case 2: return (rc_v4u)vcleq_f64(av, bv);
    case 3: return (rc_v4u)~(vceqq_f64(av, av) & vceqq_f64(bv, bv));
    case 4: return (rc_v4u)~vceqq_f64(av, bv);
    case 5: return (rc_v4u)~vcltq_f64(av, bv);
    case 6: return (rc_v4u)~vcleq_f64(av, bv);
    case 7: return (rc_v4u)(vceqq_f64(av, av) & vceqq_f64(bv, bv));
    case 9: return (rc_v4u)~vcgeq_f64(av, bv);
    case 10: return (rc_v4u)~vcgtq_f64(av, bv);
    case 11: return (rc_v4u){0, 0, 0, 0};
    case 13: return (rc_v4u)vcgeq_f64(av, bv);
    case 14: return (rc_v4u)vcgtq_f64(av, bv);
    case 15: return (rc_v4u){~0u, ~0u, ~0u, ~0u};
    default: break;
    }
#endif
    const rc_v2d ad = rc_v16_as_d(a), bd = rc_v16_as_d(b);
    return rc_v16_from_u64((rc_v2u64){rc_fcompare(ad[0], bd[0], pred) ? ~0ull : 0,
                                      rc_fcompare(ad[1], bd[1], pred) ? ~0ull : 0});
}
static inline rc_v4u rc_v16_cmpss(rc_v4u a, rc_v4u b, int pred) {
    const rc_v4u c = rc_v16_cmpps(a, b, pred);
    return (rc_v4u){c[0], a[1], a[2], a[3]};
}
static inline rc_v4u rc_v16_cmpsd(rc_v4u a, rc_v4u b, int pred) {
    const rc_v2u64 c = rc_v16_as_u64(rc_v16_cmppd(a, b, pred));
    return rc_v16_from_u64((rc_v2u64){c[0], rc_v16_as_u64(a)[1]});
}

/* roundss/roundps (the interpreter's round_mode): the mode from imm, or mxcsr with imm bit 2. */
static inline double rc_round_mode(double x, int imm, uint32_t mxcsr) {
    switch ((imm & 4) ? (int)((mxcsr >> 13) & 3) : imm & 3) {
    case 0: return __builtin_nearbyint(x);
    case 1: return __builtin_floor(x);
    case 2: return __builtin_ceil(x);
    default: return __builtin_trunc(x);
    }
}

/* Saturations of the pack and saturating add/sub instructions (the interpreter's). */
static inline int16_t rc_sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }
static inline uint16_t rc_usat16(int32_t v) { return v > 65535 ? 65535 : v < 0 ? 0 : (uint16_t)v; }
static inline int8_t rc_sat8(int32_t v) { return v > 127 ? 127 : v < -128 ? -128 : (int8_t)v; }
static inline uint8_t rc_usat8(int32_t v) { return v > 255 ? 255 : v < 0 ? 0 : (uint8_t)v; }

/* rdtsc: the guest's 1.6 GHz counter, as bbcpu_tsc computes it (interp.c). */
#if defined(__aarch64__)
static inline uint64_t rc_tsc(void) {
    static uint64_t num, den;
    if (!__atomic_load_n(&den, __ATOMIC_ACQUIRE)) {
        uint64_t hz;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
        uint64_t x = BBCPU_TSC_HZ, y = hz ? hz : 24000000;
        while (y) { const uint64_t r = x % y; x = y; y = r; }
        num = BBCPU_TSC_HZ / x;
        __atomic_store_n(&den, (hz ? hz : 24000000) / x, __ATOMIC_RELEASE);
    }
    uint64_t counter;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(counter));
    return counter * num / __atomic_load_n(&den, __ATOMIC_ACQUIRE);
}
#else
#include <time.h>
static inline uint64_t rc_tsc(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return ((uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec) * 8 / 5;
}
#endif

/* comiss/ucomiss flags (the interpreter's comis). */
static inline uint64_t rc_comis(uint64_t f, double a, double b) {
    f &= ~(uint64_t)F_ARITH;
    if (a != a || b != b) f |= F_ZF | F_PF | F_CF;
    else if (a < b) f |= F_CF;
    else if (a == b) f |= F_ZF;
    return f;
}

#ifdef __cplusplus
}
#endif
#endif
