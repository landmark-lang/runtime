#include <lmk/values.h>
#include <string.h>

typedef struct {
    lm_Task *chain;
    lm_Task *source;
    lm_TaskSuccessWork success;
    lm_TaskCatchWork catch;
    void *callback;
} lm_ChainCapture;

/*
 * A task control block is recycled as soon as its callback finishes. Keep
 * the result and its completer in the application lifetime so a copied
 * Task[T] can be awaited after the original producer has left the pool.
 * Only the owner loop mutates these lists. There is no polling thread.
 */
struct lm_Task {
    lmk_Runtime *owner;
    lmk_Task *producer, *head, *tail;
    lmk_Task *waiterPrev;
    lmk_Completer completion;
    lm_TaskWork work;
    void *capture;
    size_t width;
    lm_TaskState state;
    bool cancellationRequested;
    lm_Task *source;
    lmk_LandmarkError *error;
};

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
}

static lmk_LandmarkError *copy_error(const lmk_LandmarkError *error) {
    if (!error) return lmk_runtime_error_new(__static, "ERR_LANDMARK", "Landmark trap", "Task failed");
    char code[65], reason[65], message[1024];
    size_t n = error->code.length < sizeof(code) - 1 ? error->code.length : sizeof(code) - 1;
    memcpy(code, error->code.data, n); code[n] = 0;
    n = error->reason.length < sizeof(reason) - 1 ? error->reason.length : sizeof(reason) - 1;
    memcpy(reason, error->reason.data, n); reason[n] = 0;
    n = error->message.length < sizeof(message) - 1 ? error->message.length : sizeof(message) - 1;
    memcpy(message, error->message.data, n); message[n] = 0;
    return lmk_runtime_error_new(__static, code, reason, message);
}

static void publish_failed(lm_Task *handle, lmk_LandmarkError *error) {
    if (handle->state == LM_TASK_COMPLETED || handle->state == LM_TASK_CANCELLED ||
        handle->state == LM_TASK_FAILED) return;
    handle->state = LM_TASK_FAILED;
    handle->error = copy_error(error);
    handle->completion.state = lmk_CompleterCancelled;
    handle->completion.value = NULL;
    handle->capture = NULL;
    handle->producer = NULL;
    handle->owner->schedulerState.pendingResults--;
    publish_waiters(handle);
}

static void publish_cancelled(lm_Task *handle) {
    if (handle->state == LM_TASK_COMPLETED || handle->state == LM_TASK_CANCELLED ||
        handle->state == LM_TASK_FAILED) return;
    handle->state = LM_TASK_CANCELLED;
    handle->completion.state = lmk_CompleterCancelled;
    handle->completion.value = NULL;
    handle->capture = NULL;
    handle->producer = NULL;
    handle->owner->schedulerState.pendingResults--;
    publish_waiters(handle);
}

static void run(lmk_Task *task, void *data) {
    lm_Task *result = data;
    if (result->cancellationRequested || result->state == LM_TASK_CANCELLING) {
        publish_cancelled(result);
        lmk_task_complete(task);
        return;
    }

    void *storage = __lmk_chunk_alloc(result->width);
    result->work(result->capture, storage);

    if (atomic_load_explicit(&task->exceptionFlag, memory_order_acquire)) {
        lmk_LandmarkError *error = copy_error(task->exception);
        publish_failed(result, error);
    } else if (result->cancellationRequested || result->state == LM_TASK_CANCELLING) {
        publish_cancelled(result);
    } else if (result->state == LM_TASK_CANCELLED || result->state == LM_TASK_FAILED) {
        /* A chain callback already published the terminal state. */
    } else {
        result->capture = NULL;
        result->producer = NULL;
        result->state = LM_TASK_COMPLETED;
        lmk_completer_resolve(&result->completion, storage);
        result->owner->schedulerState.pendingResults--;
        publish_waiters(result);
    }
    lmk_task_complete(task);
}

lm_Task *lm_spawn(lm_TaskWork work, void *capture, size_t width) {
    if (!work || !width) lm_fail("Invalid task work or result size");
    lmk_Runtime *rt = current()->runtime;
    lm_Task *result = __lmk_chunk_alloc(sizeof(*result));
    *result = (lm_Task){.owner = rt, .work = work, .capture = capture,
                        .width = width, .state = LM_TASK_PENDING,
                        .completion.state = lmk_CompleterPending};
    rt->schedulerState.pendingResults++;
    result->producer = lmk_task_spawn_resumable(rt, run, result, __static, NULL);
    result->producer->landmarkHandle = result;
    return result;
}

static lm_Task *view_source(lm_Task *handle) {
    return handle && handle->source ? handle->source : handle;
}

bool lm_task_ready(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = view_source(task);
    return source->completion.state == lmk_CompleterReady;
}

bool lm_task_cancelled(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = view_source(task);
    return source->state == LM_TASK_CANCELLED;
}

bool lm_task_cancellation_requested(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = view_source(task);
    return source->cancellationRequested;
}

bool lm_task_completed(lm_Task *const *handle) {
    if (!handle || !*handle) return false;
    lm_Task *task = *handle;
    if (current()->runtime != task->owner) lm_fail("Task belongs to another event loop");
    lm_Task *source = view_source(task);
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
    lm_Task *source = view_source(task);
    if (source->state == LM_TASK_COMPLETED || source->state == LM_TASK_CANCELLED ||
        source->state == LM_TASK_FAILED || source->cancellationRequested) return false;
    if (current()->runtime != source->owner) lm_fail("Task belongs to another event loop");

    source->cancellationRequested = true;
    source->state = LM_TASK_CANCELLING;
    lmk_Task *producer = source->producer;
    if (producer) {
        producer->cancellationRequested = 1;
        if (producer->waitingHandle) {
            lm_Task *target = producer->waitingHandle;
            detach_waiter(target, producer);
            producer->waitingFor = NULL;
            producer->waitingHandle = NULL;
            if (!producer->cancellationWakeQueued) {
                producer->cancellationWakeQueued = 1;
                lmk_runtime_enqueue(source->owner, producer);
            }
        } else if (producer->waitResource) {
            lmk_uv_request_cancel((lmk_UvRequest *)producer->waitResource);
        } else if (producer->state == lmk_TaskRunning && !producer->cancellationWakeQueued) {
            producer->cancellationWakeQueued = 1;
            lmk_runtime_enqueue(source->owner, producer);
        }
    }
    return true;
}

lm_AwaitStatus lm_await_into(lm_Task *target, void *out, size_t width) {
    if (!target) lm_fail("Cannot await an unassigned task");
    lmk_Task *self = current();
    lm_Task *source = view_source(target);
    if (source->owner != self->runtime) lm_fail("Task belongs to another event loop");
    if (width != target->width && !target->source) lm_fail("Task result size mismatch");

    lm_Task *caller = self->landmarkHandle;
    if (caller && caller->cancellationRequested) return LM_AWAIT_CALLER_CANCELLED;

    if (!lm_task_ready(&target)) {
        for (lmk_Task *p = source->producer; p; p = p->waitingFor) {
            if (p == self) lm_fail("Cyclic task wait");
        }
        if (source->producer) {
            self->waitingFor = source->producer;
            self->waitingHandle = source;
            if (source->tail) {
                source->tail->nextWaiter = self;
                self->prevWaiter = source->tail;
            } else source->head = self;
            source->tail = self;
        }
        lmk_task_park();
    }

    if (caller && caller->cancellationRequested) return LM_AWAIT_CALLER_CANCELLED;
    if (source->state == LM_TASK_CANCELLED) {
        if (caller) {
            caller->cancellationRequested = true;
            caller->state = LM_TASK_CANCELLING;
        }
        return LM_AWAIT_TARGET_CANCELLED;
    }
    if (source->state == LM_TASK_FAILED) return LM_AWAIT_FAILED;
    if (source->completion.state != lmk_CompleterReady) lm_fail("Task resumed before completion");
    if (out) memcpy(out, source->completion.value, source->width);
    return LM_AWAIT_READY;
}

lm_AwaitStatus lm_await_outcome_into(lm_Task *view, void *out, size_t width,
                                     void *payload, size_t payloadWidth) {
    if (!view || !view->source) lm_fail("Cannot observe a task outcome");
    lm_Task *source = view->source;
    lmk_Task *scheduler = current();
    lm_Task *caller = scheduler->landmarkHandle;
    bool callerWasCancelled = caller && caller->cancellationRequested;
    lm_AwaitStatus status = lm_await_into(source, NULL, source->width);
    if (status == LM_AWAIT_TARGET_CANCELLED && caller && !callerWasCancelled) {
        caller->cancellationRequested = false;
        caller->state = LM_TASK_RUNNING;
    } else if (status == LM_AWAIT_READY) {
        if (out) memset(out, 0, width);
        *((unsigned *)out) = 0;
        if (payload && payloadWidth) memcpy(payload, source->completion.value, payloadWidth);
    } else if (status == LM_AWAIT_TARGET_CANCELLED) {
        if (out) memset(out, 0, width);
        *((unsigned *)out) = 1;
    } else if (status == LM_AWAIT_FAILED) {
        if (out) memset(out, 0, width);
        *((unsigned *)out) = 2;
        if (payload && source->error) {
            lmk_String *fields = (lmk_String *)payload;
            fields[0] = source->error->message;
            fields[1] = source->error->reason;
            fields[2] = source->error->code;
        }
    }
    return status;
}

static void lm_chain_success(void *capture, void *storage) {
    lm_ChainCapture *chain = capture;
    lm_Task *target = chain->source;
    lm_AwaitStatus status = lm_await_into(target, __lmk_chunk_alloc(target->width), target->width);
    if (status == LM_AWAIT_READY) {
        void *input = target->completion.value;
        chain->success(chain->callback, input, storage);
    } else if (status == LM_AWAIT_TARGET_CANCELLED || status == LM_AWAIT_CALLER_CANCELLED) {
        publish_cancelled(chain->chain);
    } else if (status == LM_AWAIT_FAILED) {
        publish_failed(chain->chain, target->error);
    }
}

static void lm_chain_catch(void *capture, void *storage) {
    lm_ChainCapture *chain = capture;
    lm_Task *target = chain->source;
    lm_AwaitStatus status = lm_await_into(target, storage, target->width);
    if (status == LM_AWAIT_READY) return;
    if (status == LM_AWAIT_TARGET_CANCELLED || status == LM_AWAIT_CALLER_CANCELLED) {
        publish_cancelled(chain->chain);
    } else if (status == LM_AWAIT_FAILED) {
        chain->catch(chain->callback, target->error, storage);
    }
}

lm_Task *lm_task_then(lm_Task *source, lm_TaskSuccessWork work, void *capture, size_t width) {
    if (!source || !work) lm_fail("Invalid task chain");
    lm_ChainCapture *chainCapture = __lmk_chunk_alloc(sizeof(*chainCapture));
    *chainCapture = (lm_ChainCapture){.source = source, .success = work, .callback = capture};
    lm_Task *chain = lm_spawn(lm_chain_success, chainCapture, width);
    chainCapture->chain = chain;
    return chain;
}

lm_Task *lm_task_catch(lm_Task *source, lm_TaskCatchWork work, void *capture, size_t width) {
    if (!source || !work) lm_fail("Invalid task catch chain");
    lm_ChainCapture *chainCapture = __lmk_chunk_alloc(sizeof(*chainCapture));
    *chainCapture = (lm_ChainCapture){.source = source, .catch = work, .callback = capture};
    lm_Task *chain = lm_spawn(lm_chain_catch, chainCapture, width);
    chainCapture->chain = chain;
    return chain;
}

lm_Task *lm_task_outcome(lm_Task *source) {
    if (!source) lm_fail("Cannot observe an unassigned task");
    lm_Task *view = __lmk_chunk_alloc(sizeof(*view));
    *view = (lm_Task){.owner = source->owner, .source = source,
                       .width = 0, .state = LM_TASK_PENDING,
                       .completion.state = lmk_CompleterPending};
    return view;
}

const void *lm_await(lm_Task *handle, size_t width) {
    lm_AwaitStatus status = lm_await_into(handle, NULL, width);
    if (status == LM_AWAIT_TARGET_CANCELLED || status == LM_AWAIT_CALLER_CANCELLED)
        lm_fail("Task was cancelled");
    if (status == LM_AWAIT_FAILED) lm_fail("Task failed");
    return handle->completion.value;
}

static void delay(void *capture, void *storage) {
    lmk_Task *task = current();
    lmk_Context ctx = {.staticLifetime = __static, .localLifetime = task->localLifetime,
                       .objectLifetime = task->objectLifetime};
    lmk_TaskScope scope = lmk_task_scope(__static, task->runtime->owner, ctx, task);
    lmk_UvRequest *request = landmark_task_sleep_scope(scope, *(uint64_t *)capture);
    if (!request) lm_fail("Cannot create timer");
    task->waitResource = request;
    lmk_task_park();
    task->waitResource = NULL;
    if (request->status == UV_ECANCELED) {
        *(uint8_t *)storage = 0;
        return;
    }
    if (request->status < 0) lm_fail("Timer failed");
    *(uint8_t *)storage = 0;
}

lm_Task *lm_sleep(int64_t milliseconds) {
    if (milliseconds < 0) lm_fail("Negative sleep duration");
    uint64_t *duration = __lmk_chunk_alloc(sizeof(*duration));
    *duration = (uint64_t)milliseconds;
    return lm_spawn(delay, duration, sizeof(uint8_t));
}

void lm_yield(void) {
    current()->executionBudget = 0;
    lmk_task_yield();
}
