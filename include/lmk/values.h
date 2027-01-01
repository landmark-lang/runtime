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
void lm_register_global_init(void (*init)(void));
void lm_init_loop_globals(void);
void lm_destroy_loop_globals(lmk_Task *task, void *unused);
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
/* Assemble a sequence of length-delimited strings in one destination buffer. */
lmk_String lm_join_text(const lmk_String *separator, lmk_Array parts);
lmk_String lm_decimal(__int128 x);
lmk_String lm_unsigned(unsigned __int128 x);
lmk_String lm_float(double x);
double lm_parse_decimal(lmk_String input);
lmk_Array lm_array(const void *src, size_t count, size_t width);
void *lm_at(lmk_Array a, int64_t index, size_t width);
int64_t lm_count(const lmk_Array *a);
int64_t lm_byte_length(const lmk_String *s);
uint8_t lm_byte_at(const lmk_String *s, int64_t index);

/* SIMD uses the ordinary uint128 ABI. Only the implementation uses hardware
 * vector types. Offsets are element indices and lane zero comes first in
 * memory. */
typedef unsigned __int128 lm_V128;
bool lm_simd_enabled(void);
int64_t lm_simd_bitmask(lm_V128 mask, int64_t lanes);
#define LM_SIMD_API(prefix, scalar, sum)                                       \
  lm_V128 prefix##_load(lmk_Array data, int64_t offset);                       \
  void prefix##_store(lm_V128 bits, lmk_Array data, int64_t offset);           \
  lm_V128 prefix##_splat(scalar value);                                        \
  scalar prefix##_lane(lm_V128 bits, int64_t index);                           \
  sum prefix##_sum(lm_V128 bits);                                              \
  lm_V128 prefix##_add(lm_V128 a, lm_V128 b);                                  \
  lm_V128 prefix##_sub(lm_V128 a, lm_V128 b);                                  \
  lm_V128 prefix##_mul(lm_V128 a, lm_V128 b);                                  \
  lm_V128 prefix##_eq(lm_V128 a, lm_V128 b);                                   \
  lm_V128 prefix##_lt(lm_V128 a, lm_V128 b)
LM_SIMD_API(lm_u8x16, uint8_t, int64_t);
LM_SIMD_API(lm_i32x4, int32_t, int64_t);
LM_SIMD_API(lm_f32x4, float, float);
LM_SIMD_API(lm_f64x2, double, double);
#undef LM_SIMD_API

/* Return the length of the leading ASCII run within [start, end). */
int64_t lm_ascii_text(lmk_String text, int64_t start, int64_t end);
int64_t lm_ascii_bytes(lmk_Array bytes, int64_t start, int64_t end);
lmk_Array lm_parse_markup(lmk_String input, bool html);
lmk_Array lm_random_bytes(int64_t count);
lmk_String lm_text_range(lmk_String data, int64_t start, int64_t end);
lmk_String lm_string_bytes(lmk_Array data);
/* Copy only the requested range of a byte buffer into the destination lifetime. */
int64_t lm_bytes_find(lmk_Array data, int64_t start, int64_t end, lmk_String pattern);
bool lm_bytes_equal_ascii(lmk_Array data, int64_t start, int64_t end, lmk_String token);
int64_t lm_bytes_store(lmk_Array data, int64_t start, lmk_String text);
void lm_bytes_compact(lmk_Array data, int64_t start, int64_t end);
lmk_String lm_bytes_range(lmk_Array data, int64_t start, int64_t end);

/* Memory-only HTTP codecs. All transport I/O stays on the Landmark loop. */
void *lm_http_parse(lmk_Array buf, int64_t start, int64_t end, int64_t limit);
int64_t lm_http_feed(void *message, lmk_Array buf, int64_t start, int64_t end);
bool lm_http_done(void *message);
bool lm_http_expect(void *message);
bool lm_http_keep(void *message);
int64_t lm_http_version(void *message);
lmk_String lm_http_method(void *message);
lmk_String lm_http_target(void *message);
lmk_String lm_http_component(void *message, bool query);
lmk_String lm_http_body(void *message);
lmk_Array lm_http_fields(void *message, bool trailers);
lmk_String lm_http_lower(lmk_String name);
lmk_Array lm_http_params(lmk_String input);
lmk_String lm_http_render(int64_t status, lmk_String type, lmk_Array fields, lmk_String body, bool head, bool keep);

/* A session owns all nghttp2 state and never calls into Landmark. */
void *lm_h2_open(int64_t requests, int64_t limit);
void lm_h2_feed(void *session, lmk_Array data, int64_t count);
int64_t lm_h2_ready(void *session);
void *lm_h2_take(void *session, int64_t id);
void lm_h2_reply(void *session, int64_t id, int64_t status, lmk_String type, lmk_Array fields, lmk_String body);
lmk_String lm_h2_drain(void *session);
bool lm_h2_live(void *session);
int64_t lm_h2_deadline(void *session);
void lm_h2_close(void *session);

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
bool lm_worker_cancelled(void);
bool lm_task_should_cancel(void);
/* The trace stores task identity across suspension. Read the flags afresh
 * at each checkpoint, including after a deferred action or a failed await.
 * A native worker without a coroutine has its own cancellation source. */
static inline bool lm_cancel_on(const lmk_Task *task) {
  return task ? !task->cleanupDepth && task->cancellationRequested : lm_worker_cancelled();
}
static inline bool lm_unwinding_on(const lmk_Task *task) {
  return (task && task->propagating) || lm_cancel_on(task);
}
static inline bool lm_failure_on(const lmk_Task *task) {
  return task && task->propagating && task->awaitError && !lm_cancel_on(task);
}
/* A traced Landmark loop already has its task in the trace frame. Charge
 * ordinary iterations here without looking up thread-local scheduler state.
 * Every sixteenth poll also checks elapsed time in lmk_task_yield.
 * The scheduler handles budget expiry, masked cancellation, native workers
 * and fast callbacks, including cancellation while a coroutine was parked. */
static inline bool lm_task_poll(lmk_Task *task) {
  if (task && !task->contextFastPath && !task->cancellationRequested &&
      task->executionBudget > 1 && (task->executionBudget & 15) != 1) {
    task->executionBudget--;
    return false;
  }
  lmk_task_yield();
  return lm_task_should_cancel();
}
bool lm_task_unwinding(void);
bool lm_cleanup_begin(void);
void lm_cleanup_end(bool previous);
void lm_propagate(lm_Task *target, lm_AwaitStatus status);
/* The generated adapter knows the layout and padding of each concrete enum. */
typedef void (*lm_OutcomePack)(void *, lm_AwaitStatus, const void *,
                               const lmk_LandmarkError *);
lm_Task *lm_task_observe(lm_Task *source, lm_OutcomePack pack, size_t width);
int lm_wait_request(lmk_UvRequest *request);
/* Each SharedRef lease belongs to a local arena. Only sealed data and
 * synchronized slots cross loops. The emitter checks payload layouts. */
typedef struct lm_Shared lm_Shared;
typedef struct lm_AtomicRef lm_AtomicRef;
lm_Shared *lm_shared_new(const void *data, size_t count, size_t width);
void lm_shared_read(lm_Shared *handle, void *out, size_t size);
lmk_String lm_shared_text(lm_Shared *handle);
lmk_Array lm_shared_array(lm_Shared *handle, size_t width);
bool lm_shared_same(lm_Shared *const *self, lm_Shared *other);
lm_AtomicRef *lm_atomic_ref_new(lm_Shared *initial);
lm_AtomicRef *lm_atomic_ref_empty(void);
bool lm_atomic_ref_ready(lm_AtomicRef *const *self);
void lm_atomic_ref_read(lm_AtomicRef *handle, void *out, size_t size);
lm_Shared *lm_atomic_ref_load(lm_AtomicRef *const *self);
void lm_atomic_ref_store(lm_AtomicRef *const *self, lm_Shared *value);
lm_Shared *lm_atomic_ref_swap(lm_AtomicRef *const *self, lm_Shared *value);
bool lm_atomic_ref_compare(lm_AtomicRef *const *self, lm_Shared *expected,
                           lm_Shared *value);

typedef struct lm_Atomic lm_Atomic;
typedef struct lm_Channel lm_Channel;
void lm_once_enter(lm_Channel *gate);
lm_Task *lm_parallel(lm_TaskWork work, const void *input, size_t inputWidth,
                     size_t outputWidth);
/* Launch a separate scheduler. Only the typed adapter and its checked
 * input cross to the new thread. The result task stays on the parent. */
lm_Task *lm_thread_start(lm_TaskWork work, const void *input, size_t inputWidth,
                         size_t outputWidth);
int64_t lm_thread_id(void);
void lm_worker_cancel(void *job);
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
bool lm_channel_wait_send(lm_Channel *const *self, int64_t value);
bool lm_channel_wait_receive(lm_Channel *const *self, int64_t *out);
bool lm_channel_closed(lm_Channel *const *self);
int64_t lm_channel_size(lm_Channel *const *self);
void lm_channel_cancel_wait(lmk_Task *task);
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
lm_Cancellation *lm_h2_token(void *session, int64_t id);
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
/* Each tick is a fresh subscription to the same loop-owned timer. */
lm_IO *lm_timer_start(int64_t delay, int64_t repeat);
lm_Task *lm_timer_next(lm_IO *const *self);
void lm_timer_reset(lm_IO *const *self, int64_t delay, int64_t repeat);
void lm_timer_stop(lm_IO *const *self);
void lm_timer_again(lm_IO *const *self);
void lm_timer_set_repeat(lm_IO *const *self, int64_t repeat);
int64_t lm_timer_repeat(lm_IO *const *self);
int64_t lm_timer_due(lm_IO *const *self);
bool lm_timer_active(lm_IO *const *self);
void lm_uv_error(int status);
/* One subscription per task, with cancellation through close. */
lm_Task *lm_loop_idle(void);
lm_Task *lm_loop_prepare(void);
lm_Task *lm_loop_check(void);
lm_Task *lm_loop_poll(int64_t fd, int64_t interests);
uint64_t lm_loop_now(void);
uint64_t lm_loop_idle_time(void);
lmk_Array lm_loop_types(void);
int64_t lm_loop_timeout(void);
int64_t lm_loop_descriptor(void);
int64_t lm_loop_handles(void);
/* Owner-loop snapshots. Counts are instantaneous except elapsed turns. */
int64_t lm_loop_parked(void);
int64_t lm_loop_runnable(void);
int64_t lm_loop_stack_bytes(void);
int64_t lm_loop_cached_stacks(void);
uint64_t lm_loop_time_slices(void);
lm_Task *lm_entropy(int64_t count);
/* File metadata, streaming directories and path operations. */
lm_Task *lm_fs_fstat(lm_IO *const *self);
lm_Task *lm_fs_fdatasync(lm_IO *const *self);
lm_Task *lm_fs_fchmod(lm_IO *const *self, int64_t mode);
lm_Task *lm_fs_fchown(lm_IO *const *self, int64_t uid, int64_t gid);
lm_Task *lm_fs_futime(lm_IO *const *self, int64_t accessed, int64_t modified);
lm_Task *lm_fs_sendfile(lm_IO *const *self, lm_IO *target, int64_t offset, int64_t length);
lm_Task *lm_fs_mkstemp(lmk_String path);
lm_Task *lm_fs_opendir(lmk_String path);
lm_Task *lm_fs_readdir(lm_IO *const *self, int64_t capacity);
lm_Task *lm_fs_closedir(lm_IO *const *self);
lm_Task *lm_fs_lstat(lmk_String path);
lm_Task *lm_fs_statfs(lmk_String path);
lm_Task *lm_fs_realpath(lmk_String path);
lm_Task *lm_fs_readlink(lmk_String path);
lm_Task *lm_fs_link(lmk_String path, lmk_String destination);
lm_Task *lm_fs_symlink(lmk_String path, lmk_String destination);
lm_Task *lm_fs_mkdtemp(lmk_String path);
lm_Task *lm_fs_access(lmk_String path, int64_t mode);
lm_Task *lm_fs_chmod(lmk_String path, int64_t mode);
lm_Task *lm_fs_chown(lmk_String path, int64_t uid, int64_t gid);
lm_Task *lm_fs_lchown(lmk_String path, int64_t uid, int64_t gid);
lm_Task *lm_fs_utime(lmk_String path, int64_t accessed, int64_t modified);
lm_Task *lm_fs_lutime(lmk_String path, int64_t accessed, int64_t modified);
int64_t lm_stat_mode(lm_IO *const *self);
int64_t lm_stat_device(lm_IO *const *self);
int64_t lm_stat_inode(lm_IO *const *self);
int64_t lm_stat_links(lm_IO *const *self);
int64_t lm_stat_uid(lm_IO *const *self);
int64_t lm_stat_gid(lm_IO *const *self);
int64_t lm_stat_accessed(lm_IO *const *self);
int64_t lm_stat_changed(lm_IO *const *self);
int64_t lm_stat_created(lm_IO *const *self);
int64_t lm_stat_blocks(lm_IO *const *self);
int64_t lm_stat_block_size(lm_IO *const *self);
bool lm_stat_symlink(lm_IO *const *self);
uint64_t lm_space_bsize(lm_IO *const *self);
uint64_t lm_space_blocks(lm_IO *const *self);
uint64_t lm_space_bfree(lm_IO *const *self);
uint64_t lm_space_bavail(lm_IO *const *self);
uint64_t lm_space_files(lm_IO *const *self);
uint64_t lm_space_ffree(lm_IO *const *self);
uint64_t lm_space_type(lm_IO *const *self);
/* Immediate network and terminal controls. */
void lm_tcp_no_delay(lm_IO *const *self, bool enabled);
void lm_tcp_keepalive(lm_IO *const *self, bool enabled, int64_t seconds);
void lm_tcp_accepts(lm_IO *const *self, bool enabled);
int64_t lm_socket_send_size(lm_IO *const *self);
int64_t lm_socket_receive_size(lm_IO *const *self);
void lm_socket_send_buffer(lm_IO *const *self, int64_t bytes);
void lm_socket_receive_buffer(lm_IO *const *self, int64_t bytes);
bool lm_stream_readable(lm_IO *const *self);
bool lm_stream_writable(lm_IO *const *self);
int64_t lm_stream_queued(lm_IO *const *self);
int64_t lm_stream_try_write(lm_IO *const *self, lmk_String data);
void lm_udp_disconnect(lm_IO *const *self);
int64_t lm_udp_queued(lm_IO *const *self);
int64_t lm_udp_pending(lm_IO *const *self);
void lm_udp_broadcast(lm_IO *const *self, bool enabled);
void lm_udp_ttl(lm_IO *const *self, int64_t hops);
void lm_udp_loop(lm_IO *const *self, bool enabled);
void lm_udp_multicast_ttl(lm_IO *const *self, int64_t hops);
void lm_udp_interface(lm_IO *const *self, lmk_String address);
void lm_udp_membership(lm_IO *const *self, lmk_String group, lmk_String address, lmk_String source,
                       bool join);
int64_t lm_udp_try_send(lm_IO *const *self, lmk_String data);
int64_t lm_udp_try_send_to(lm_IO *const *self, lmk_String data, lmk_String address, int64_t port);
lmk_String lm_pipe_local(lm_IO *const *self);
lmk_String lm_pipe_peer(lm_IO *const *self);
void lm_pipe_permissions(lm_IO *const *self, bool read, bool write);
int64_t lm_tty_columns(lm_IO *const *self);
int64_t lm_tty_rows(lm_IO *const *self);
/* Unconnected workers use sendTo, never mutate a shared socket's peer. */
lm_Task *lm_udp_bind_shared(lmk_String address, int64_t port, bool ipv6Only);
lm_Task *lm_udp_bind_flags(lmk_String address, int64_t port, bool reuseAddress,
                           bool ipv6Only, bool reusePort);
lm_Task *lm_udp_bind_options(lmk_String address, int64_t port, bool reuse, bool ipv6Only);
/* Additive entry point. Existing generated programs keep their original arity. */
lm_Task *lm_tcp_listen_flags(lmk_String address, int64_t port, int64_t backlog,
                             bool ipv6Only, bool reusePort);
lm_Task *lm_tcp_listen_options(lmk_String address, int64_t port, int64_t backlog, bool ipv6Only);
lmk_String lm_udp_local_name(lm_IO *const *self);
int64_t lm_udp_local_port(lm_IO *const *self);
lmk_String lm_udp_peer_name(lm_IO *const *self);
int64_t lm_udp_peer_port(lm_IO *const *self);
lmk_Array lm_pipe_pair(void);
void lm_tcp_reset(lm_IO *const *self);
/* Copied system snapshots and process controls. */
typedef struct lm_Host lm_Host;
lmk_String lm_cwd(void);
lmk_String lm_executable(void);
lmk_String lm_home(void);
lmk_String lm_temp(void);
lmk_String lm_hostname(void);
lmk_String lm_uv_version(void);
void lm_chdir(lmk_String name);
lmk_Array lm_environment_entries(void);
lmk_String lm_os_name(void);
lmk_String lm_os_release(void);
lmk_String lm_os_version(void);
lmk_String lm_os_machine(void);
double lm_uptime(void);
lmk_Array lm_load_average(void);
uint64_t lm_available_memory(void);
/* Serialize synchronous accesses to the process environment. Never
 * suspend a Landmark task while holding this lock. */
void lm_environment_lock(void);
void lm_environment_unlock(void);
int64_t lm_parallelism(void);
/* Reserve one CPU when possible. Bound before subtraction so even an
 * unavailable CPU count or a very large host has a defined result. */
static inline int lm_default_pool_size(int64_t cpus) {
  return cpus <= 5 ? 4 : cpus >= 65 ? 64 : (int)cpus - 1;
}
lmk_Array lm_cpus(void);
lmk_Array lm_interfaces(void);
lmk_String lm_interface_name(int64_t index);
lmk_String lm_interface_id(int64_t index);
lm_Host *lm_current_user(void);
lm_Host *lm_user_info(int64_t uid);
lm_Host *lm_group_info(int64_t gid);
lm_Host *lm_resource_usage(void);
lm_Host *lm_loop_metrics(void);
int64_t lm_process_id(void);
int64_t lm_process_parent(void);
uint64_t lm_resident_memory(void);
lmk_String lm_process_title(void);
void lm_set_title(lmk_String title);
void lm_signal_send(int64_t pid, int64_t number);
int64_t lm_priority(int64_t pid);
void lm_set_priority(int64_t pid, int64_t priority);
int64_t lm_current_cpu(void);
int64_t lm_thread_priority(void);
void lm_thread_set_priority(int64_t value);
lmk_Array lm_affinity(void);
void lm_set_affinity(lmk_Array mask);
lmk_String lm_env_value(lm_Host *const *self);
lmk_String lm_env_name(lm_Host *const *self);
uint64_t lm_cpu_time_irq(lm_Host *const *self);
uint64_t lm_cpu_time_idle(lm_Host *const *self);
uint64_t lm_cpu_time_sys(lm_Host *const *self);
uint64_t lm_cpu_time_nice(lm_Host *const *self);
uint64_t lm_cpu_time_user(lm_Host *const *self);
int64_t lm_cpu_speed(lm_Host *const *self);
lmk_String lm_cpu_model(lm_Host *const *self);
lmk_Array lm_net_mac(lm_Host *const *self);
bool lm_net_local(lm_Host *const *self);
lmk_String lm_net_mask(lm_Host *const *self);
lmk_String lm_net_address(lm_Host *const *self);
lmk_String lm_net_name(lm_Host *const *self);
int64_t lm_user_gid(lm_Host *const *self);
int64_t lm_user_uid(lm_Host *const *self);
lmk_String lm_user_shell(lm_Host *const *self);
lmk_String lm_user_home(lm_Host *const *self);
lmk_String lm_user_name(lm_Host *const *self);
lmk_Array lm_user_members(lm_Host *const *self);
uint64_t lm_metrics_events_waiting(lm_Host *const *self);
uint64_t lm_metrics_events(lm_Host *const *self);
uint64_t lm_metrics_loop_count(lm_Host *const *self);
uint64_t lm_usage_ru_isrss(lm_Host *const *self);
uint64_t lm_usage_ru_idrss(lm_Host *const *self);
uint64_t lm_usage_ru_ixrss(lm_Host *const *self);
uint64_t lm_usage_ru_msgrcv(lm_Host *const *self);
uint64_t lm_usage_ru_msgsnd(lm_Host *const *self);
uint64_t lm_usage_ru_nswap(lm_Host *const *self);
uint64_t lm_usage_ru_nsignals(lm_Host *const *self);
uint64_t lm_usage_ru_nivcsw(lm_Host *const *self);
uint64_t lm_usage_ru_nvcsw(lm_Host *const *self);
uint64_t lm_usage_ru_oublock(lm_Host *const *self);
uint64_t lm_usage_ru_inblock(lm_Host *const *self);
uint64_t lm_usage_ru_majflt(lm_Host *const *self);
uint64_t lm_usage_ru_minflt(lm_Host *const *self);
uint64_t lm_usage_ru_maxrss(lm_Host *const *self);
uint64_t lm_usage_ru_stime(lm_Host *const *self);
uint64_t lm_usage_ru_utime(lm_Host *const *self);
int64_t lm_child_pid(lm_Child *const *self);
void lm_child_signal(lm_Child *const *self, int64_t number);
/* Borrowed descriptors and IPC endpoints. */
int64_t lm_descriptor(lm_IO *const *self);
lm_IO *lm_tcp_from_fd(int64_t fd);
lm_IO *lm_udp_from_fd(int64_t fd);
lm_IO *lm_pipe_from_fd(int64_t fd, bool ipc);
lm_IO *lm_file_from_fd(int64_t fd);
int64_t lm_pipe_pending(lm_IO *const *self);
bool lm_pipe_pending_tcp(lm_IO *const *self);
lm_IO *lm_pipe_take_tcp(lm_IO *const *self);
lm_IO *lm_pipe_take_pipe(lm_IO *const *self, bool ipc);
lm_Task *lm_pipe_pass_async(lm_IO *const *self, lm_IO *other, lmk_String data);
int64_t lm_pipe_pass(lm_IO *const *self, lm_IO *other, lmk_String data);
lmk_Array lm_ipc_pair(void);
lmk_Array lm_pipe_one_way(void);
int64_t lm_unix_ns(void);
/* Only std:net/tls can construct these arena-owned provider handles.
 * No OpenSSL types or headers are needed by generated translation units. */
void *lm_tls_profile(bool server, int64_t version, lmk_String trust, lmk_String chain,
                     lmk_String key, lmk_String protocols);
void *lm_tls_session(void *profile, lmk_String name, bool numeric);
bool lm_tls_handshake(void *session);
void lm_tls_feed(void *session, lmk_String input);
lmk_String lm_tls_drain(void *session);
lmk_String lm_tls_read(void *session, int64_t capacity);
bool lm_tls_eof(void *session);
int64_t lm_tls_write(void *session, lmk_String data, int64_t offset);
void lm_tls_shutdown(void *session);
lmk_String lm_tls_version(void *session);
lmk_String lm_tls_cipher(void *session);
lmk_String lm_tls_protocol(void *session);
void lm_tls_close(void *session);

/* Unsafe native-module boundary. Symbol addresses are valid only while open. */
typedef struct lm_Library lm_Library;
lm_Library *lm_library_open(lmk_String path);
void *lm_library_symbol(lm_Library *const *self, lmk_String name);
void lm_library_close(lm_Library *const *self);

lm_Task *lm_tcp_listen(lmk_String address, int64_t port, int64_t backlog);
lm_Task *lm_tcp_accept(lm_IO *const *self);
int64_t lm_io_local_port(lm_IO *const *self);
void lm_io_close(lm_IO *const *self);
lm_Task *lm_tcp_connect(lmk_String address, int64_t port);
/* Exclusive, immediately awaited TCP operations on the current task. */
lm_IO *lm_tcp_accept_session(lm_IO *const *self);
int64_t lm_tcp_read_until(lm_IO *const *self, lmk_Array bytes, int64_t start, int64_t deadline);
int64_t lm_tcp_write_until(lm_IO *const *self, lmk_String data, int64_t deadline);
void lm_tcp_shutdown_until(lm_IO *const *self, int64_t deadline);
/* Terminal operation for a protocol that owns both directions of the socket. */
void lm_tcp_discard_pending(lm_IO *const *self);
void lm_tcp_finish_session(lm_IO *const *self, int64_t deadline);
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
lmk_String lm_io_local_address(lm_IO *const *self);
lmk_String lm_file_path(lm_IO *const *self);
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
