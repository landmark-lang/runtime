#ifndef LMK_FAILURE_H
#define LMK_FAILURE_H
#include <lmk/region.h>

/* Each coroutine has a separate chain, even when several wait on the same
 * operation. File and function point to string literals in generated code. */
typedef struct lm_Trace {
  struct lm_Trace *parent;
  lmk_Task *task;
  const char *function, *file;
  size_t line, column;
} lm_Trace;

void lm_trace_enter(lm_Trace *, const char *, const char *, size_t, size_t);
void lm_trace_leave(lm_Trace *);
void lm_trace_at(size_t line, size_t column);
/* Generated statements already know their own stack frame. It stays at the
 * same address across suspension. Native code can still use lm_trace_at. */
static inline void lm_trace_position(lm_Trace *frame, size_t line, size_t column) {
  frame->line = line;
  frame->column = column;
}
lmk_String lm_stack_trace(lmk_String prefix);
#define LM_TRACE(function, file, line, column)                                 \
  lm_Trace frame __attribute__((cleanup(lm_trace_leave))) = {0};               \
  lm_trace_enter(&frame, function, file, line, column)

/* Suppress the incoming error during cleanup. Preserve the first error
 * across another raise or a nested try inside a deferred expression. */
typedef struct {
  lmk_LandmarkError *error;
  bool propagating;
} lm_Cleanup;
lm_Cleanup lm_cleanup_enter(void);
void lm_cleanup_exit(lm_Cleanup);
bool lm_failure_pending(void);
void lm_raise(lmk_String message, lmk_String trace, lmk_String code);
void lm_rethrow(lmk_LandmarkError *);
lmk_LandmarkError *lm_take_failure(void);
lmk_LandmarkError *lm_forward_failure(const lmk_LandmarkError *);
_Noreturn void lm_uncaught(lmk_LandmarkError *);
#endif
