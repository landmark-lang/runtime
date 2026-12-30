/* Cooperative, loop-affine stack switching. The C caller spills volatile
 * registers before each call. No process-wide scheduler, signal operation
 * or allocation is needed to resume a suspended Landmark frame. */
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 600
#endif
#include <lmk/context.h>
#include <stdlib.h>
#include <string.h>

#if defined(LMK_CONTEXT_SYSTEM)
void lmk_context_init(lmk_SwitchContext *ctx, void *stack, size_t size, lmk_StackEntry entry) {
    if (getcontext(ctx) < 0) abort();
    ctx->uc_link = NULL;
    ctx->uc_stack.ss_sp = stack;
    ctx->uc_stack.ss_size = size;
    ctx->uc_stack.ss_flags = 0;
    makecontext(ctx, entry, 0);
}

void lmk_context_swap(lmk_SwitchContext *from, const lmk_SwitchContext *to) {
    if (swapcontext(from, to) < 0) abort();
}
#else
/* Use a file-scope assembly function, never inline assembly that changes
 * the stack underneath a compiler-generated prologue. Both the SDK builder
 * and Meson compile this source with the application's target flags. */
#ifdef __APPLE__
#define SWITCH_LABEL ".text\n.p2align 4\n.globl _lmk_context_swap\n_lmk_context_swap:\n"
#else
#define SWITCH_LABEL ".text\n.p2align 4\n.globl lmk_context_swap\n" \
                     ".type lmk_context_swap,%function\nlmk_context_swap:\n"
#endif

#if defined(LMK_CONTEXT_ARM64)
_Static_assert(offsetof(lmk_SwitchContext, resume) == 88 &&
               offsetof(lmk_SwitchContext, vectors) == 96 &&
               offsetof(lmk_SwitchContext, sp) == 160 &&
               offsetof(lmk_SwitchContext, fpcr) == 168 &&
               offsetof(lmk_SwitchContext, fpsr) == 176, "ARM64 context layout");

void lmk_context_init(lmk_SwitchContext *ctx, void *stack, size_t size, lmk_StackEntry entry) {
    *ctx = (lmk_SwitchContext){.sp = (void *)(((uintptr_t)stack + size) & ~(uintptr_t)15),
                               .resume = entry};
    __asm__ volatile("mrs %0, fpcr" : "=r"(ctx->fpcr));
    __asm__ volatile("mrs %0, fpsr" : "=r"(ctx->fpsr));
}

/* AAPCS64 preserves the low 64 bits of v8..v15. x18 is reserved on
 * Darwin and stays with the OS thread. The saved link register is the
 * return address, or the initial trampoline for a fresh task. */
__asm__(SWITCH_LABEL
    "stp x19, x20, [x0, #0]\n"
    "stp x21, x22, [x0, #16]\n"
    "stp x23, x24, [x0, #32]\n"
    "stp x25, x26, [x0, #48]\n"
    "stp x27, x28, [x0, #64]\n"
    "stp x29, x30, [x0, #80]\n"
    "stp d8, d9, [x0, #96]\n"
    "stp d10, d11, [x0, #112]\n"
    "stp d12, d13, [x0, #128]\n"
    "stp d14, d15, [x0, #144]\n"
    "mov x9, sp\n"
    "mrs x10, fpcr\n"
    "mrs x11, fpsr\n"
    "stp x9, x10, [x0, #160]\n"
    "str x11, [x0, #176]\n"
    "ldp x19, x20, [x1, #0]\n"
    "ldp x21, x22, [x1, #16]\n"
    "ldp x23, x24, [x1, #32]\n"
    "ldp x25, x26, [x1, #48]\n"
    "ldp x27, x28, [x1, #64]\n"
    "ldp x29, x30, [x1, #80]\n"
    "ldp d8, d9, [x1, #96]\n"
    "ldp d10, d11, [x1, #112]\n"
    "ldp d12, d13, [x1, #128]\n"
    "ldp d14, d15, [x1, #144]\n"
    "ldp x9, x10, [x1, #160]\n"
    "ldr x11, [x1, #176]\n"
    "msr fpcr, x10\n"
    "msr fpsr, x11\n"
    "mov sp, x9\n"
    "ret\n");
#else
_Static_assert(offsetof(lmk_SwitchContext, saved) == 8 &&
               offsetof(lmk_SwitchContext, mxcsr) == 56 &&
               offsetof(lmk_SwitchContext, x87Control) == 60, "SysV AMD64 context layout");

void lmk_context_init(lmk_SwitchContext *ctx, void *stack, size_t size, lmk_StackEntry entry) {
    /* ret consumes the first slot. The second models a caller's return
     * address so the entry function sees rsp == 8 (mod 16) as required. */
    uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
    const lmk_StackEntry slots[2] = {entry, NULL};
    void *sp = (void *)(top - sizeof(slots));
    memcpy(sp, slots, sizeof(slots));
    *ctx = (lmk_SwitchContext){.sp = sp};
    __asm__ volatile("stmxcsr %0" : "=m"(ctx->mxcsr));
    __asm__ volatile("fnstcw %0" : "=m"(ctx->x87Control));
}

/* SysV AMD64 leaves vector registers caller-saved. Save both SSE and
 * x87 control state so a task's rounding mode survives suspension. */
__asm__(SWITCH_LABEL
    "movq %rsp, 0(%rdi)\n"
    "movq %rbx, 8(%rdi)\n"
    "movq %rbp, 16(%rdi)\n"
    "movq %r12, 24(%rdi)\n"
    "movq %r13, 32(%rdi)\n"
    "movq %r14, 40(%rdi)\n"
    "movq %r15, 48(%rdi)\n"
    "stmxcsr 56(%rdi)\n"
    "fnstcw 60(%rdi)\n"
    "movq 8(%rsi), %rbx\n"
    "movq 16(%rsi), %rbp\n"
    "movq 24(%rsi), %r12\n"
    "movq 32(%rsi), %r13\n"
    "movq 40(%rsi), %r14\n"
    "movq 48(%rsi), %r15\n"
    "ldmxcsr 56(%rsi)\n"
    "fldcw 60(%rsi)\n"
    "movq 0(%rsi), %rsp\n"
    "ret\n");
#endif
#endif
