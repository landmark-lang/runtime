#include <lmk/const.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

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
static uv_mutex_t $taskPoolLock;
static atomic_uchar $taskPoolLockReady = false;

static void __lmk_task_pool_ensure_lock(void) {
    uint8_t expected = false;
    if (atomic_compare_exchange_strong_explicit(
            &$taskPoolLockReady,
            &expected,
            true,
            memory_order_acq_rel,
            memory_order_relaxed)) {
        uv_mutex_init(&$taskPoolLock);
    }
}

#ifdef LMK_RUNTIME_BENCH
typedef struct __lmk_RuntimeBench {
    atomic_ullong enqueueCount;
    atomic_ullong dequeueCount;
    atomic_ullong spawnCount;
    atomic_ullong enqueueNs;
    atomic_ullong dequeueNs;
    atomic_ullong spawnNs;
} lmk_RuntimeBench;

static lmk_RuntimeBench $runtimeBench = {0};

static inline uint64_t __lmk_runtime_clock_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static void __lmk_runtime_bench_dump(void) {
    const unsigned long long enqueueCount = atomic_load_explicit(&$runtimeBench.enqueueCount, memory_order_relaxed);
    const unsigned long long dequeueCount = atomic_load_explicit(&$runtimeBench.dequeueCount, memory_order_relaxed);
    const unsigned long long spawnCount = atomic_load_explicit(&$runtimeBench.spawnCount, memory_order_relaxed);
    const unsigned long long enqueueNs = atomic_load_explicit(&$runtimeBench.enqueueNs, memory_order_relaxed);
    const unsigned long long dequeueNs = atomic_load_explicit(&$runtimeBench.dequeueNs, memory_order_relaxed);
    const unsigned long long spawnNs = atomic_load_explicit(&$runtimeBench.spawnNs, memory_order_relaxed);
    const double enqueueRate = enqueueNs == 0 ? 0.0 : ((double)enqueueCount * 1000000000.0) / (double)enqueueNs;
    const double dequeueRate = dequeueNs == 0 ? 0.0 : ((double)dequeueCount * 1000000000.0) / (double)dequeueNs;
    const double spawnRate = spawnNs == 0 ? 0.0 : ((double)spawnCount * 1000000000.0) / (double)spawnNs;

    fprintf(stderr,
            "[LMK_RUNTIME_BENCH] enqueue=%llu dequeue=%llu spawn=%llu enqueue_ns=%llu dequeue_ns=%llu spawn_ns=%llu enqueue_tps=%.2f dequeue_tps=%.2f spawn_tps=%.2f\n",
            enqueueCount,
            dequeueCount,
            spawnCount,
            enqueueNs,
            dequeueNs,
            spawnNs,
            enqueueRate,
            dequeueRate,
            spawnRate);
}

#define LMK_BENCH_BEGIN(name) const uint64_t name = __lmk_runtime_clock_now_ns()
#define LMK_BENCH_END(counter, start)                                                                                     \
    do {                                                                                                                  \
        atomic_fetch_add_explicit(&(counter), __lmk_runtime_clock_now_ns() - (start), memory_order_relaxed);            \
    } while (0)
#define LMK_BENCH_INC(counter) atomic_fetch_add_explicit(&(counter), 1, memory_order_relaxed)
#else
#define LMK_BENCH_BEGIN(name)
#define LMK_BENCH_END(counter, start)
#define LMK_BENCH_INC(counter)
#endif

static uint8_t __lmk_mul_overflow_size(size_t left, size_t right, size_t* out) {
    if (left != 0 && right > (SIZE_MAX / left)) {
        return true;
    }
    *out = left * right;
    return false;
}

static void __lmk_task_pool_expand(void) {
    size_t totalSize = 0;
    if (__lmk_mul_overflow_size(sizeof(lmk_Task), $taskPoolBlockSize, &totalSize)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Task pool expansion overflow detected.", 36, false));
    }

    lmk_TaskPoolBlock* block = (lmk_TaskPoolBlock*)lmk_libc_malloc(sizeof(lmk_TaskPoolBlock));
    if (is_undefined(block)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Unable to allocate task pool block metadata.", 42, false));
    }

    block->count = $taskPoolBlockSize;
    block->tasks = (lmk_Task*)lmk_libc_malloc(totalSize);
    if (is_undefined(block->tasks)) {
        lmk_libc_free(block);
        lmk_runtime_panic($mainThread, __lmk_string_new("Unable to allocate task pool block storage.", 41, false));
    }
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
    runtime->schedulerState.budgetUsed = 0;

    while (likely(runtime->schedulerState.budgetUsed < runtime->schedulerState.budget)) {
        lmk_Task* task = null;

        LMK_BENCH_BEGIN(dequeueStart);
        uv_mutex_lock(&runtime->schedulerState.readyLock);
        task = runtime->schedulerState.readyHead;
        if (is_not_undefined(task)) {
            runtime->schedulerState.readyHead = task->next;
            if (is_undefined(runtime->schedulerState.readyHead)) {
                runtime->schedulerState.readyTail = null;
            }
        }
        uv_mutex_unlock(&runtime->schedulerState.readyLock);
        LMK_BENCH_END($runtimeBench.dequeueNs, dequeueStart);

        if (is_undefined(task)) {
            break;
        }

        LMK_BENCH_INC($runtimeBench.dequeueCount);

        task->next = null;
        task->state = lmk_TaskRunning;
        runtime->schedulerState.budgetUsed += 1;

        if (likely(is_not_undefined(task->callback))) {
            task->callback(task, task->data);
        } else {
            lmk_task_complete(task);
        }
    }

    uv_mutex_lock(&runtime->schedulerState.readyLock);
    uint8_t isQueueEmpty = is_undefined(runtime->schedulerState.readyHead);
    if (isQueueEmpty) {
        atomic_store_explicit(&runtime->schedulerState.schedulerActive, false, memory_order_release);
    }
    uv_mutex_unlock(&runtime->schedulerState.readyLock);

    if (isQueueEmpty) {
        uv_idle_stop(&runtime->scheduler);
    }
}

static void __lmk_runtime_process_completions(uv_async_t* asyncHandle) {
    lmk_Runtime* runtime = (lmk_Runtime*)asyncHandle->data;
    uv_mutex_lock(&runtime->completionState.completedLock);
    lmk_OffloadRequest* head = runtime->completionState.completedHead;
    runtime->completionState.completedHead = null;
    runtime->completionState.completedTail = null;
    uv_mutex_unlock(&runtime->completionState.completedLock);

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
    work->next = null;

    // Mutex-based completion queue avoids ABA hazards from lock-free stack pointer reuse.
    uv_mutex_lock(&work->runtime->completionState.completedLock);
    if (is_undefined(work->runtime->completionState.completedTail)) {
        work->runtime->completionState.completedHead = work;
        work->runtime->completionState.completedTail = work;
    } else {
        work->runtime->completionState.completedTail->next = work;
        work->runtime->completionState.completedTail = work;
    }
    uv_mutex_unlock(&work->runtime->completionState.completedLock);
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
    __lmk_task_pool_ensure_lock();

    if (blockSize > 0) {
        $taskPoolBlockSize = blockSize;
    }
}

void lmk_task_pool_deinit(void) {
    __lmk_task_pool_ensure_lock();
    uv_mutex_lock(&$taskPoolLock);
    lmk_TaskPoolBlock* block = $taskPoolBlocks;
    while (is_not_undefined(block)) {
        lmk_TaskPoolBlock* next = block->next;
        lmk_libc_free(block->tasks);
        lmk_libc_free(block);
        block = next;
    }

    $taskPoolBlocks = null;
    $taskPoolFree = null;
    uv_mutex_unlock(&$taskPoolLock);
    uv_mutex_destroy(&$taskPoolLock);
    atomic_store_explicit(&$taskPoolLockReady, false, memory_order_release);
}

lmk_Task* lmk_task_alloc(void) {
    __lmk_task_pool_ensure_lock();
    uv_mutex_lock(&$taskPoolLock);
    if (is_undefined($taskPoolFree)) {
        __lmk_task_pool_expand();
    }

    lmk_Task* task = $taskPoolFree;
    $taskPoolFree = task->next;
    uv_mutex_unlock(&$taskPoolLock);

    memset(task, 0, sizeof(lmk_Task));
    task->state = lmk_TaskCompleted;
    return task;
}

void lmk_task_release(lmk_Task* task) {
    if (is_undefined(task)) {
        return;
    }

    __lmk_task_pool_ensure_lock();
    memset(task, 0, sizeof(lmk_Task));
    uv_mutex_lock(&$taskPoolLock);
    task->next = $taskPoolFree;
    $taskPoolFree = task;
    uv_mutex_unlock(&$taskPoolLock);
}

void lmk_runtime_init(lmk_Runtime* runtime, uv_loop_t* loop, size_t budget) {
    memset(runtime, 0, sizeof(lmk_Runtime));
    runtime->loop = loop;
    runtime->schedulerState.budget = budget == 0 ? 256 : budget;
    atomic_init(&runtime->schedulerState.schedulerActive, false);
    uv_mutex_init(&runtime->schedulerState.readyLock);
    uv_mutex_init(&runtime->completionState.completedLock);

    uv_idle_init(loop, &runtime->scheduler);
    runtime->scheduler.data = runtime;

    uv_async_init(loop, &runtime->wake, __lmk_runtime_process_completions);
    runtime->wake.data = runtime;
}

void lmk_runtime_shutdown(lmk_Runtime* runtime) {
    uv_idle_stop(&runtime->scheduler);
    uv_close((uv_handle_t*)&runtime->scheduler, null);
    uv_close((uv_handle_t*)&runtime->wake, null);
#ifdef LMK_RUNTIME_BENCH
    __lmk_runtime_bench_dump();
#endif
}

void lmk_runtime_enqueue(lmk_Runtime* runtime, lmk_Task* task) {
    if (is_undefined(runtime) || is_undefined(task)) {
        return;
    }

    task->runtime = runtime;
    task->state = lmk_TaskCompleted;
    task->next = null;

    LMK_BENCH_BEGIN(enqueueStart);
    uv_mutex_lock(&runtime->schedulerState.readyLock);
    if (is_undefined(runtime->schedulerState.readyHead)) {
        runtime->schedulerState.readyHead = task;
        runtime->schedulerState.readyTail = task;
    } else {
        runtime->schedulerState.readyTail->next = task;
        runtime->schedulerState.readyTail = task;
    }
    uv_mutex_unlock(&runtime->schedulerState.readyLock);
    LMK_BENCH_END($runtimeBench.enqueueNs, enqueueStart);
    LMK_BENCH_INC($runtimeBench.enqueueCount);

    uint8_t expected = false;
    if (unlikely(atomic_compare_exchange_strong_explicit(
            &runtime->schedulerState.schedulerActive,
            &expected,
            true,
            memory_order_acq_rel,
            memory_order_relaxed))) {
        uv_idle_start(&runtime->scheduler, __lmk_runtime_scheduler_tick);
    }
}

lmk_Task* lmk_task_spawn(lmk_Runtime* runtime, lmk_TaskCallback callback, void* data, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime) {
    LMK_BENCH_BEGIN(spawnStart);
    lmk_Task* task = lmk_task_alloc();
    task->callback = callback;
    task->data = data;
    task->localLifetime = localLifetime;
    task->objectLifetime = objectLifetime;

    lmk_lifetime_pin(localLifetime);
    lmk_lifetime_pin(objectLifetime);
    lmk_runtime_enqueue(runtime, task);
    LMK_BENCH_END($runtimeBench.spawnNs, spawnStart);
    LMK_BENCH_INC($runtimeBench.spawnCount);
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
        task->state = lmk_TaskCompleted;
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
    size_t valuesSize = 0;
    if (__lmk_mul_overflow_size(sizeof(void*), count, &valuesSize)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Frame capture allocation overflow detected.", 42, false));
    }

    lmk_FrameCapture* capture = (lmk_FrameCapture*)lmk_chunk_alloc(lifetime, sizeof(lmk_FrameCapture), lmk_TypeAny);
    capture->count = count;
    capture->values = (void**)lmk_chunk_alloc(lifetime, valuesSize, lmk_TypeAny);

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
