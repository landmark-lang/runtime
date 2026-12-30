#ifndef LMK_CONTEXT_H
#define LMK_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

/* A switch is an ordinary call boundary on one OS thread. Only the
 * callee-preserved registers and the floating point environment cross it.
 * Keep OS-managed shadow stacks and signed function pointers on the system
 * backend. All translation units must select the same record layout. */
#if defined(__has_feature)
# if __has_feature(shadow_call_stack)
#  define LMK_SHADOW_CALL_STACK 1
# endif
#endif
#if !defined(LMK_USE_UCONTEXT) && !defined(LMK_SHADOW_CALL_STACK) && \
    (defined(__APPLE__) || defined(__ELF__)) && defined(__LP64__) && \
    (defined(__GNUC__) || defined(__clang__))
# if defined(__aarch64__) && !defined(__arm64e__) && !defined(__ARM_FEATURE_GCS)
#  define LMK_CONTEXT_ARM64 1
# elif defined(__x86_64__) && !(defined(__CET__) && (__CET__ & 2))
#  define LMK_CONTEXT_X64 1
# endif
#endif

typedef void (*lmk_StackEntry)(void);

#if defined(LMK_CONTEXT_ARM64)
typedef struct {
    uint64_t saved[11]; /* x19..x29 */
    lmk_StackEntry resume;
    uint64_t vectors[8]; /* d8..d15 */
    void *sp;
    uint64_t fpcr, fpsr;
} lmk_SwitchContext;
#elif defined(LMK_CONTEXT_X64)
typedef struct {
    void *sp;
    uint64_t saved[6]; /* rbx, rbp, r12..r15 */
    uint32_t mxcsr;
    uint16_t x87Control;
} lmk_SwitchContext;
#else
# define LMK_CONTEXT_SYSTEM 1
# include <ucontext.h>
# ifdef __APPLE__
/* Darwin's shorter definition would change the layout of a task. */
_Static_assert(sizeof(ucontext_t) >= sizeof(*((ucontext_t *)0)->uc_mcontext),
               "Include Landmark runtime headers before Darwin signal headers");
# endif
typedef ucontext_t lmk_SwitchContext;
#endif

/* entry starts on the new stack and must never return. A suspended call to
 * swap returns exactly once, when its own context is selected again. */
void lmk_context_init(lmk_SwitchContext *ctx, void *stack, size_t size, lmk_StackEntry entry);
void lmk_context_swap(lmk_SwitchContext *from, const lmk_SwitchContext *to);
#endif
