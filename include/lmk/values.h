#ifndef LMK_VALUES_H
#define LMK_VALUES_H
#include <lmk/abi.h>
#include <lmk/const.h>
#include <lmk/failure.h>
#include <lmk/region.h>
#include <math.h>

/* The type-generic C macros cannot be used as function pointers. */
static inline bool lm_finite(double x) { return isfinite(x); }
static inline bool lm_nan(double x) { return isnan(x); }

/* Program finalizers run in their own resumable task after all ordinary
 * producers have drained. They may use the same I/O API as local drops. */
void lm_register_global_cleanup(void (*cleanup)(void));
void *lm_box_owned(const void *src, size_t width, int type,
                   lmk_destructor drop);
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
double lm_parse_decimal(lmk_String input);
lmk_Array lm_array(const void *src, size_t count, size_t width);
void *lm_at(lmk_Array a, int64_t index, size_t width);
int64_t lm_count(const lmk_Array *a);
int64_t lm_byte_length(const lmk_String *s);
uint8_t lm_byte_at(const lmk_String *s, int64_t index);
lmk_Array lm_parse_markup(lmk_String input, bool html);
lmk_Array lm_random_bytes(int64_t count);
lmk_Array lm_crypto_sha256(lmk_Array data);
/* Per-map keyed hashes. Inputs are borrowed only for this call. */
int64_t lm_bucket_int(lmk_Array seed, int64_t key);
int64_t lm_bucket_string(lmk_Array seed, lmk_String key);
int64_t lm_bucket_bytes(lmk_Array seed, lmk_Array data);
lmk_Array lm_crypto_hmac256(lmk_Array key, lmk_Array data);
lmk_String lm_text_range(lmk_String data, int64_t start, int64_t end);
lmk_String lm_string_bytes(lmk_Array data);
int64_t lm_unix_ms(void);
lmk_String lm_environment_lookup(lmk_String name);
bool lm_environment_set(lmk_String name, lmk_String value);
bool lm_environment_unset(lmk_String name);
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
typedef void (*lm_TaskSuccessWork)(void *capture, const void *input,
                                   void *output);
typedef void (*lm_TaskCatchWork)(void *capture, const lmk_LandmarkError *error,
                                 void *output);
lm_Task *lm_spawn(lm_TaskWork work, void *capture, size_t width);
/* One-shot results owned by the calling loop. The generated producer
 * retains referenced arenas before publishing the typed value. */
lm_Task *lm_task_pending(size_t width);
bool lm_task_resolve(lm_Task *task, const void *value, size_t width);
bool lm_task_reject(lm_Task *task, lmk_String message, lmk_String trace,
                    lmk_String code);
const void *lm_await(lm_Task *handle, size_t width);
lm_AwaitStatus lm_await_discard(lm_Task *target);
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
bool lm_task_unwinding(void);
bool lm_cleanup_begin(void);
void lm_cleanup_end(bool previous);
void lm_propagate(lm_Task *target, lm_AwaitStatus status);
/* The generated adapter knows the layout and padding of each concrete enum. */
typedef void (*lm_OutcomePack)(void *, lm_AwaitStatus, const void *,
                               const lmk_LandmarkError *);
lm_Task *lm_task_observe(lm_Task *source, lm_OutcomePack pack, size_t width);
int lm_wait_request(lmk_UvRequest *request);
typedef struct lm_Atomic lm_Atomic;
typedef struct lm_Channel lm_Channel;
lm_Task *lm_parallel(lm_TaskWork work, const void *input, size_t inputWidth,
                     size_t outputWidth);
void lm_worker_cancel(void *job);
bool lm_worker_cancelled(void);
void lm_worker_trap(const char *message);
lm_Atomic *lm_atomic_new(int64_t value);
int64_t lm_atomic_load(lm_Atomic *const *self);
void lm_atomic_store(lm_Atomic *const *self, int64_t value);
int64_t lm_atomic_add(lm_Atomic *const *self, int64_t delta);
bool lm_atomic_compare(lm_Atomic *const *self, int64_t expected, int64_t value);
lm_Channel *lm_channel_new(int64_t capacity);
bool lm_channel_send(lm_Channel *const *self, int64_t value);
bool lm_channel_receive(lm_Channel *const *self, int64_t *out);
int64_t lm_channel_receive_or(lm_Channel *const *self, int64_t fallback);
void lm_channel_close(lm_Channel *const *self);
typedef struct lm_Mutex lm_Mutex;
lm_Mutex *lm_mutex_new(void);
void lm_mutex_acquire(lm_Mutex *const *self);
void lm_mutex_release(lm_Mutex *const *self);
void lm_mutex_detach(lmk_Task *task);

/* Private by-value bindings for FIFO admission to compound operations. */
void lm_admit(lm_Mutex *gate);
void lm_depart(lm_Mutex *gate);
bool lm_may_enter(lm_Mutex *gate);

/* An event-loop generation changes on each broadcast. The observed
 * generation prevents losing a wakeup between testing and parking. */
typedef struct lm_Condition lm_Condition;
lm_Condition *lm_condition_new(void);
int64_t lm_condition_generation(lm_Condition *const *self);
void lm_condition_wait(lm_Condition *const *self, int64_t observed);
void lm_condition_notify_all(lm_Condition *const *self);
typedef struct lm_Group lm_Group;
typedef struct lm_Cancellation lm_Cancellation;
lm_Group *lm_group_new(int64_t limit);
lm_Task *lm_group_spawn(lm_Group *group, lm_TaskWork work, void *capture,
                        size_t width);
lm_Task *lm_group_all(lm_Group *group, size_t width);
lm_Task *lm_group_race(lm_Group *const *self);
void lm_group_cancel(lm_Group *const *self);
void lm_group_close(lm_Group *const *self);
void lm_cancel_checkpoint(lm_Cancellation *const *self);
lm_Cancellation *lm_cancel_source(void);
lm_Cancellation *lm_cancel_token(lm_Cancellation *const *self);
bool lm_cancel_request(lm_Cancellation *const *self);
bool lm_cancel_requested(lm_Cancellation *const *self);
lm_Task *lm_cancel_bind(lm_Task *const *self, lm_Cancellation *token);
lm_Task *lm_timeout(lm_Task *const *self, int64_t milliseconds);
int64_t lm_monotonic_ms(void);
lm_Task *lm_sleep(int64_t milliseconds);
void lm_yield(void);

typedef struct lm_Regex lm_Regex;
lm_Regex *lm_regex_compile(lmk_String pattern);
int lm_regex_test(const lm_Regex *re, lmk_String input);
void lm_regex_free(lm_Regex *re);
bool lm_matches(lmk_String pattern, lmk_String input);
bool lm_pattern_valid(lmk_String pattern);

lm_Task *lm_task_then(lm_Task *source, lm_TaskSuccessWork work, void *capture,
                      size_t width);
lm_Task *lm_task_catch(lm_Task *source, lm_TaskCatchWork work, void *capture,
                       size_t width);

/* Opaque, loop-owned Landmark I/O objects. A receiver is the address of
 * the shared object pointer, following the ordinary Landmark method ABI. */
/* Immutable output from one reaped child. All three streams are handled
 * by the owner loop. No handle escapes into the returned result. */
typedef struct lm_ProcessOutput lm_ProcessOutput;
lm_Task *lm_process_run(lmk_String program, lmk_Array args, lmk_String input);
int64_t lm_process_code(lm_ProcessOutput *const *self);
int64_t lm_process_signal(lm_ProcessOutput *const *self);
lmk_String lm_process_stdout(lm_ProcessOutput *const *self);
lmk_String lm_process_stderr(lm_ProcessOutput *const *self);
typedef struct lm_IO lm_IO;

/* Streaming subprocesses share the ordinary stream I/O adapter. */
typedef struct lm_Child lm_Child;
lm_Child *lm_process_start(lmk_String program, lmk_Array args);
lm_IO *lm_child_input(lm_Child *const *self);
lm_IO *lm_child_output(lm_Child *const *self);
lm_IO *lm_child_error(lm_Child *const *self);
lm_Task *lm_child_wait(lm_Child *const *self);
void lm_child_close(lm_Child *const *self);
void lm_io_shutdown(lmk_Runtime *runtime);
/* Pure numeric address conversion. Both results use the selected arena. */
lmk_Array lm_ip_parse(lmk_String text);
lmk_String lm_ip_format(lmk_Array bytes);
lm_Task *lm_tcp_listen(lmk_String address, int64_t port, int64_t backlog);
lm_Task *lm_tcp_accept(lm_IO *const *self);
int64_t lm_io_local_port(lm_IO *const *self);
void lm_io_close(lm_IO *const *self);
lm_Task *lm_tcp_connect(lmk_String address, int64_t port);
lm_Task *lm_stream_read(lm_IO *const *self, int64_t capacity);
lm_Task *lm_stream_write(lm_IO *const *self, lmk_String data);
lm_Task *lm_stream_shutdown(lm_IO *const *self);
int64_t lm_io_peer_port(lm_IO *const *self);
lmk_String lm_io_peer_address(lm_IO *const *self);
lm_Task *lm_udp_bind(lmk_String address, int64_t port);
lm_Task *lm_udp_connect(lm_IO *const *self, lmk_String address, int64_t port);
lm_Task *lm_udp_send(lm_IO *const *self, lmk_String data);
lm_Task *lm_udp_send_to(lm_IO *const *self, lmk_String data, lmk_String address,
                        int64_t port);
lm_Task *lm_udp_receive(lm_IO *const *self, int64_t capacity);
lmk_String lm_packet_data(lm_IO *const *self);
bool lm_packet_truncated(lm_IO *const *self);
lm_Task *lm_pipe_listen(lmk_String path, int64_t backlog);
lm_Task *lm_pipe_accept(lm_IO *const *self);
lm_Task *lm_pipe_connect(lmk_String path);
lm_Task *lm_dns_resolve(lmk_String host);
lm_Task *lm_dns_all(lmk_String host);
lm_Task *lm_dns_reverse(lmk_String address);
/* Report the target's path syntax, independent of the build host. */
static inline bool lm_windows_paths(void) {
#ifdef _WIN32
  return true;
#else
  return false;
#endif
}
lm_Task *lm_file_open(lmk_String path);
lm_Task *lm_file_update(lmk_String path);
lm_Task *lm_file_create(lmk_String path);
lm_Task *lm_file_append(lmk_String path);
lm_Task *lm_file_read(lm_IO *const *self, int64_t capacity);
lm_Task *lm_file_read_at(lm_IO *const *self, int64_t capacity, int64_t offset);
lm_Task *lm_file_write(lm_IO *const *self, lmk_String data);
lm_Task *lm_file_write_at(lm_IO *const *self, lmk_String data, int64_t offset);
lm_Task *lm_file_sync(lm_IO *const *self);
lm_Task *lm_file_truncate(lm_IO *const *self, int64_t length);
lm_Task *lm_file_close(lm_IO *const *self);
lm_Task *lm_fs_stat(lmk_String path);
lm_Task *lm_fs_list(lmk_String path);
lm_Task *lm_fs_mkdir(lmk_String path);
lm_Task *lm_fs_rmdir(lmk_String path);
lm_Task *lm_fs_remove(lmk_String path);
lm_Task *lm_fs_rename(lmk_String path, lmk_String destination);
lm_Task *lm_fs_copy(lmk_String path, lmk_String destination);
lm_Task *lm_fs_watch(lmk_String path);
lm_Task *lm_fs_poll(lmk_String path, int64_t interval);
int64_t lm_stat_size(lm_IO *const *self);
int64_t lm_stat_modified(lm_IO *const *self);
bool lm_stat_directory(lm_IO *const *self);
bool lm_stat_file(lm_IO *const *self);
lmk_String lm_event_name(lm_IO *const *self);
bool lm_event_renamed(lm_IO *const *self);
bool lm_event_changed(lm_IO *const *self);
lm_Task *lm_signal_wait(int64_t number);
lm_Task *lm_terminal_open(void);
lm_Task *lm_terminal_mode(lm_IO *const *self, bool enabled);
lm_Task *lm_console_read(int64_t capacity);
lm_Task *lm_console_write(lmk_String data);
lm_Task *lm_console_error(lmk_String data);
#endif
