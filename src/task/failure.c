/* Cooperative error transport. No longjmp crosses a task stack, a libuv
 * callback, or a scope with live cleanup. Generated checkpoints implement
 * propagation using ordinary returns and lexical error boundaries. */
#include "result.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void lm_trace_enter(lm_Trace *frame, const char *function, const char *file,
                    size_t line, size_t column) {
  lmk_Task *task = lmk_task_current();
  if (!task)
    return;
  *frame = (lm_Trace){task->trace, task, function, file, line, column};
  task->trace = frame;
}

void lm_trace_leave(lm_Trace *frame) {
  if (!frame->task)
    return;
  if (frame->task->trace != frame)
    abort();
  frame->task->trace = frame->parent;
}

void lm_trace_at(size_t line, size_t column) {
  lmk_Task *task = lmk_task_current();
  if (task && task->trace) {
    task->trace->line = line;
    task->trace->column = column;
  }
}

static int render(char *buffer, size_t length, const lm_Trace *frame) {
  return snprintf(buffer, length, "\n  at %s (%s:%zu:%zu)", frame->function,
                  frame->file, frame->line, frame->column);
}

/* Bound formatting work even for recursive callers. A failed task retains
 * a snapshot, never a pointer into the producer's recycled stack. */
lmk_String lm_stack_trace(lmk_String prefix) {
  lmk_Task *task = lmk_task_current();
  lm_Trace *head = task ? task->trace : NULL;
  if (!head)
    return prefix;
  const size_t limit = 128;
  size_t length = prefix.length, count = 0;
  for (lm_Trace *frame = head; frame && count++ < limit;
       frame = frame->parent) {
    int n = render(NULL, 0, frame);
    if (n < 0 || (size_t)n >= SIZE_MAX - length)
      abort();
    length += (size_t)n;
  }
  uint8_t *data = lmk_chunk_alloc(lm_destination(),length+1,lmk_TypeByte);
  if (prefix.length)
    memcpy(data, prefix.data, prefix.length);
  size_t used = prefix.length;
  count = 0;
  for (lm_Trace *frame = head; frame && count++ < limit;
       frame = frame->parent) {
    int n = render((char *)data + used, length - used + 1, frame);
    if (n < 0 || (size_t)n > length - used)
      abort();
    used += (size_t)n;
  }
  return (lmk_String){length + 1, length, data};
}

lm_Cleanup lm_cleanup_enter(void) {
  lmk_Task *task = lmk_task_current();
  lm_Cleanup saved = {task ? task->awaitError : NULL, lm_cleanup_begin()};
  if (task)
    task->awaitError = NULL;
  return saved;
}

void lm_cleanup_exit(lm_Cleanup saved) {
  lmk_Task *task = lmk_task_current();
  if (task && saved.error)
    task->awaitError = saved.error;
  lm_cleanup_end(saved.propagating);
}

bool lm_failure_pending(void) {
  lmk_Task *task = lmk_task_current();
  return task && task->propagating && task->awaitError &&
         !lm_task_should_cancel();
}

void lm_rethrow(lmk_LandmarkError *error) {
  lmk_Task *task = lmk_task_current();
  if (!task || !error)
    lm_fail("Raised error outside a Landmark task");
  if (!task->awaitError)
    task->awaitError = error;
  task->propagating = true;
}

/* Capture the failure independently of propagation. A completer can fail
 * its consumers while the task delivering the error continues normally. */
lmk_LandmarkError *lm_make_failure(lmk_String message, lmk_String trace,
                                   lmk_String code) {
  lmk_LandmarkError *error = lm_new_block(sizeof(*error));
  *error = (lmk_LandmarkError){
      .code = code, .message = message, .reason = lm_stack_trace(trace)};
  lm_region_hold(lm_destination(),message.data);
  lm_region_hold(lm_destination(),code.data);
  lm_region_hold(lm_destination(),error->reason.data);
  return error;
}

void lm_raise(lmk_String message, lmk_String trace, lmk_String code) {
  lm_rethrow(lm_make_failure(message, trace, code));
}

lmk_LandmarkError *lm_take_failure(void) {
  if (!lm_failure_pending())
    lm_fail("No pending error to handle");
  lmk_Task *task = lmk_task_current();
  lmk_LandmarkError *error = task->awaitError;
  task->propagating = false;
  task->awaitError = NULL;
  return error;
}

/* A consumer owns its continuation trace. Never append to the shared
 * producer's error because other waiters may observe the original later. */
lmk_LandmarkError *lm_forward_failure(const lmk_LandmarkError *source) {
  if (!source)
    lm_fail("Missing task failure");
  lmk_LandmarkError *error = lm_new_block(sizeof(*error));
  *error = *source;
  lm_region_hold(lm_destination(),source);
  error->reason = lm_stack_trace(source->reason);
  return error;
}

_Noreturn void lm_uncaught(lmk_LandmarkError *error) {
  __lmk_runtime_invoke_on_panic($mainThread, error);
  lmk_runtime_log_error(error);
  exit(EXIT_FAILURE);
}
