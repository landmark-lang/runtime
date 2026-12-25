#ifndef LMK_VALUES_H
#define LMK_VALUES_H
#include <lmk/const.h>

typedef enum {
  LM_TASK_PENDING,
  LM_TASK_RUNNING,
  LM_TASK_CANCELLING,
  LM_TASK_COMPLETED,
  LM_TASK_CANCELLED,
  LM_TASK_FAILED
} lm_TaskState;

typedef enum {
  LM_AWAIT_READY,
  LM_AWAIT_TARGET_CANCELLED,
  LM_AWAIT_CALLER_CANCELLED,
  LM_AWAIT_FAILED
} lm_AwaitStatus;

typedef struct {
  void *data;
  size_t length, width;
} lmk_Array;
_Noreturn void lm_fail(const char *message);
_Noreturn void lm_panic(lmk_String message);
lmk_String lm_text(const char *data, size_t length);
void lm_print(lmk_String value);
void lm_println(lmk_String value);
void lm_append(lmk_String *s, lmk_String other);
void lm_append_code(lmk_String *s, int64_t code);
lmk_String lm_reverse(const lmk_String *s);
lmk_String lm_trim(const lmk_String *s);
lmk_String lm_remove(const lmk_String *s, lmk_String pattern);
bool lm_equal(lmk_String a, lmk_String b);
lmk_String lm_decimal(__int128 x);
lmk_String lm_unsigned(unsigned __int128 x);
lmk_String lm_float(double x);
lmk_Array lm_array(const void *src, size_t count, size_t width);
void *lm_at(lmk_Array a, int64_t index, size_t width);
int64_t lm_count(const lmk_Array *a);
lmk_Array lm_args(const lmk_Environment *env);
void *lm_cell(size_t size, int type, bool writable);
bool lm_writable(void *ptr, size_t size);
void *lm_box(const void *src, size_t size, int type);
bool lm_valid(const void *ptr, size_t size);
void *lm_recover(void *ptr, int type);
void lm_delete(void *ptr);
void *lm_move(void *ptr, lmk_Lifetime *destination);
void lm_lock(void *ptr);
void lm_unlock(void *ptr);

/* Task handles outlive pooled scheduler records. Work writes a single typed
 * result and the runtime publishes it to every waiting continuation. */
typedef struct lm_Task lm_Task;
typedef void (*lm_TaskWork)(void *capture, void *result);
typedef void (*lm_TaskSuccessWork)(void *capture, const void *input, void *output);
typedef void (*lm_TaskCatchWork)(void *capture, const lmk_LandmarkError *error, void *output);
lm_Task *lm_spawn(lm_TaskWork work, void *capture, size_t width);
const void *lm_await(lm_Task *handle, size_t width);
lm_AwaitStatus lm_await_into(lm_Task *target, void *out, size_t width);
lm_AwaitStatus lm_await_outcome_into(lm_Task *view, void *out, size_t width,
                                     void *payload, size_t payloadWidth);
lm_Task *lm_task_outcome(lm_Task *source);
bool lm_task_cancel(lm_Task *const *handle);
bool lm_task_ready(lm_Task *const *handle);
bool lm_task_cancelled(lm_Task *const *handle);
bool lm_task_cancellation_requested(lm_Task *const *handle);
bool lm_task_completed(lm_Task *const *handle);
bool lm_task_should_cancel(void);
lm_Task *lm_sleep(int64_t milliseconds);
void lm_yield(void);

typedef struct lm_Regex lm_Regex;
lm_Regex *lm_regex_compile(lmk_String pattern);
int lm_regex_test(const lm_Regex *re, lmk_String input);
void lm_regex_free(lm_Regex *re);
bool lm_matches(lmk_String pattern, lmk_String input);
bool lm_pattern_valid(lmk_String pattern);

lm_Task *lm_task_then(lm_Task *source, lm_TaskSuccessWork work, void *capture, size_t width);
lm_Task *lm_task_catch(lm_Task *source, lm_TaskCatchWork work, void *capture, size_t width);
#endif
