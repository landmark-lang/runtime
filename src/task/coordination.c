#include "result.h"

/* All list operations run on the loop thread. A listener is retained by
 * its producer until publication. No event can interleave with registration. */
static void on_completion(lm_Task *task, void (*notify)(lm_Task *, void *),
                          void *context) {
  lm_Task *source = lm_source(task);
  if (!source)
    lm_fail("Unassigned task");
  if (lm_task_completed(&source)) {
    notify(source, context);
    return;
  }
  // The source owns the registration until publication, even if the
  // installing call has already left its own frame.
  lmk_Lifetime *owner=lm_region_of(context);
  // A manual result may never publish. A registration in its own
  // arena already shares its lifetime and must not pin itself forever.
  if (source->manual && owner == source->region)
    owner = NULL;
  lm_region_retain(owner);
  lm_Listener *link = lmk_chunk_alloc(source->region,sizeof(*link),0);
  *link = (lm_Listener){source->listeners, notify, context, owner};
  source->listeners = link;
}

typedef struct Binding {
  struct Binding *next, **link;
  lm_Task *task;
  lmk_Lifetime *tokenOwner;
} Binding;

struct lm_Cancellation {
  lmk_Runtime *owner;
  Binding *head;
  bool requested;
};

lm_Cancellation *lm_cancel_source(void) {
  lm_Cancellation *token = lm_new_block(sizeof(*token));
  token->owner = lmk_task_current()->runtime;
  return token;
}

lm_Cancellation *lm_cancel_token(lm_Cancellation *const *self) {
  if (!self || !*self || (*self)->owner != lmk_task_current()->runtime)
    lm_fail("Invalid cancellation source");
  return *self;
}

bool lm_cancel_requested(lm_Cancellation *const *self) {
  return lm_cancel_token(self)->requested;
}

/* Completed children must not accumulate in long-lived cancellation
 * sources. link points to the list slot that currently owns this binding. */
static void unbind(lm_Task *task, void *context) {
  (void)task;
  Binding *entry = context;
  if (!entry->link)
    return;
  *entry->link = entry->next;
  if (entry->next)
    entry->next->link = entry->link;
  entry->link = NULL;
  entry->next = NULL;
  entry->task = NULL;
  lm_region_release(entry->tokenOwner);
}

static void discard_binding(void *context) {
  unbind(NULL, context);
}

static void discard_token(void *context) {
  lm_Cancellation *token = context;
  while (token->head)
    unbind(NULL, token->head);
}

bool lm_cancel_request(lm_Cancellation *const *self) {
  lm_Cancellation *token = lm_cancel_token(self);
  if (token->requested)
    return false;
  token->requested = true;
  while (token->head) {
    lm_Task *task = token->head->task;
    unbind(task, token->head);
    lm_task_cancel(&task);
  }
  return true;
}

lm_Task *lm_cancel_bind(lm_Task *const *self, lm_Cancellation *token) {
  lm_cancel_token(&token);
  lm_Task *task = *self;
  if (!task)
    lm_fail("Unassigned task");
  if (token->requested)
    lm_task_cancel(self);
  else if (!lm_task_completed(self)) {
    // Bind the underlying result. An outcome view can retire before it does.
    lm_Task *source = lm_source(task);
    Binding *entry = lmk_chunk_alloc(source->region, sizeof(*entry), 0);
    lmk_Lifetime *owner=lm_region_of(token);
    if (source->manual) {
      // Either side may be abandoned without publication. Unlink on
      // whichever arena retires first so neither pins the other.
      lmk_alloc_getChunk(token)->valueDrop = discard_token;
      lmk_alloc_getChunk(entry)->valueDrop = discard_binding;
      owner = NULL;
    } else {
      lm_region_retain(owner);
    }
    *entry = (Binding){token->head, &token->head, source, owner};
    if (token->head)
      token->head->link = &entry->next;
    token->head = entry;
    on_completion(task, unbind, entry);
  }
  return task;
}

void lm_cancel_checkpoint(lm_Cancellation *const *self) {
  if (!lmk_task_current()->cleanupDepth && lm_cancel_requested(self))
    lm_propagate(NULL, LM_AWAIT_TARGET_CANCELLED);
}

typedef struct Job {
  struct Job *next;
  lm_Group *group;
  lm_Task *task;
  bool started;
} Job;

struct lm_Group {
  lmk_Runtime *owner;
  Job *head, *tail, *queued;
  lm_Task *first;
  size_t limit, active, count, width;
  bool sealed, racing, cancelling;
};

lm_Group *lm_group_new(int64_t limit) {
  if (limit <= 0 || (uint64_t)limit > SIZE_MAX)
    lm_fail("Task group requires a positive concurrency limit");
  lm_Group *group = lm_new_block(sizeof(*group));
  group->owner = lmk_task_current()->runtime;
  group->limit = (size_t)limit;
  return group;
}

static void check_group(lm_Group *group) {
  if (!group || group->owner != lmk_task_current()->runtime)
    lm_fail("Invalid task group");
}

static void dispatch(lm_Group *group) {
  while (!group->cancelling && group->queued && group->active < group->limit) {
    Job *job = group->queued;
    group->queued = job->next;
    if (lm_task_completed(&job->task))
      continue;
    group->active++;
    job->started = true;
    lm_start_task(job->task);
  }
}

void lm_group_cancel(lm_Group *const *self) {
  lm_Group *group = *self;
  check_group(group);
  if (group->cancelling)
    return;
  group->cancelling = true;
  for (Job *job = group->head; job; job = job->next)
    lm_task_cancel(&job->task);
}

/* close is a lexical cleanup boundary. Results remain available through
 * the original handles. Do not turn a child's failure or cancellation into
 * a replacement for an error already unwinding in the parent. */
void lm_group_close(lm_Group *const *self) {
  lm_Group *group = *self;
  check_group(group);
  group->sealed = true;
  lmk_Task *task = lmk_task_current();
  lm_Task *parent = task->landmarkHandle;
  if (parent)
    parent->drainingGroup = group;
  if (task->cancellationRequested)
    lm_group_cancel(&group);
  lm_Cleanup cleanup = lm_cleanup_enter();
  for (Job *job = group->head; job; job = job->next)
    lm_await_discard(job->task);
  lm_cleanup_exit(cleanup);
  if (parent)
    parent->drainingGroup = NULL;
}

static void finished(lm_Task *task, void *context) {
  Job *job = context;
  lm_Group *group = job->group;
  if (job->started)
    group->active--;
  if (!group->first)
    group->first = task;
  if (group->racing)
    lm_group_cancel(&group);
  dispatch(group);
}

lm_Task *lm_group_spawn(lm_Group *group, lm_TaskWork work, void *capture,
                        size_t width) {
  check_group(group);
  if (group->sealed || group->cancelling)
    lm_fail("Task group is closed");
  Job *job = lm_new_block(sizeof(*job));
  lm_region_hold(lm_region_of(group),job);
  lm_region_hold(lm_destination(),group);
  job->group = group;
  job->task = lm_prepare_task(work, capture, width);
  on_completion(job->task, finished, job);
  if (group->tail)
    group->tail->next = job;
  else
    group->head = job;
  group->tail = job;
  if (!group->queued)
    group->queued = job;
  group->count++;
  dispatch(group);
  return job->task;
}

/* A cancelled join still owns its children. Mask cancellation during the
 * drain so a deferred close or another suspending cleanup can finish. */
static void join_group(void *capture, void *out) {
  lm_Group *group = capture;
  size_t width = group->width;
  lmk_Array *values = out;
  if (!group->racing)
    *values = lm_array(NULL, group->count, width);
  size_t i = 0;
  lm_Task *failed = NULL;
  lm_AwaitStatus failure = LM_AWAIT_READY;
  for (Job *job = group->head; job; job = job->next, i++) {
    void *slot = group->racing ? NULL : lm_at(*values, i, width);
    lm_AwaitStatus status = lm_await_into(job->task, slot, width);
    if (status == LM_AWAIT_CALLER_CANCELLED) {
      lm_group_cancel(&group);
      lm_Cleanup cleanup = lm_cleanup_enter();
      for (; job; job = job->next)
        lm_await_discard(job->task);
      lm_cleanup_exit(cleanup);
      return;
    }
    if (status != LM_AWAIT_READY && !failed) {
      failure = status;
      failed = job->task;
    }
  }
  if (group->racing)
    lm_propagate(group->first, lm_await_into(group->first, out, width));
  else if (failed)
    lm_propagate(failed, failure);
}

static lm_Task *seal(lm_Group *group, bool race, size_t width) {
  check_group(group);
  if (group->sealed)
    lm_fail("Task group already joined");
  if (race && !group->head)
    lm_fail("Cannot race an empty task group");
  group->sealed = true;
  group->racing = race;
  if (race && group->first)
    lm_group_cancel(&group);
  lm_Task *result = lm_spawn(
      join_group, group, race ? group->head->task->width : sizeof(lmk_Array));
  result->drainOnCancel = true;
  group->width = race ? group->head->task->width : width;
  return result;
}

lm_Task *lm_group_all(lm_Group *group, size_t width) {
  return seal(group, false, width);
}
lm_Task *lm_group_race(lm_Group *const *self) { return seal(*self, true, 0); }

typedef struct Deadline {
  lm_Task *target, *timer, *winner;
} Deadline;

static void decide(lm_Task *source, void *context) {
  Deadline *pair = context;
  if (pair->winner)
    return;
  pair->winner = source;
  lm_task_cancel(source == pair->timer ? &pair->target : &pair->timer);
}

static void timed(void *capture, void *out) {
  Deadline *pair = capture;
  lm_AwaitStatus result = lm_await_into(pair->target, out, pair->target->width);
  if (result == LM_AWAIT_CALLER_CANCELLED) {
    lm_task_cancel(&pair->target);
    lm_task_cancel(&pair->timer);
  }
  lm_Cleanup cleanup = lm_cleanup_enter();
  lm_await_discard(pair->target);
  lm_AwaitStatus timer = lm_await_discard(pair->timer);
  lm_cleanup_exit(cleanup);
  if (lm_task_should_cancel())
    return;
  if (pair->winner == pair->timer) {
    if (timer != LM_AWAIT_READY)
      lm_propagate(pair->timer, timer);
    else
      lm_raise(lm_text("Task deadline expired", 21), lm_text("", 0),
               lm_text("ETIMEDOUT", 9));
  } else
    lm_propagate(pair->target, result);
}

lm_Task *lm_timeout(lm_Task *const *self, int64_t milliseconds) {
  if (!self || !*self)
    lm_fail("Unassigned task");
  Deadline *pair = lm_new_block(sizeof(*pair));
  pair->target = *self;
  lm_region_hold(lm_destination(),*self);
  pair->timer = lm_sleep(milliseconds);
  on_completion(pair->target, decide, pair);
  on_completion(pair->timer, decide, pair);
  lm_Task *result = lm_spawn(timed, pair, pair->target->width);
  result->drainOnCancel = true;
  return result;
}

int64_t lm_monotonic_ms(void) { return (int64_t)(uv_hrtime() / 1000000); }

/* The event loop cannot take a blocking OS mutex around user code. Pass
 * ownership directly to the oldest waiter before scheduling it, so a new
 * arrival cannot steal the permit. The waiting frame retains the lock across park. */
struct lm_Mutex {
  lmk_Runtime *loop;
  lmk_Task *owner, *head, *tail;
};

lm_Mutex *lm_mutex_new(void) {
  lm_Mutex *lock = lm_new_block(sizeof(*lock));
  lock->loop = lmk_task_current()->runtime;
  return lock;
}

void lm_mutex_detach(lmk_Task *task) {
  lm_Mutex *lock = task->waitingMutex;
  if (task->prevWaiter)
    task->prevWaiter->nextWaiter = task->nextWaiter;
  else
    lock->head = task->nextWaiter;
  if (task->nextWaiter)
    task->nextWaiter->prevWaiter = task->prevWaiter;
  else
    lock->tail = task->prevWaiter;
  task->waitingMutex = NULL;
  task->prevWaiter = task->nextWaiter = NULL;
  lmk_runtime_enqueue(lock->loop, task);
}

void lm_mutex_release(lm_Mutex *const *self) {
  lm_Mutex *lock = *self;
  if (!lock || lock->owner != lmk_task_current())
    lm_fail("Mutex released by non-owner");
  lock->owner = lock->head;
  if (lock->owner)
    lm_mutex_detach(lock->owner);
}

/* Mutexes and conditions share the cancellation path. The task can
 * occupy only one wait list, and detach always clears both links. */
static void park_waiter(lm_Mutex *lock, lmk_Task *task) {
  task->waitingMutex = lock;
  task->prevWaiter = lock->tail;
  if (lock->tail)
    lock->tail->nextWaiter = task;
  else
    lock->head = task;
  lock->tail = task;
  // Entry and finalizer tasks have no result handle. Account for their
  // waits too, so an orphaned condition diagnoses a stalled loop.
  lock->loop->schedulerState.pendingResults++;
  lmk_task_park();
  lock->loop->schedulerState.pendingResults--;
}

void lm_mutex_acquire(lm_Mutex *const *self) {
  lm_Mutex *lock = *self;
  lmk_Task *task = lmk_task_current();
  if (!lock || lock->loop != task->runtime)
    lm_fail("Invalid mutex");
  if (lock->owner == task)
    lm_fail("Recursive mutex acquisition");
  if (!lock->owner) {
    lock->owner = task;
    return;
  }
  park_waiter(lock, task);
  // Cancellation may race the handoff, before the generated defer exists.
  if (lm_task_should_cancel() && lock->owner == task)
    lm_mutex_release(self);
}

/* Conditions use the intrusive queue without assigning a mutex owner.
 * Checking the generation and parking are atomic on this event loop.
 * No task runs user code during a broadcast. */
struct lm_Condition {
  lm_Mutex waiters;
  int64_t generation;
};

lm_Condition *lm_condition_new(void) {
  lm_Condition *event = lm_new_block(sizeof(*event));
  *event = (lm_Condition){.waiters.loop = lmk_task_current()->runtime};
  return event;
}

static lm_Condition *condition(lm_Condition *const *self) {
  if (!self || !*self || (*self)->waiters.loop != lmk_task_current()->runtime)
    lm_fail("Invalid condition");
  return *self;
}

int64_t lm_condition_generation(lm_Condition *const *self) {
  return condition(self)->generation;
}

void lm_condition_wait(lm_Condition *const *self, int64_t observed) {
  lm_Condition *event = condition(self);
  if (observed == event->generation)
    park_waiter(&event->waiters, lmk_task_current());
}

void lm_condition_notify_all(lm_Condition *const *self) {
  lm_Condition *event = condition(self);
  event->generation = event->generation == INT64_MAX ? 0 : event->generation + 1;
  while (event->waiters.head)
    lm_mutex_detach(event->waiters.head);
}

/* Reuse the same FIFO handoff and cancellation path as withLock without
 * allocating a closure for every channel operation. Nonblocking callers
 * may proceed only if no other task has reserved the next turn. */
void lm_admit(lm_Mutex *gate) { lm_mutex_acquire(&gate); }
void lm_depart(lm_Mutex *gate) { lm_mutex_release(&gate); }
bool lm_may_enter(lm_Mutex *gate) {
  if (!gate || gate->loop != lmk_task_current()->runtime)
    lm_fail("Invalid admission gate");
  return !gate->owner || gate->owner == lmk_task_current();
}
