#include "result.h"
#include <string.h>

typedef struct {
    lm_Task *source;
    lm_TaskSuccessWork success;
    lm_TaskCatchWork catch;
    void *callback;
} lm_ChainCapture;

static lmk_Task *current(void) {
    lmk_Task *task = lmk_task_current();
    if (!task || !task->resumable) lm_fail("Task operation outside a resumable task");
    return task;
}

static void publish_waiters(lm_Task *handle) {
    while (handle->head) {
        lmk_Task *waiter = handle->head;
        handle->head = waiter->nextWaiter;
        if (waiter->nextWaiter) waiter->nextWaiter->prevWaiter = NULL;
        waiter->nextWaiter = NULL;
        waiter->prevWaiter = NULL;
        waiter->waitingFor = NULL;
        waiter->waitingHandle = NULL;
        waiter->waitResource = NULL;
        lmk_runtime_enqueue(handle->owner, waiter);
    }
    handle->tail = NULL;
    while (handle->listeners) {
        lm_Listener *listener=handle->listeners;
        handle->listeners=listener->next;
        listener->notify(handle, listener->context);
        lm_region_release(listener->owner);
    }
}

/* Only the producer publishes. A request never releases a scheduler slot,
 * publishes a partially written value or wakes observers before cleanup. */
static void run(lmk_Task *task, void *data) {
    lm_Task *result = data;
    void *storage = NULL;
    if (!result->cancellationRequested || result->drainOnCancel) {
        result->state = LM_TASK_RUNNING;
        storage = lm_new_block(result->width);
        result->work(result->capture, storage);
    }
    if (result->owner->isolated) {
        if (result->previousProducer)
            result->previousProducer->nextProducer = result->nextProducer;
        else
            result->owner->producers = result->nextProducer;
        if (result->nextProducer)
            result->nextProducer->previousProducer = result->previousProducer;
        result->previousProducer = result->nextProducer = NULL;
    }
    result->capture = NULL;
    result->producer = NULL;
    if (result->cancellationRequested || task->cancellationRequested) {
        result->state = LM_TASK_CANCELLED;
        result->cancellationRequested = true;
        result->completion.state = lmk_CompleterCancelled;
    } else if (task->awaitError || atomic_load(&task->exceptionFlag)) {
        result->state = LM_TASK_FAILED;
        /* The result retains the error after its producer is recycled. */
        result->error = task->awaitError ? task->awaitError : task->exception;
        result->completion.state = lmk_CompleterCancelled;
    } else {
        result->state = LM_TASK_COMPLETED;
        lmk_completer_resolve(&result->completion, storage);
    }
    result->owner->schedulerState.pendingResults--;
    publish_waiters(result);
    // The scheduler retains the submission lifetime through publication.
    lm_region_release(result->region);
    // The scheduler pin can be the final owner of an abandoned submission.
    // Release it while the producer can still suspend in a value destructor.
    // Nothing below this point may access the published result again.
    lmk_Lifetime *submission=task->localLifetime;
    task->localLifetime=NULL;
    task->landmarkHandle=NULL;
    task->awaitError=NULL;
    task->exception=NULL;
    task->propagating=false;
    atomic_store(&task->exceptionFlag,false);
    lmk_lifetime_unpin(submission);
    lmk_task_complete(task);
}

static lm_Task *new_result(size_t width) {
    if (!width) lm_fail("Invalid task result size");
    lmk_Runtime *rt = current()->runtime;
    lm_Task *result = lm_new_block(sizeof(*result));
    *result = (lm_Task){.owner = rt, .region = lm_destination(),
                        .width = width, .state = LM_TASK_PENDING,
                        .completion.state = lmk_CompleterPending};
    return result;
}

/* An unobserved manual result needs no scheduler pin. Its arena can be
 * retired even if the producer discarded the completer without using it. */
lm_Task *lm_task_pending(size_t width) {
    lm_Task *result = new_result(width);
    result->manual = true;
    return result;
}

static bool can_settle(lm_Task *task) {
    if (!task || !task->manual) lm_fail("Invalid task completer");
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    return task->state == LM_TASK_PENDING;
}

bool lm_task_resolve(lm_Task *task, const void *value, size_t width) {
    if (!can_settle(task)) return false;
    if (!value || width != task->width) lm_fail("Task result size mismatch");
    void *storage = lmk_chunk_alloc(task->region, width, 0);
    memcpy(storage, value, width);
    lmk_completer_resolve(&task->completion, storage);
    task->state = LM_TASK_COMPLETED;
    publish_waiters(task);
    return true;
}

bool lm_task_reject(lm_Task *task, lmk_String message, lmk_String trace,
                    lmk_String code) {
    if (!can_settle(task)) return false;
    {
        LM_FRAME(NULL, task->region);
        task->error = lm_make_failure(message, trace, code);
    }
    task->completion.state = lmk_CompleterCancelled;
    task->state = LM_TASK_FAILED;
    publish_waiters(task);
    return true;
}

lm_Task *lm_prepare_task(lm_TaskWork work, void *capture, size_t width) {
    if (!work) lm_fail("Invalid task work");
    lm_Task *result = new_result(width);
    result->work = work;
    result->capture = capture;
    lm_region_retain(result->region);
    lm_region_hold(result->region,capture);
    result->owner->schedulerState.pendingResults++;
    return result;
}

/* A group reserves a result immediately but allocates a coroutine stack
 * only when the job has a permit. A queued cancellation needs no stack. */
void lm_start_task(lm_Task *result) {
    if (result->owner->isolated) {
        result->nextProducer = result->owner->producers;
        if (result->nextProducer) result->nextProducer->previousProducer = result;
        result->owner->producers = result;
    }
    result->producer = lmk_task_spawn_resumable(result->owner, run, result, result->region, NULL);
    result->producer->landmarkHandle = result;
}

lm_Task *lm_spawn(lm_TaskWork work, void *capture, size_t width) {
    lm_Task *result=lm_prepare_task(work,capture,width);
    lm_start_task(result);
    return result;
}

lm_Task *lm_source(lm_Task *handle) {
    while (handle && handle->source) handle = handle->source;
    return handle;
}

bool lm_task_ready(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = lm_source(task);
    return task->pack ? lm_task_completed(handle) : source->state == LM_TASK_COMPLETED;
}

bool lm_task_cancelled(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = lm_source(task);
    return source->state == LM_TASK_CANCELLED;
}

bool lm_task_cancellation_requested(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = lm_source(task);
    return source->cancellationRequested;
}

bool lm_task_completed(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = lm_source(task);
    return source->state == LM_TASK_COMPLETED || source->state == LM_TASK_CANCELLED || source->state == LM_TASK_FAILED;
}

static void detach_waiter(lm_Task *target, lmk_Task *waiter) {
    if (!target || !waiter) return;
    if (waiter->prevWaiter) waiter->prevWaiter->nextWaiter = waiter->nextWaiter;
    else if (target->head == waiter) target->head = waiter->nextWaiter;
    if (waiter->nextWaiter) waiter->nextWaiter->prevWaiter = waiter->prevWaiter;
    else if (target->tail == waiter) target->tail = waiter->prevWaiter;
    waiter->prevWaiter = NULL;
    waiter->nextWaiter = NULL;
    waiter->waitingFor = NULL;
    waiter->waitingHandle = NULL;
}

bool lm_task_cancel(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    lm_Task *source = lm_source(task);
    if (current()->runtime != source->owner) lm_fail("Task belongs to another event loop");
    if (lm_task_completed(handle) || source->cancellationRequested) return false;

    source->cancellationRequested = true;
    source->state = LM_TASK_CANCELLING;
    lmk_Task *producer = source->producer;
    if (!producer) {
        source->state=LM_TASK_CANCELLED;
        source->capture=NULL;
        source->completion.state=lmk_CompleterCancelled;
        // Only queued group jobs own a scheduler reservation and an arena pin.
        bool reserved = !source->manual;
        if (reserved) source->owner->schedulerState.pendingResults--;
        publish_waiters(source);
        if (reserved) lm_region_release(source->region);
        return true;
    }
    producer->cancellationRequested = true;
    // A masked close must keep its place in the child wait list. Ask its
    // children to stop and let normal completion wake their parent.
    if (source->drainingGroup) lm_group_cancel(&source->drainingGroup);
    if (producer->cleanupDepth) return true;
    /* A runnable task already has a queue entry. A running task can cancel
     * itself. Only an explicitly detached waiter needs a new wakeup here. */
    if (producer->waitingChannel) {
        lm_channel_cancel_wait(producer);
    } else if (producer->waitingMutex) {
        lm_mutex_detach(producer);
    } else if (source->cancelWork) {
        source->cancelWork(source->capture);
    } else if (source->worker) {
        lm_worker_cancel(source->worker);
    } else if (producer->waitingHandle) {
        detach_waiter(producer->waitingHandle, producer);
        lmk_runtime_enqueue(source->owner, producer);
    } else if (producer->waitResource) {
        lmk_uv_request_cancel(producer->waitResource);
    }
    return true;
}

bool lm_task_unwinding(void) {
    lmk_Task *task = lmk_task_current();
    return (task && task->propagating) || lm_task_should_cancel();
}

/* Each defer temporarily hides the incoming unwind. A new failed await in
 * that defer still stops the expression before it consumes a dummy result.
 * The first error survives while the remaining defers run independently. */
bool lm_cleanup_begin(void) {
    lmk_Task *task = lmk_task_current();
    if (!task) return false;
    bool previous = task->propagating;
    task->propagating = false;
    task->cleanupDepth++;
    return previous;
}

void lm_cleanup_end(bool previous) {
    lmk_Task *task = lmk_task_current();
    if (!task) return;
    task->cleanupDepth--;
    task->propagating |= previous;
}

/* Only plain Landmark await propagates a dependency's outcome. Native
 * observers and catch handlers must be able to inspect it independently. */
void lm_propagate(lm_Task *target, lm_AwaitStatus status) {
    lmk_Task *task = current();
    if (status == LM_AWAIT_READY) return;
    task->propagating = true;
    if (status == LM_AWAIT_FAILED) {
        if (!task->awaitError) task->awaitError = lm_forward_failure(target->error);
    } else if (status != LM_AWAIT_READY) {
        task->cancellationRequested = true;
        lm_Task *caller = task->landmarkHandle;
        if (caller) {
            caller->cancellationRequested = true;
            caller->state = LM_TASK_CANCELLING;
        }
    }
}

static lm_AwaitStatus wait_for(lm_Task *source) {
    lmk_Task *self = current();
    if (source->owner != self->runtime) lm_fail("Task belongs to another event loop");
    if (lm_task_should_cancel()) return LM_AWAIT_CALLER_CANCELLED;
    if (!lm_task_completed(&source)) {
        for (lmk_Task *p = source->producer; p; p = p->waitingFor)
            if (p == self) lm_fail("Cyclic task wait");
        self->waitingFor = source->producer;
        self->waitingHandle = source;
        self->prevWaiter = source->tail;
        if (source->tail) source->tail->nextWaiter = self;
        else source->head = self;
        source->tail = self;
        // Manual tasks have no scheduled producer. Count the actual wait so
        // an orphaned await at loop shutdown is still diagnosed.
        if (source->manual) self->runtime->schedulerState.pendingResults++;
        lmk_task_park();
        if (source->manual) self->runtime->schedulerState.pendingResults--;
    }
    if (lm_task_should_cancel()) return LM_AWAIT_CALLER_CANCELLED;
    if (source->state == LM_TASK_CANCELLED) return LM_AWAIT_TARGET_CANCELLED;
    if (source->state == LM_TASK_FAILED) return LM_AWAIT_FAILED;
    if (source->state != LM_TASK_COMPLETED) lm_fail("Task resumed before completion");
    return LM_AWAIT_READY;
}

lm_AwaitStatus lm_await_discard(lm_Task *target) {
    if (!target) lm_fail("Cannot await an unassigned task");
    return lm_await_into(target, NULL, target->width);
}

/* Materialize a typed view once, on demand. Its source can itself be a view.
 * No new producer is scheduled and cancelling a waiter never cancels a source. */
lm_AwaitStatus lm_await_into(lm_Task *target, void *out, size_t width) {
    if (!target) lm_fail("Cannot await an unassigned task");
    if (width != target->width || !width) lm_fail("Task result size mismatch");
    if (target->pack) {
        lm_Task *source = target->source;
        lm_AwaitStatus status = lm_await_into(source, NULL, source->width);
        if (status == LM_AWAIT_CALLER_CANCELLED) return status;
        if (!target->completion.value) {
            void *value = lmk_chunk_alloc(target->region,width,0);
            target->pack(value, status, source->completion.value, source->error);
            lmk_completer_resolve(&target->completion, value);
        }
    } else {
        lm_AwaitStatus status = wait_for(target);
        if (status != LM_AWAIT_READY) return status;
    }
    // The caller already owns the task. Generated typed stores and returns
    // retain any pointer-bearing results that outlive the borrow.
    if (out) memcpy(out, target->completion.value, width);
    return LM_AWAIT_READY;
}

lm_Task *lm_task_observe(lm_Task *source, lm_OutcomePack pack, size_t width) {
    if (!pack || !width) lm_fail("Invalid outcome layout");
    lm_Task *view = lm_task_outcome(source);
    view->pack = pack;
    view->width = width;
    return view;
}

/* Compatibility for C callers with a separate tag and payload buffer. */
lm_AwaitStatus lm_await_outcome_into(lm_Task *view, void *out, size_t width,
                                     void *payload, size_t payloadWidth) {
    if (!view || !view->source || !out || width < sizeof(unsigned))
        lm_fail("Cannot observe a task outcome");
    lm_Task *source = view->source;
    lm_AwaitStatus status = lm_await_into(source, NULL, source->width);
    if (status == LM_AWAIT_CALLER_CANCELLED) return status;
    unsigned tag = status == LM_AWAIT_READY ? 0 : status == LM_AWAIT_FAILED ? 2 : 1;
    memset(out, 0, width);
    memcpy(out, &tag, sizeof(tag));
    if (payload && status == LM_AWAIT_READY) {
        if (payloadWidth != source->width) lm_fail("Task result size mismatch");
        memcpy(payload, source->completion.value, source->width);
    } else if (payload && status == LM_AWAIT_FAILED) {
        lmk_String fields[] = {source->error->message, source->error->reason, source->error->code};
        if (payloadWidth < sizeof(fields)) lm_fail("Error buffer too small");
        memcpy(payload, fields, sizeof(fields));
    }
    return status;
}

static void lm_chain_success(void *capture, void *storage) {
    lm_ChainCapture *chain = capture;
    lm_Task *target = chain->source;
    lm_AwaitStatus status = lm_await_into(target, NULL, target->width);
    if (status == LM_AWAIT_READY) {
        void *input = target->completion.value;
        chain->success(chain->callback, input, storage);
    } else {
        lm_propagate(target, status);
    }
}

static void lm_chain_catch(void *capture, void *storage) {
    lm_ChainCapture *chain = capture;
    lm_Task *target = chain->source;
    lm_AwaitStatus status = lm_await_into(target, storage, target->width);
    if (status == LM_AWAIT_READY) return;
    if (status == LM_AWAIT_TARGET_CANCELLED || status == LM_AWAIT_CALLER_CANCELLED) {
        lm_propagate(target, status);
    } else if (status == LM_AWAIT_FAILED) {
        chain->catch(chain->callback, target->error, storage);
    }
}

lm_Task *lm_task_then(lm_Task *source, lm_TaskSuccessWork work, void *capture, size_t width) {
    if (!source || !work) lm_fail("Invalid task chain");
    lm_ChainCapture *chainCapture = lm_new_block(sizeof(*chainCapture));
    *chainCapture = (lm_ChainCapture){.source = source, .success = work, .callback = capture};
    lm_region_hold(lm_destination(),source);
    return lm_spawn(lm_chain_success, chainCapture, width);
}

lm_Task *lm_task_catch(lm_Task *source, lm_TaskCatchWork work, void *capture, size_t width) {
    if (!source || !work || width != source->width) lm_fail("Invalid task catch chain");
    lm_ChainCapture *chainCapture = lm_new_block(sizeof(*chainCapture));
    *chainCapture = (lm_ChainCapture){.source = source, .catch = work, .callback = capture};
    lm_region_hold(lm_destination(),source);
    return lm_spawn(lm_chain_catch, chainCapture, width);
}

lm_Task *lm_task_outcome(lm_Task *source) {
    if (!source) lm_fail("Cannot observe an unassigned task");
    if (current()->runtime != source->owner) lm_fail("Task belongs to another event loop");
    lm_Task *view = lm_new_block(sizeof(*view));
    *view = (lm_Task){.owner = source->owner, .source = source,
                       .width = 0, .state = LM_TASK_PENDING,
                       .completion.state = lmk_CompleterPending};
    view->region=lm_destination();
    lm_region_hold(view->region,source);
    return view;
}

const void *lm_await(lm_Task *handle, size_t width) {
    lm_AwaitStatus status = lm_await_into(handle, NULL, width);
    if (status == LM_AWAIT_TARGET_CANCELLED || status == LM_AWAIT_CALLER_CANCELLED)
        lm_fail("Task was cancelled");
    if (status == LM_AWAIT_FAILED) lm_fail("Task failed");
    return handle->completion.value;
}

/* Register after submission so immediate errors never queue the currently
 * executing stack. An asynchronous callback is the sole wakeup source. */
int lm_wait_request(lmk_UvRequest *request) {
    if (!request) return UV_EINVAL;
    if (!lmk_uv_request_is_complete(request)) {
        lmk_Task *task = lmk_task_current();
        request->task = task;
        task->waitResource = request;
        lmk_task_park();
        task->waitResource = NULL;
        request->task = NULL;
    }
    return request->status;
}

static void delay(void *capture, void *storage) {
    lmk_Task *task = current();
    // A native timer borrows no Landmark data. The scheduler holds the
    // result until publication. A later uv_close must only unpin scratch
    // memory, since it runs outside any resumable Landmark stack.
    lmk_Context ctx = {.staticLifetime = __static};
    // A one-shot timer remains pinned until libuv has closed its handle,
    // which can be after the waiting task has resumed.
    lmk_Lifetime *scratch=lmk_lifetime_new(task->runtime->owner);
    lmk_TaskScope scope = lmk_task_scope(scratch, task->runtime->owner, ctx, NULL);
    lmk_UvRequest *request = landmark_task_sleep_scope(scope, *(uint64_t *)capture);
    int status = lm_wait_request(request);
    lmk_lifetime_retire(scratch);
    if (status < 0 && !lm_task_should_cancel())
        lmk_task_raise_error(task, __static, uv_err_name(status), "Timer", uv_strerror(status));
    *(uint8_t *)storage = 0;
}

lm_Task *lm_sleep(int64_t milliseconds) {
    if (milliseconds < 0) lm_fail("Negative sleep duration");
    uint64_t *duration = lm_new_block(sizeof(*duration));
    *duration = (uint64_t)milliseconds;
    return lm_spawn(delay, duration, sizeof(uint8_t));
}

void lm_yield(void) {
    current()->executionBudget = 0;
    lmk_task_yield();
}
