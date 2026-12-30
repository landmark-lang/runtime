/* Exercise the ABI without libuv or the task allocator. The child always
 * returns control to the parent by switching, never by returning from entry.
 * Build this benchmark without sanitizers. The scheduler tests exercise the
 * instrumented path with its required fiber hooks. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 600
#endif
#include <lmk/context.h>
#include <assert.h>
#include <fenv.h>
#include <stdio.h>
#include <time.h>

static lmk_SwitchContext parent, child;
static _Alignas(16) unsigned char stack[65536];
static unsigned visits;

/* Give both stacks different live values in nonvolatile registers.
 * Empty asm operands keep the compiler from folding the comparison into
 * a constant or choosing a different register for the ABI check. */
static void probe_registers(lmk_SwitchContext *from, lmk_SwitchContext *to, uintptr_t seed) {
#if defined(LMK_CONTEXT_ARM64)
    register uintptr_t word __asm__("x23") = seed;
    register double lane __asm__("d12") = (double)seed;
    __asm__ volatile("" : "+r"(word), "+w"(lane));
    lmk_context_swap(from, to);
    __asm__ volatile("" : "+r"(word), "+w"(lane));
    assert(word == seed && lane == (double)seed);
#elif defined(LMK_CONTEXT_X64)
    register uintptr_t word __asm__("r13") = seed;
    __asm__ volatile("" : "+r"(word));
    lmk_context_swap(from, to);
    __asm__ volatile("" : "+r"(word));
    assert(word == seed);
#else
    (void)seed;
    lmk_context_swap(from, to);
#endif
}

static void enter(void) {
    probe_registers(&child, &parent, 71);
    volatile uint64_t marker = UINT64_C(0x78123198);
    assert(fegetround() == FE_TONEAREST);
    // Darwin's system implementation shares rounding state. Keep this
    // benchmark comparable across backends. tests/tasks.c verifies distinct
    // rounding modes on interleaved and recycled native stacks.
    for (;;) {
        ++visits;
        lmk_context_swap(&child, &parent);
        assert(marker == UINT64_C(0x78123198));
        assert(fegetround() == FE_TONEAREST);
    }
}

static uint64_t now(void) {
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC, &t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int main(void) {
    const unsigned rounds = 200000;
    assert(!fesetround(FE_TONEAREST));
    lmk_context_init(&child, stack, sizeof(stack), enter);
    probe_registers(&parent, &child, 42);
    uint64_t start = now();
    for (unsigned i = 1; i <= rounds; ++i) {
        lmk_context_swap(&parent, &child);
        assert(visits == i);
        assert(fegetround() == FE_TONEAREST);
    }
    printf("context_bytes=%zu rounds=%u checked_round_trip_ns=%.1f\n",
           sizeof(child), rounds, (double)(now() - start) / rounds);
    return 0;
}
