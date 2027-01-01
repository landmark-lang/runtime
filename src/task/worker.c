#include "result.h"
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

/* Only the loop thread touches task handles and arena storage. The
 * worker sees a private copy of its input and a private output buffer.
 * uv's after-work callback is the handoff back to the loop, including
 * when cancellation arrives after a job has started. */
typedef struct {
  uv_work_t request;
  lm_TaskWork work;
  atomic_bool cancelled;
  lmk_Task *waiter;
  jmp_buf trap;
  const char *failure;
  void *input, *output;
} Worker;

typedef struct {
  lm_TaskWork work;
  void *input;
  size_t inputWidth, outputWidth;
} Submission;

static _Thread_local Worker *running;

bool lm_worker_cancelled(void) {
  return running && atomic_load_explicit(&running->cancelled, memory_order_relaxed);
}

/* A worker has no scheduler stack or application panic handler. Only the
 * compiler-checked scalar entry point can run here. Report its trap on
 * the owner thread once libuv has released the job. */
void lm_worker_trap(const char *message) {
  if (!running)
    return;
  running->failure = message;
  longjmp(running->trap, 1);
}

static void compute(uv_work_t *request) {
  Worker *job = request->data;
  running = job;
  if (!setjmp(job->trap) && !lm_worker_cancelled())
    job->work(job->input, job->output);
  running = NULL;
}

static void resume_worker(uv_work_t *request, int status) {
  Worker *job = request->data;
  lmk_Task *task = job->waiter;
  lm_Task *handle = task->landmarkHandle;
  handle->worker = NULL;
  if (status && status != UV_ECANCELED)
    job->failure = uv_strerror(status);
  lmk_runtime_enqueue(task->runtime, task);
}

void lm_worker_cancel(void *context) {
  Worker *job = context;
  atomic_store_explicit(&job->cancelled, true, memory_order_relaxed);
  // EBUSY means the worker already started. Loop checkpoints observe the flag.
  (void)uv_cancel((uv_req_t *)&job->request);
}

static void submit(void *capture, void *out) {
  Submission *spec = capture;
  lmk_Task *task = lmk_task_current();
  lm_Task *handle = task->landmarkHandle;
  Worker *job = calloc(1, sizeof(*job));
  if (!job)
    lm_fail("Cannot allocate worker");
  job->input = malloc(spec->inputWidth);
  job->output = calloc(1, spec->outputWidth);
  if (!job->input || !job->output)
    lm_fail("Cannot allocate worker buffers");
  memcpy(job->input, spec->input, spec->inputWidth);
  atomic_init(&job->cancelled, false);
  job->work = spec->work;
  job->waiter = task;
  job->request.data = job;
  int status =
      uv_queue_work(task->runtime->loop, &job->request, compute, resume_worker);
  if (!status) {
    handle->worker = job;
    lmk_task_park();
    if (!lm_task_should_cancel() && !job->failure)
      memcpy(out, job->output, spec->outputWidth);
  }
  const char *failure = status ? uv_strerror(status) : job->failure;
  free(job->input);
  free(job->output);
  free(job);
  if (failure)
    lm_fail(failure);
}

lm_Task *lm_parallel(lm_TaskWork work, const void *input, size_t inputWidth,
                     size_t outputWidth) {
  Submission *spec = lm_new_block(sizeof(*spec));
  *spec = (Submission){work, lm_new_block(inputWidth), inputWidth, outputWidth};
  memcpy(spec->input, input, inputWidth);
  return lm_spawn(submit, spec, outputWidth);
}

/* The loop retains the handle arena. Workers only access the atomic payload. */
struct lm_Atomic {
  _Atomic int64_t value;
};
lm_Atomic *lm_atomic_new(int64_t value) {
  lm_Atomic *cell = lm_new_block(sizeof(*cell));
  atomic_init(&cell->value, value);
  return cell;
}
static lm_Atomic *checked(lm_Atomic *const *self) {
  if (!*self)
    lm_fail("Unassigned atomic");
  return *self;
}
int64_t lm_atomic_load(lm_Atomic *const *self) {
  return atomic_load(&checked(self)->value);
}
void lm_atomic_store(lm_Atomic *const *self, int64_t value) {
  atomic_store(&checked(self)->value, value);
}
int64_t lm_atomic_add(lm_Atomic *const *self, int64_t delta) {
  return atomic_fetch_add(&checked(self)->value, delta);
}
bool lm_atomic_compare(lm_Atomic *const *self, int64_t expected, int64_t value) {
  return atomic_compare_exchange_strong(&checked(self)->value, &expected, value);
}

/* A bounded multi-producer, multi-consumer ring. Uncontended transfers
 * need only a mutex and a slot. Allocate a wake handle only when a
 * resumable Landmark task would otherwise have to poll for progress. */
typedef struct lm_ChannelWait Wait;
typedef struct {
  Wait *first, *last;
} Queue;
struct lm_Channel {
  uv_mutex_t mutex;
  size_t head, count, capacity;
  bool closed;
  Queue readers, writers;
  int64_t values[];
};
struct lm_ChannelWait {
  uv_async_t wake;
  lm_Channel *channel;
  lmk_Task *task;
  Queue *queue;
  Wait *previous, *next;
  int64_t value;
  bool accepted;
};

static void release_channel(void *ptr) {
  lm_Channel *channel = ptr;
  uv_mutex_destroy(&channel->mutex);
}
lm_Channel *lm_channel_new(int64_t capacity) {
  if (capacity < 1 ||
      (uint64_t)capacity > (SIZE_MAX - sizeof(lm_Channel)) / sizeof(int64_t))
    lm_fail("Invalid channel capacity");
  lm_Channel *channel =
      lm_new_block(sizeof(*channel) + sizeof(int64_t) * (size_t)capacity);
  if (uv_mutex_init(&channel->mutex))
    lm_fail("Cannot initialize channel");
  channel->capacity = (size_t)capacity;
  lmk_alloc_getChunk(channel)->deallocator = release_channel;
  return channel;
}
static lm_Channel *acquire(lm_Channel *const *self) {
  if (!*self)
    lm_fail("Unassigned channel");
  uv_mutex_lock(&(*self)->mutex);
  return *self;
}

/* Exactly one of transfer, close or cancellation removes a waiter. The
 * mutex orders payload publication and prevents send racing uv_close. */
static void notify(Wait *wait, bool accepted) {
  Queue *q = wait->queue;
  if (wait->previous)
    wait->previous->next = wait->next;
  else
    q->first = wait->next;
  if (wait->next)
    wait->next->previous = wait->previous;
  else
    q->last = wait->previous;
  wait->queue = NULL;
  wait->accepted = accepted;
  uv_async_send(&wait->wake);
}

static void resume_channel(uv_handle_t *handle) {
  Wait *wait = handle->data;
  lmk_runtime_enqueue(wait->task->runtime, wait->task);
}
static void wake_channel(uv_async_t *wake) {
  Wait *wait = wake->data;
  uv_mutex_lock(&wait->channel->mutex);
  wait->task->waitingChannel = NULL;
  uv_mutex_unlock(&wait->channel->mutex);
  uv_close((uv_handle_t *)wake, resume_channel);
}
void lm_channel_cancel_wait(lmk_Task *task) {
  Wait *wait = task->waitingChannel;
  uv_mutex_lock(&wait->channel->mutex);
  if (wait->queue)
    notify(wait, false);
  uv_mutex_unlock(&wait->channel->mutex);
}

/* Called with the ring locked. Link the waiter before releasing the lock
 * so an opposite operation can never miss a newly parked participant. */
static bool park_channel(lm_Channel *ch, Queue *q, int64_t *value) {
  lmk_Task *task = lmk_task_current();
  if (lm_task_should_cancel()) {
    uv_mutex_unlock(&ch->mutex);
    return false;
  }
  Wait *wait = calloc(1, sizeof(*wait));
  if (!wait)
    abort();
  int status = uv_async_init(task->runtime->loop, &wait->wake, wake_channel);
  if (status) {
    uv_mutex_unlock(&ch->mutex);
    free(wait);
    lm_uv_error(status);
    return false;
  }
  wait->wake.data = wait;
  wait->task = task;
  wait->channel = ch;
  wait->queue = q;
  if (q == &ch->writers)
    wait->value = *value;
  wait->previous = q->last;
  if (q->last)
    q->last->next = wait;
  else
    q->first = wait;
  q->last = wait;
  task->waitingChannel = wait;
  uv_mutex_unlock(&ch->mutex);
  lmk_task_park();
  bool accepted = wait->accepted;
  if (accepted)
    *value = wait->value;
  free(wait);
  return accepted;
}

static bool send_value(lm_Channel *const *self, int64_t value, bool wait) {
  lm_Channel *ch = acquire(self);
  bool ok = !ch->closed && ch->count < ch->capacity;
  if (ok) {
    if (ch->readers.first) {
      ch->readers.first->value = value;
      notify(ch->readers.first, true);
    } else {
      ch->values[(ch->head + ch->count) % ch->capacity] = value;
      ch->count++;
    }
  } else if (wait && !ch->closed) {
    return park_channel(ch, &ch->writers, &value);
  }
  uv_mutex_unlock(&ch->mutex);
  return ok;
}

static bool receive_value(lm_Channel *const *self, int64_t *out, bool wait) {
  lm_Channel *ch = acquire(self);
  bool ok = ch->count != 0;
  if (ok) {
    *out = ch->values[ch->head];
    ch->head = (ch->head + 1) % ch->capacity;
    ch->count--;
    /* Fill the freed slot before admitting any newer writer. */
    if (ch->writers.first) {
      ch->values[(ch->head + ch->count) % ch->capacity] = ch->writers.first->value;
      ch->count++;
      notify(ch->writers.first, true);
    }
  } else if (wait && !ch->closed) {
    return park_channel(ch, &ch->readers, out);
  }
  uv_mutex_unlock(&ch->mutex);
  return ok;
}

bool lm_channel_send(lm_Channel *const *self, int64_t value) {
  return send_value(self, value, false);
}
bool lm_channel_receive(lm_Channel *const *self, int64_t *out) {
  return receive_value(self, out, false);
}
bool lm_channel_wait_send(lm_Channel *const *self, int64_t value) {
  return send_value(self, value, true);
}
bool lm_channel_wait_receive(lm_Channel *const *self, int64_t *out) {
  return receive_value(self, out, true);
}
int64_t lm_channel_receive_or(lm_Channel *const *self, int64_t fallback) {
  int64_t value;
  return lm_channel_receive(self, &value) ? value : fallback;
}
int64_t lm_channel_size(lm_Channel *const *self) {
  lm_Channel *ch = acquire(self);
  int64_t count = (int64_t)ch->count;
  uv_mutex_unlock(&ch->mutex);
  return count;
}
bool lm_channel_closed(lm_Channel *const *self) {
  lm_Channel *ch = acquire(self);
  bool closed = ch->closed;
  uv_mutex_unlock(&ch->mutex);
  return closed;
}
void lm_channel_close(lm_Channel *const *self) {
  lm_Channel *ch = acquire(self);
  ch->closed = true;
  while (ch->readers.first)
    notify(ch->readers.first, false);
  while (ch->writers.first)
    notify(ch->writers.first, false);
  uv_mutex_unlock(&ch->mutex);
}

/* OnceLock uses a private single-token channel as an async gate. Cancellation
 * can win after a direct handoff but before the caller installs its defer.
 * Return that token here, on the same side of the generated checkpoint. */
void lm_once_enter(lm_Channel *gate) {
  int64_t token;
  if (lm_channel_wait_receive(&gate, &token) && lm_task_should_cancel())
    lm_channel_send(&gate, token);
}
