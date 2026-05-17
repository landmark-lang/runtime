#include <lmk/const.h>
#include <string.h>

typedef struct __lmk_TaskPoolBlock {
    lmk_Task* tasks;
    size_t count;
    struct __lmk_TaskPoolBlock* next;
} lmk_TaskPoolBlock;

typedef struct __lmk_CompleterTaskData {
    lmk_Completer* completer;
    void* userData;
} lmk_CompleterTaskData;

static lmk_TaskPoolBlock* $taskPoolBlocks = null;
static lmk_Task* $taskPoolFree = null;
static size_t $taskPoolBlockSize = 1024;

static void __lmk_task_pool_expand(void) {
    lmk_TaskPoolBlock* block = (lmk_TaskPoolBlock*)lmk_libc_malloc(sizeof(lmk_TaskPoolBlock));
    block->count = $taskPoolBlockSize;
    block->tasks = (lmk_Task*)lmk_libc_malloc(sizeof(lmk_Task) * block->count);
    block->next = $taskPoolBlocks;
    $taskPoolBlocks = block;

    for (size_t i = 0; i < block->count; i++) {
        lmk_Task* task = &block->tasks[i];
        memset(task, 0, sizeof(lmk_Task));
        task->next = $taskPoolFree;
        $taskPoolFree = task;
    }
}

static void __lmk_runtime_scheduler_tick(uv_idle_t* handle) {
    lmk_Runtime* runtime = (lmk_Runtime*)handle->data;
    runtime->budgetUsed = 0;

    while (likely(runtime->budgetUsed < runtime->budget) && is_not_undefined(runtime->readyHead)) {
        lmk_Task* task = runtime->readyHead;
        runtime->readyHead = task->next;
        if (is_undefined(runtime->readyHead)) {
            runtime->readyTail = null;
        }

        task->next = null;
        task->state = lmk_TaskRunning;
        runtime->budgetUsed += 1;

        if (likely(is_not_undefined(task->callback))) {
            task->callback(task, task->data);
        } else {
            lmk_task_complete(task);
        }
    }

    if (is_undefined(runtime->readyHead)) {
        uv_idle_stop(&runtime->scheduler);
        atomic_store_explicit(&runtime->schedulerActive, false, memory_order_release);
    }
}

static void __lmk_runtime_process_completions(uv_async_t* asyncHandle) {
    lmk_Runtime* runtime = (lmk_Runtime*)asyncHandle->data;
    lmk_OffloadRequest* head = atomic_exchange_explicit(&runtime->completedStack, null, memory_order_acquire);

    // Workers push in stack order; reverse for FIFO completion processing.
    lmk_OffloadRequest* reversed = null;
    while (is_not_undefined(head)) {
        lmk_OffloadRequest* next = head->next;
        head->next = reversed;
        reversed = head;
        head = next;
    }
    head = reversed;

    while (is_not_undefined(head)) {
        lmk_OffloadRequest* next = head->next;

        if (is_not_undefined(head->complete)) {
            head->complete(head->task, head->result);
        }

        if (is_not_undefined(head->task) && head->task->state != lmk_TaskCompleted) {
            head->task->state = lmk_TaskCompleted;
            lmk_runtime_enqueue(runtime, head->task);
        }

        lmk_libc_free(head);
        head = next;
    }
}

static void __lmk_runtime_execute_work(uv_work_t* req) {
    lmk_OffloadRequest* work = (lmk_OffloadRequest*)req->data;
    work->result = work->worker(work->payload);
    lmk_OffloadRequest* observed = atomic_load_explicit(&work->runtime->completedStack, memory_order_relaxed);
    do {
        work->next = observed;
    } while (!atomic_compare_exchange_weak_explicit(
        &work->runtime->completedStack,
        &observed,
        work,
        memory_order_release,
        memory_order_relaxed));
    uv_async_send(&work->runtime->wake);
}

static void __lmk_runtime_after_work(uv_work_t* req, int status) {
    lmk_OffloadRequest* work = (lmk_OffloadRequest*)req->data;
    work->status = status;
}

static void __lmk_completer_task_callback(lmk_Task* task, void* data) {
    lmk_CompleterTaskData* payload = (lmk_CompleterTaskData*)data;
    lmk_Completer* completer = payload->completer;

    if (lmk_completer_poll(completer, task)) {
        task->data = payload->userData;
        lmk_chunk_dealloc(__static, payload);
        lmk_task_complete(task);
        return;
    }

    if (completer->state == lmk_CompleterYielded) {
        task->state = lmk_TaskCompleted;
        lmk_runtime_enqueue(task->runtime, task);
    }
}

void lmk_task_pool_init(size_t blockSize) {
    if (blockSize > 0) {
        $taskPoolBlockSize = blockSize;
    }
}

void lmk_task_pool_deinit(void) {
    lmk_TaskPoolBlock* block = $taskPoolBlocks;
    while (is_not_undefined(block)) {
        lmk_TaskPoolBlock* next = block->next;
        lmk_libc_free(block->tasks);
        lmk_libc_free(block);
        block = next;
    }

    $taskPoolBlocks = null;
    $taskPoolFree = null;
}

lmk_Task* lmk_task_alloc(void) {
    if (is_undefined($taskPoolFree)) {
        __lmk_task_pool_expand();
    }

    lmk_Task* task = $taskPoolFree;
    $taskPoolFree = task->next;
    memset(task, 0, sizeof(lmk_Task));
    task->state = lmk_TaskCompleted;
    return task;
}

void lmk_task_release(lmk_Task* task) {
    if (is_undefined(task)) {
        return;
    }

    memset(task, 0, sizeof(lmk_Task));
    task->next = $taskPoolFree;
    $taskPoolFree = task;
}

void lmk_runtime_init(lmk_Runtime* runtime, uv_loop_t* loop, size_t budget) {
    memset(runtime, 0, sizeof(lmk_Runtime));
    runtime->loop = loop;
    runtime->budget = budget == 0 ? 256 : budget;
    atomic_init(&runtime->schedulerActive, false);
    atomic_init(&runtime->completedStack, null);

    uv_idle_init(loop, &runtime->scheduler);
    runtime->scheduler.data = runtime;

    uv_async_init(loop, &runtime->wake, __lmk_runtime_process_completions);
    runtime->wake.data = runtime;
}

void lmk_runtime_shutdown(lmk_Runtime* runtime) {
    uv_idle_stop(&runtime->scheduler);
    uv_close((uv_handle_t*)&runtime->scheduler, null);
    uv_close((uv_handle_t*)&runtime->wake, null);
}

void lmk_runtime_enqueue(lmk_Runtime* runtime, lmk_Task* task) {
    if (is_undefined(runtime) || is_undefined(task)) {
        return;
    }

    task->runtime = runtime;
    task->state = lmk_TaskCompleted;
    task->next = null;

    if (is_undefined(runtime->readyHead)) {
        runtime->readyHead = task;
        runtime->readyTail = task;
    } else {
        runtime->readyTail->next = task;
        runtime->readyTail = task;
    }

    uint8_t expected = false;
    if (unlikely(atomic_compare_exchange_strong_explicit(
            &runtime->schedulerActive,
            &expected,
            true,
            memory_order_acq_rel,
            memory_order_relaxed))) {
        uv_idle_start(&runtime->scheduler, __lmk_runtime_scheduler_tick);
    }
}

lmk_Task* lmk_task_spawn(lmk_Runtime* runtime, lmk_TaskCallback callback, void* data, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime) {
    lmk_Task* task = lmk_task_alloc();
    task->callback = callback;
    task->data = data;
    task->localLifetime = localLifetime;
    task->objectLifetime = objectLifetime;

    lmk_lifetime_pin(localLifetime);
    lmk_lifetime_pin(objectLifetime);
    lmk_runtime_enqueue(runtime, task);
    return task;
}

void lmk_task_complete(lmk_Task* task) {
    if (is_undefined(task)) {
        return;
    }

    task->state = lmk_TaskCompleted;
    lmk_lifetime_unpin(task->localLifetime);
    lmk_lifetime_unpin(task->objectLifetime);
    lmk_task_release(task);
}

int lmk_runtime_offload(lmk_Runtime* runtime, lmk_Task* task, lmk_OffloadWork worker, lmk_OffloadComplete complete, void* payload) {
    if (is_undefined(runtime) || is_undefined(task) || is_undefined(worker)) {
        return UV_EINVAL;
    }

    lmk_OffloadRequest* request = (lmk_OffloadRequest*)lmk_libc_malloc(sizeof(lmk_OffloadRequest));
    if (is_undefined(request)) {
        return UV_ENOMEM;
    }
    memset(request, 0, sizeof(lmk_OffloadRequest));

    request->runtime = runtime;
    request->task = task;
    request->worker = worker;
    request->complete = complete;
    request->payload = payload;
    request->work.data = request;

    task->state = lmk_TaskBlocked;
    int status = uv_queue_work(runtime->loop, &request->work, __lmk_runtime_execute_work, __lmk_runtime_after_work);
    if (status < 0) {
        lmk_libc_free(request);
    }
    return status;
}

lmk_Completer* lmk_completer_new(lmk_Lifetime* lifetime, lmk_CompleterPoll poll, void* userData) {
    lmk_Completer* completer = (lmk_Completer*)lmk_chunk_alloc(lifetime, sizeof(lmk_Completer), lmk_TypeRunnable);
    completer->state = lmk_CompleterPending;
    completer->poll = poll;
    completer->value = null;
    completer->userData = userData;
    return completer;
}

void lmk_completer_destroy(lmk_Lifetime* lifetime, lmk_Completer* completer) {
    lmk_chunk_dealloc(lifetime, completer);
}

void lmk_completer_yield(lmk_Completer* completer, void* value) {
    completer->state = lmk_CompleterYielded;
    completer->value = value;
}

void lmk_completer_resolve(lmk_Completer* completer, void* value) {
    completer->state = lmk_CompleterReady;
    completer->value = value;
}

uint8_t lmk_completer_poll(lmk_Completer* completer, lmk_Task* task) {
    if (is_undefined(completer) || completer->state == lmk_CompleterCancelled || completer->state == lmk_CompleterCompleted) {
        return true;
    }

    completer->state = lmk_CompleterRunning;
    if (is_not_undefined(completer->poll)) {
        if (completer->poll(completer, task)) {
            completer->state = lmk_CompleterCompleted;
            return true;
        }
    }

    if (completer->state == lmk_CompleterReady) {
        completer->state = lmk_CompleterCompleted;
        return true;
    }

    if (completer->state != lmk_CompleterYielded) {
        completer->state = lmk_CompleterPending;
    }

    return false;
}

lmk_Task* lmk_task_spawn_completer(lmk_Runtime* runtime, lmk_Completer* completer, void* data, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime) {
    lmk_CompleterTaskData* payload = (lmk_CompleterTaskData*)lmk_chunk_alloc(__static, sizeof(lmk_CompleterTaskData), lmk_TypeRunnable);
    payload->completer = completer;
    payload->userData = data;
    return lmk_task_spawn(runtime, __lmk_completer_task_callback, payload, localLifetime, objectLifetime);
}

lmk_FrameCapture* lmk_frame_capture(lmk_Lifetime* lifetime, size_t count, ...) {
    lmk_FrameCapture* capture = (lmk_FrameCapture*)lmk_chunk_alloc(lifetime, sizeof(lmk_FrameCapture), lmk_TypeAny);
    capture->count = count;
    capture->values = (void**)lmk_chunk_alloc(lifetime, sizeof(void*) * count, lmk_TypeAny);

    va_list args;
    va_start(args, count);
    for (size_t i = 0; i < count; i++) {
        capture->values[i] = va_arg(args, void*);
    }
    va_end(args);

    return capture;
}

void lmk_frame_capture_destroy(lmk_Lifetime* lifetime, lmk_FrameCapture* capture) {
    if (is_undefined(capture)) {
        return;
    }
    lmk_chunk_dealloc(lifetime, capture->values);
    lmk_chunk_dealloc(lifetime, capture);
}

void* lmk_execution_frame_callv(lmk_ExecutionFrame frame, void* receiver, lmk_Context parentContext, va_list args) {
    return frame(receiver, parentContext, args);
}

void* lmk_execution_frame_call(lmk_ExecutionFrame frame, void* receiver, lmk_Context parentContext, ...) {
    va_list args;
    va_start(args, parentContext);
    void* result = lmk_execution_frame_callv(frame, receiver, parentContext, args);
    va_end(args);
    return result;
}
