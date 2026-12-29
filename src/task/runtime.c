#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <lmk/values.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__has_feature)
# if __has_feature(address_sanitizer)
#  define LMK_ASAN 1
# endif
#endif
#if defined(LMK_ASAN) || defined(__SANITIZE_ADDRESS__)
#include <sanitizer/common_interface_defs.h>
#define START_SWITCH(slot, base, size) __sanitizer_start_switch_fiber(slot, base, size)
#define END_SWITCH(slot, base, size) __sanitizer_finish_switch_fiber(slot, base, size)
#else
#define START_SWITCH(slot, base, size) ((void)0)
#define END_SWITCH(slot, base, size) ((void)0)
#endif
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

typedef struct __lmk_GlobalTaskQueue {
    uv_mutex_t lock;
    lmk_Task* head;
    lmk_Task* tail;
    atomic_size_t count;
} lmk_GlobalTaskQueue;

static lmk_TaskPoolBlock* $taskPoolBlocks = null;
static lmk_Task* $taskPoolFree = null;
static size_t $taskPoolBlockSize = 1024;
static uv_mutex_t $taskPoolLock;
static uv_once_t taskPoolOnce = UV_ONCE_INIT;
static lmk_GlobalTaskQueue $globalQueue = {0};
static __thread lmk_Runtime* $coopRuntime = null;
static __thread lmk_Task* $coopTask = null;
/* Preserve the default recursion budget. A smaller mapping is opt-in for
 * shallow, high-concurrency workloads. Read once per loop under the same
 * environment lock used by Landmark setters. Both guard pages remain. */
static size_t configured_stack_size(void) {
    size_t kib = 256;
    lm_environment_lock();
    const char *s = getenv("LMK_TASK_STACK_KB");
    if (s && *s) {
        size_t value = 0;
        while (*s >= '0' && *s <= '9' && value <= 8192)
            value = value * 10 + (size_t)(*s++ - '0');
        if (!*s && value >= 64 && value <= 8192) kib = value;
    }
    lm_environment_unlock();
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) abort();
    return ((kib * 1024 + page - 1) / page) * page;
}

/* Bound time spent between libuv polls as well as the dispatch count.
 * Blocking native calls still have to return before this can take effect. */
static bool turn_elapsed(lmk_Runtime *rt) {
    return uv_hrtime() - rt->schedulerState.turnStart >= 1000000;
}

/* At most 32 MiB per loop. A timed operation can park multiple tasks, so
 * reserve room for concurrent operations. Excess stacks are unmapped. */
static const size_t maxIdleCoroutines = 128;

static void __lmk_runtime_handle_unhandled_error(lmk_Runtime* runtime, lmk_Task* task) {
    if (is_undefined(runtime) || is_undefined(task) || is_undefined(task->exception)) {
        return;
    }

    if (is_not_undefined(runtime->owner)) {
        runtime->owner->uncaught_error = task->exception;
    }
    __lmk_runtime_invoke_on_panic(runtime->owner, task->exception);
    lmk_runtime_log_error(task->exception);
    if (is_not_undefined(runtime->owner) && is_not_undefined(runtime->owner->eventLoop)) {
        uv_stop(runtime->owner->eventLoop);
        atomic_store_explicit(&runtime->owner->active, false, memory_order_release);
    }
}

/* Publish the lock only after initialization completes. Like the global
 * queue lock it outlives any individual pool of scheduler records. */
static void init_pool_lock(void) {
    if (uv_mutex_init(&$taskPoolLock)) abort();
}

static void __lmk_task_pool_ensure_lock(void) {
    uv_once(&taskPoolOnce, init_pool_lock);
}

static uv_once_t globalQueueOnce = UV_ONCE_INIT;
static void init_global_queue(void) {
    if (uv_mutex_init(&$globalQueue.lock)) abort();
}

static void __lmk_global_queue_ensure(void) {
    uv_once(&globalQueueOnce, init_global_queue);
}

#ifdef LMK_RUNTIME_BENCH
typedef struct __lmk_RuntimeBench {
    atomic_ullong enqueueCount;
    atomic_ullong dequeueCount;
    atomic_ullong stealCount;
    atomic_ullong spawnCount;
    atomic_ullong enqueueNs;
    atomic_ullong dequeueNs;
    atomic_ullong stealNs;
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
    const unsigned long long stealCount = atomic_load_explicit(&$runtimeBench.stealCount, memory_order_relaxed);
    const unsigned long long spawnCount = atomic_load_explicit(&$runtimeBench.spawnCount, memory_order_relaxed);
    const unsigned long long enqueueNs = atomic_load_explicit(&$runtimeBench.enqueueNs, memory_order_relaxed);
    const unsigned long long dequeueNs = atomic_load_explicit(&$runtimeBench.dequeueNs, memory_order_relaxed);
    const unsigned long long stealNs = atomic_load_explicit(&$runtimeBench.stealNs, memory_order_relaxed);
    const unsigned long long spawnNs = atomic_load_explicit(&$runtimeBench.spawnNs, memory_order_relaxed);

    fprintf(stderr,
            "[LMK_RUNTIME_BENCH] enqueue=%llu dequeue=%llu steal=%llu spawn=%llu enqueue_ns=%llu dequeue_ns=%llu steal_ns=%llu spawn_ns=%llu\n",
            enqueueCount,
            dequeueCount,
            stealCount,
            spawnCount,
            enqueueNs,
            dequeueNs,
            stealNs,
            spawnNs);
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

/* A runnable task has exactly one queue entry. Reuse its scheduler links
 * under the queue lock, independent of waiter and producer lists. Popping
 * detaches both links before dispatch, stealing or recycling the record. */
static void __lmk_task_queue_push_tail(lmk_Task **head, lmk_Task **tail, lmk_Task *task) {
    task->next = NULL;
    task->prev = *tail;
    if (*tail) (*tail)->next = task;
    else *head = task;
    *tail = task;
}

static lmk_Task *pop_task(lmk_Task **head, lmk_Task **tail, lmk_Task *task) {
    if (!task) return NULL;
    if (task->prev) task->prev->next = task->next;
    else *head = task->next;
    if (task->next) task->next->prev = task->prev;
    else *tail = task->prev;
    task->next = task->prev = NULL;
    return task;
}

static void __lmk_runtime_local_push(lmk_Runtime* runtime, lmk_Task* task) {
    uv_mutex_lock(&runtime->schedulerState.localLock);
    __lmk_task_queue_push_tail(&runtime->schedulerState.localHead, &runtime->schedulerState.localTail, task);
    atomic_fetch_add_explicit(&runtime->schedulerState.localSize, 1, memory_order_release);
    uv_mutex_unlock(&runtime->schedulerState.localLock);
}

static lmk_Task* __lmk_runtime_local_pop(lmk_Runtime* runtime) {
    uv_mutex_lock(&runtime->schedulerState.localLock);
    lmk_Task* task = pop_task(&runtime->schedulerState.localHead, &runtime->schedulerState.localTail,
                              runtime->schedulerState.localHead);
    if (is_not_undefined(task)) {
        atomic_fetch_sub_explicit(&runtime->schedulerState.localSize, 1, memory_order_release);
    }
    uv_mutex_unlock(&runtime->schedulerState.localLock);
    return task;
}

/* An initialized context, a saved mapping or a retained lifetime binds
 * even a native state machine to its submitting event loop. */
static bool movable(lmk_Task *task) {
    return !task->resumable && !task->contextInitialized && !task->contextFastPath && !task->stack &&
           !task->localLifetime && !task->objectLifetime;
}

static lmk_Task* __lmk_runtime_local_steal(lmk_Runtime* runtime) {
    uv_mutex_lock(&runtime->schedulerState.localLock);
    /* A saved C stack contains thread-local scheduler and libuv state. */
    lmk_Task* tail = runtime->schedulerState.localTail;
    lmk_Task* task = tail && movable(tail)
        ? pop_task(&runtime->schedulerState.localHead, &runtime->schedulerState.localTail, tail)
        : null;
    if (is_not_undefined(task)) {
        atomic_fetch_sub_explicit(&runtime->schedulerState.localSize, 1, memory_order_release);
    }
    uv_mutex_unlock(&runtime->schedulerState.localLock);
    return task;
}

static void __lmk_runtime_global_push(lmk_Task* task) {
    __lmk_global_queue_ensure();
    uv_mutex_lock(&$globalQueue.lock);
    __lmk_task_queue_push_tail(&$globalQueue.head, &$globalQueue.tail, task);
    atomic_fetch_add_explicit(&$globalQueue.count, 1, memory_order_release);
    uv_mutex_unlock(&$globalQueue.lock);
}

static lmk_Task* __lmk_runtime_global_pop(void) {
    __lmk_global_queue_ensure();
    uv_mutex_lock(&$globalQueue.lock);
    lmk_Task* task = pop_task(&$globalQueue.head, &$globalQueue.tail, $globalQueue.head);
    if (task) atomic_fetch_sub_explicit(&$globalQueue.count, 1, memory_order_release);
    uv_mutex_unlock(&$globalQueue.lock);
    return task;
}

static void __lmk_runtime_scheduler_tick(uv_idle_t *handle);

/* Only the owning loop starts or stops its referenced idle handle. Incoming
 * work from other threads uses uv_async_send, the thread-safe notification.
 * A running scheduler already has a dispatch turn, so local yields need no
 * extra async notification. */
static void __lmk_runtime_activate_scheduler(lmk_Runtime *runtime) {
    if (!atomic_load_explicit(&runtime->schedulerState.schedulerActive, memory_order_relaxed)) {
        if (uv_idle_start(&runtime->scheduler, __lmk_runtime_scheduler_tick)) abort();
        atomic_store_explicit(&runtime->schedulerState.schedulerActive, true, memory_order_release);
    }
}

static void __lmk_runtime_broadcast_global_work(void) {
    size_t totalThreads = lmk_thread_count();
    for (size_t i = 0; i < totalThreads; i++) {
        lmk_Thread* thread = lmk_thread_at(i);
        if (is_undefined(thread) ||
            !atomic_load_explicit(&thread->active, memory_order_acquire)) {
            continue;
        }

        if (!thread->runtime->isolated) uv_async_send(&thread->runtime->wake);
    }
}

static uint8_t __lmk_runtime_on_owner_thread(lmk_Runtime* runtime) {
    if (is_undefined(runtime) || is_undefined(runtime->owner)) {
        return false;
    }
    uv_thread_t current = uv_thread_self();
    return uv_thread_equal(&runtime->owner->threadID, &current);
}

static lmk_Task* __lmk_runtime_steal_from_peers(lmk_Runtime* runtime) {
    if (is_undefined(runtime) ||
        is_undefined(runtime->owner)) {
        return null;
    }

    size_t totalThreads = lmk_thread_count();
    for (size_t i = 0; i < totalThreads; i++) {
        lmk_Thread* thread = lmk_thread_at(i);
        if (is_undefined(thread) ||
            thread == runtime->owner ||
            !atomic_load_explicit(&thread->active, memory_order_acquire)) {
            continue;
        }

        LMK_BENCH_BEGIN(stealStart);
        lmk_Task* task = __lmk_runtime_local_steal(thread->runtime);
        LMK_BENCH_END($runtimeBench.stealNs, stealStart);
        if (is_not_undefined(task)) {
            LMK_BENCH_INC($runtimeBench.stealCount);
            return task;
        }
    }

    return null;
}

static void __lmk_task_pool_expand(void) {
    size_t totalSize = 0;
    if (__lmk_mul_overflow_size(sizeof(lmk_Task), $taskPoolBlockSize, &totalSize)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Task pool expansion overflow detected.", 38, false));
    }

    lmk_TaskPoolBlock* block = (lmk_TaskPoolBlock*)lmk_libc_malloc(sizeof(lmk_TaskPoolBlock));
    if (is_undefined(block)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Unable to allocate task pool block metadata.", 44, false));
    }

    block->count = $taskPoolBlockSize;
    block->tasks = (lmk_Task*)lmk_libc_malloc(totalSize);
    if (is_undefined(block->tasks)) {
        lmk_libc_free(block);
        lmk_runtime_panic($mainThread, __lmk_string_new("Unable to allocate task pool block storage.", 43, false));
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

/* Only the scheduler can recycle a stack, after its callback has returned.
 * A ucontext may contain pointers into itself. Keep the record at its
 * original address and reset all task state except the saved context and
 * its mapping. In particular, never carry a cancellation, trace, exception
 * or arena reference into the next callback. */
static void recycle_coroutine(lmk_Runtime *runtime, lmk_Task *task) {
    if (!task->resumable || task->contextInitialized || !task->stackMapping ||
        runtime->idleCoroutineCount >= maxIdleCoroutines ||
        runtime->idleCoroutineCount >= (32u * 1024 * 1024) / task->stackSize) {
        lmk_task_release(task);
        return;
    }
    uint8_t *record = (uint8_t *)task;
    memset(record, 0, offsetof(lmk_Task, context));
    memset(record + offsetof(lmk_Task, resumable), 0,
           offsetof(lmk_Task, stackSize) - offsetof(lmk_Task, resumable));
    memset(record + offsetof(lmk_Task, prevWaiter), 0,
           sizeof(*task) - offsetof(lmk_Task, prevWaiter));
    task->runtime = runtime; // the loop accounts for this mapping until unmap
    task->next = runtime->idleCoroutines;
    runtime->idleCoroutines = task;
    runtime->idleCoroutineCount++;
}

static uint8_t __lmk_runtime_on_task_post_execute(lmk_Runtime* runtime, lmk_Task* task) {
    if (atomic_load_explicit(&task->exceptionFlag, memory_order_acquire)) {
        if (is_not_undefined(task->catchHandler)) {
            task->catchHandler(task, task->exception, task->catchUserData);
            atomic_store_explicit(&task->exceptionFlag, false, memory_order_release);
            task->exception = null;
            if (task->state != lmk_TaskBlocked) {
                lmk_task_complete(task);
            }
        } else {
            __lmk_runtime_handle_unhandled_error(runtime, task);
            lmk_task_release(task);
            uv_idle_stop(&runtime->scheduler);
            atomic_store_explicit(&runtime->schedulerState.schedulerActive, false, memory_order_release);
            return false;
        }
    }

    runtime->schedulerState.currentTask = null;
    if (task->releasePending) {
        task->releasePending = false;
        recycle_coroutine(runtime, task);
    }
    return true;
}

/* A parked call resumes its own frames. A finished callback ends its ASan
 * fiber and can only resume at the top of the trampoline as a new task. */
static void __lmk_switch_to_scheduler(lmk_Task* task, bool finished) {
    lmk_RuntimeSchedulerState* state = &task->runtime->schedulerState;
    START_SWITCH(finished ? NULL : &task->sanitizerStack, state->schedulerBottom, state->schedulerSize);
    if (swapcontext(&task->context, &state->schedulerContext) < 0) abort();
    if (!finished)
        END_SWITCH(task->sanitizerStack, &state->schedulerBottom, &state->schedulerSize);
}

static void __lmk_runtime_task_trampoline(void) {
    for (;;) {
        lmk_Task *task = $coopTask;
        END_SWITCH(task->sanitizerStack, &task->runtime->schedulerState.schedulerBottom,
                   &task->runtime->schedulerState.schedulerSize);
        if (task->callback) task->callback(task, task->data);
        else lmk_task_complete(task);
        /* A returned native state-machine callback may still be blocked.
         * Only a fully released resumable task enters the idle list. */
        task->contextInitialized = false;
        task->sanitizerStack = NULL;
        __lmk_switch_to_scheduler(task, true);
    }
}

static void __lmk_runtime_prepare_task_context(lmk_Runtime* runtime, lmk_Task* task) {
    if (task->contextInitialized) {
        return;
    }

    if (!task->stack) {
        task->stackSize = runtime->schedulerState.stackSize;
        // A coroutine grows within its own mapping. Inaccessible guard pages
        // prevent stack overflow from corrupting a neighbouring allocation.
        long pageSize = sysconf(_SC_PAGESIZE);
        if (pageSize <= 0) abort();
        size_t page=(size_t)pageSize;
        task->stackMappingSize=task->stackSize+2*page;
        task->stackMapping=mmap(NULL,task->stackMappingSize,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0);
        if (task->stackMapping==MAP_FAILED) abort();
        task->stack=(uint8_t*)task->stackMapping+page;
        if (mprotect(task->stack,task->stackSize,PROT_READ|PROT_WRITE)) abort();
        runtime->schedulerState.stackMappings++;
        runtime->schedulerState.stackBytes += task->stackMappingSize;
    }
    if (getcontext(&task->context) < 0) abort();
    task->context.uc_link = &runtime->schedulerState.schedulerContext;
    task->context.uc_stack.ss_sp = task->stack;
    task->context.uc_stack.ss_size = task->stackSize;
    task->context.uc_stack.ss_flags = 0;
    makecontext(&task->context, __lmk_runtime_task_trampoline, 0);
    task->contextInitialized = true;
}

static void __lmk_runtime_run_task_fast(lmk_Task* task) {
    task->contextFastPath = true;
    if (likely(is_not_undefined(task->callback))) {
        task->callback(task, task->data);
    } else {
        lmk_task_complete(task);
    }
}

static void __lmk_runtime_run_task_coop(lmk_Runtime* runtime, lmk_Task* task) {
    task->contextFastPath = false;
    task->contextYielded = false;
    task->executionBudget = runtime->schedulerState.executionBudget;
    __lmk_runtime_prepare_task_context(runtime, task);

    $coopRuntime = runtime;
    $coopTask = task;
    START_SWITCH(&runtime->schedulerState.sanitizerStack, task->stack, task->stackSize);
    if (swapcontext(&runtime->schedulerState.schedulerContext, &task->context) < 0) abort();
    END_SWITCH(runtime->schedulerState.sanitizerStack, NULL, NULL);
    $coopTask = null;
    $coopRuntime = null;

    if (task->contextYielded && task->state == lmk_TaskRunning) {
        task->state = lmk_TaskCompleted;
        lmk_runtime_enqueue(runtime, task);
    }
}

static void* __lmk_runtime_invoke_offload_worker(lmk_OffloadRequest* work) {
    switch (work->argCount) {
    case 0:
        return work->worker(work->receiver, work->context);
    case 1:
        return work->worker(work->receiver, work->context, work->args[0]);
    case 2:
        return work->worker(work->receiver, work->context, work->args[0], work->args[1]);
    case 3:
        return work->worker(work->receiver, work->context, work->args[0], work->args[1], work->args[2]);
    case 4:
        return work->worker(work->receiver, work->context, work->args[0], work->args[1], work->args[2], work->args[3]);
    case 5:
        return work->worker(work->receiver, work->context, work->args[0], work->args[1], work->args[2], work->args[3], work->args[4]);
    case 6:
        return work->worker(work->receiver, work->context, work->args[0], work->args[1], work->args[2], work->args[3], work->args[4], work->args[5]);
    case 7:
        return work->worker(work->receiver, work->context, work->args[0], work->args[1], work->args[2], work->args[3], work->args[4], work->args[5], work->args[6]);
    default:
        return work->worker(work->receiver, work->context, work->args[0], work->args[1], work->args[2], work->args[3], work->args[4], work->args[5], work->args[6], work->args[7]);
    }
}

static void __lmk_runtime_scheduler_tick(uv_idle_t* handle) {
    lmk_Runtime* runtime = (lmk_Runtime*)handle->data;
    runtime->schedulerState.executionBudgetUsed = 0;
    runtime->schedulerState.turnStart = uv_hrtime();

    while (likely(runtime->schedulerState.executionBudgetUsed < runtime->schedulerState.executionBudget)) {
        lmk_Task* task = null;

        LMK_BENCH_BEGIN(dequeueStart);
        task = __lmk_runtime_local_pop(runtime);
        if (!runtime->isolated && is_undefined(task) && is_not_undefined(runtime->owner)) {
            task = __lmk_runtime_global_pop();
        }
        if (!runtime->isolated && is_undefined(task)) {
            task = __lmk_runtime_steal_from_peers(runtime);
        }
        LMK_BENCH_END($runtimeBench.dequeueNs, dequeueStart);

        if (is_undefined(task)) {
            break;
        }

        LMK_BENCH_INC($runtimeBench.dequeueCount);
        // The source queue charged this pop under its own lock, including
        // a successful steal. The receiving loop never decrements its local
        // count for work taken from a different queue.

        task->runtime = runtime;
        task->state = lmk_TaskRunning;
        runtime->schedulerState.currentTask = task;
        runtime->schedulerState.executionBudgetUsed += 1;

        size_t queueDepth = lmk_runtime_task_load(runtime) + 1;
        if (queueDepth == 1 && !task->resumable && !task->contextInitialized) {
            __lmk_runtime_run_task_fast(task);
        } else {
            __lmk_runtime_run_task_coop(runtime, task);
        }

        if (!__lmk_runtime_on_task_post_execute(runtime, task)) {
            return;
        }
        // Requeued CPU work stays FIFO. Let the provider dispatch timers and
        // readiness callbacks before running another turn of the queue.
        if (turn_elapsed(runtime)) {
            runtime->schedulerState.timeSlices++;
            break;
        }
    }

    if (!lmk_runtime_task_load(runtime)) {
        atomic_store_explicit(&runtime->schedulerState.schedulerActive, false, memory_order_release);
        uv_idle_stop(&runtime->scheduler);
    }
}

static void __lmk_runtime_on_wake(uv_async_t *handle) {
    lmk_Runtime *runtime = handle->data;
    if (lmk_runtime_task_load(runtime)) __lmk_runtime_activate_scheduler(runtime);
}

static void __lmk_runtime_execute_work(uv_work_t* req) {
    lmk_OffloadRequest* work = req->data;
    work->result = __lmk_runtime_invoke_offload_worker(work);
}

static void __lmk_runtime_after_work(uv_work_t* req, int status) {
    lmk_OffloadRequest* work = (lmk_OffloadRequest*)req->data;
    work->status = status;
    if (is_not_undefined(work->complete)) {
        work->complete(work->task, work->result);
    }

    if (is_not_undefined(work->task) && work->task->state == lmk_TaskBlocked) {
        work->task->state = lmk_TaskCompleted;
        lmk_runtime_enqueue(work->runtime, work->task);
    }

    if (is_not_undefined(work->args)) {
        lmk_chunk_dealloc(__static, work->args);
    }
    lmk_chunk_dealloc(__static, work);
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
        task->state = lmk_TaskBlocked;
    }
}

void lmk_task_pool_init(size_t blockSize) {
    __lmk_task_pool_ensure_lock();
    __lmk_global_queue_ensure();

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
    atomic_init(&task->exceptionFlag, false);
    task->executionBudget = 0;
    return task;
}

void lmk_task_release(lmk_Task* task) {
    if (is_undefined(task)) {
        return;
    }

    __lmk_task_pool_ensure_lock();
    if (is_not_undefined(task->stack)) {
        if (task->stackMapping) {
            task->runtime->schedulerState.stackMappings--;
            task->runtime->schedulerState.stackBytes -= task->stackMappingSize;
            munmap(task->stackMapping, task->stackMappingSize);
        }
        else lmk_libc_free(task->stack);
        task->stack = null;
    }
    memset(task, 0, sizeof(lmk_Task));
    uv_mutex_lock(&$taskPoolLock);
    task->next = $taskPoolFree;
    $taskPoolFree = task;
    uv_mutex_unlock(&$taskPoolLock);
}

int lmk_runtime_init(lmk_Runtime* runtime, uv_loop_t* loop, size_t budget) {
    memset(runtime, 0, sizeof(lmk_Runtime));
    runtime->loop = loop;
    runtime->schedulerState.executionBudget = budget == 0 ? 256 : budget;
    atomic_init(&runtime->schedulerState.schedulerActive, false);
    atomic_init(&runtime->schedulerState.localSize, 0);
    runtime->schedulerState.stackSize = configured_stack_size();
    runtime->schedulerState.currentTask = null;
    int status = uv_mutex_init(&runtime->schedulerState.localLock);
    if (status) return status;

    // Collect time inside the I/O provider for EventLoop::idleNanoseconds.
    (void)uv_loop_configure(loop, UV_METRICS_IDLE_TIME);
    status = uv_idle_init(loop, &runtime->scheduler);
    if (status) {
        uv_mutex_destroy(&runtime->schedulerState.localLock);
        return status;
    }
    runtime->scheduler.data = runtime;

    status = uv_async_init(loop, &runtime->wake, __lmk_runtime_on_wake);
    if (status) {
        uv_close((uv_handle_t*)&runtime->scheduler, NULL);
        uv_run(loop, UV_RUN_NOWAIT);
        uv_mutex_destroy(&runtime->schedulerState.localLock);
        return status;
    }
    runtime->wake.data = runtime;
    /*
     * Keep wake notifications functional but do not let this internal async
     * handle keep uv_run(UV_RUN_DEFAULT) alive after user work is done.
     * Outstanding I/O requests/handles still keep the loop alive as expected.
     */
    uv_unref((uv_handle_t*)&runtime->wake);
    return 0;
}

void lmk_runtime_shutdown(lmk_Runtime* runtime) {
    lm_io_shutdown(runtime);
    while (runtime->idleCoroutines) {
        lmk_Task *task = runtime->idleCoroutines;
        runtime->idleCoroutines = task->next;
        runtime->idleCoroutineCount--;
        lmk_task_release(task);
    }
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

    if (task->runtime && task->runtime != runtime && !movable(task))
        lm_fail("Cannot migrate an owner-bound task");
    task->next = null;
    task->prev = null;
    task->runtime = runtime;
    task->state = lmk_TaskCompleted;

    LMK_BENCH_BEGIN(enqueueStart);
    bool foreign = runtime->owner && !__lmk_runtime_on_owner_thread(runtime);
    if (foreign && !runtime->isolated && movable(task)) {
        __lmk_runtime_global_push(task);
        __lmk_runtime_broadcast_global_work();
    } else {
        __lmk_runtime_local_push(runtime, task);
        if (foreign) uv_async_send(&runtime->wake);
        else __lmk_runtime_activate_scheduler(runtime);
    }
    LMK_BENCH_END($runtimeBench.enqueueNs, enqueueStart);
    LMK_BENCH_INC($runtimeBench.enqueueCount);
}

static lmk_Task* __lmk_spawn(lmk_Runtime* runtime, lmk_TaskCallback callback, void* data,
                             lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime, bool resumable) {
    LMK_BENCH_BEGIN(spawnStart);
    // Managed pins are acquired and released on the same loop. Reject a
    // foreign submission before taking a reference that it cannot release.
    if ((localLifetime || objectLifetime) && runtime->owner &&
        !__lmk_runtime_on_owner_thread(runtime) &&
        ((localLifetime && localLifetime->region) || (objectLifetime && objectLifetime->region)))
        lm_wrong_lifetime_owner();
    lmk_Task *task;
    // Only lmk_task_spawn_resumable checks and guarantees owner-loop access.
    if (resumable && runtime->idleCoroutines) {
        task = runtime->idleCoroutines;
        runtime->idleCoroutines = task->next;
        runtime->idleCoroutineCount--;
        atomic_init(&task->exceptionFlag, false);
        // A native call may have changed the previous callback's signal
        // mask. Start the next callback with the scheduler's saved mask.
        task->context.uc_sigmask = runtime->schedulerState.schedulerContext.uc_sigmask;
        task->contextInitialized = true;
    } else {
        task = lmk_task_alloc();
    }
    task->resumable = resumable;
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

lmk_Task* lmk_task_spawn(lmk_Runtime* rt, lmk_TaskCallback cb, void* data, lmk_Lifetime* local, lmk_Lifetime* object) {
    return __lmk_spawn(rt, cb, data, local, object, false);
}

lmk_Task* lmk_task_spawn_resumable(lmk_Runtime* rt, lmk_TaskCallback cb, void* data, lmk_Lifetime* local, lmk_Lifetime* object) {
    if (!rt || !__lmk_runtime_on_owner_thread(rt)) lm_fail("Cannot create a continuation on a foreign event loop");
    return __lmk_spawn(rt, cb, data, local, object, true);
}

/* The caller has already registered exactly one wakeup source. Parking
 * hands control to libuv without adding the task to the runnable queue. */
void lmk_task_park(void) {
    if (!$coopTask || !$coopTask->resumable) lm_fail("No resumable task to park");
    $coopTask->state = lmk_TaskBlocked;
    $coopRuntime->schedulerState.parked++;
    __lmk_switch_to_scheduler($coopTask, false);
    $coopRuntime->schedulerState.parked--;
}

lmk_Task* lmk_task_current(void) {
    return $coopTask;
}

void lmk_task_complete(lmk_Task* task) {
    if (is_undefined(task)) {
        return;
    }

    if (is_not_undefined(task->runtime) &&
        task->runtime->schedulerState.currentTask == task) {
        task->state = lmk_TaskCompleted;
        atomic_store_explicit(&task->exceptionFlag, false, memory_order_release);
        task->exception = null;
        task->catchHandler = null;
        task->catchUserData = null;
        lmk_lifetime_unpin(task->localLifetime);
        lmk_lifetime_unpin(task->objectLifetime);
        task->localLifetime = null;
        task->objectLifetime = null;
        task->releasePending = true;
        return;
    }

    task->state = lmk_TaskCompleted;
    atomic_store_explicit(&task->exceptionFlag, false, memory_order_release);
    task->exception = null;
    task->catchHandler = null;
    task->catchUserData = null;
    lmk_lifetime_unpin(task->localLifetime);
    lmk_lifetime_unpin(task->objectLifetime);
    lmk_task_release(task);
}

void lmk_task_set_catch(lmk_Task* task, lmk_TaskCatchCallback handler, void* userData) {
    if (is_undefined(task)) {
        return;
    }
    task->catchHandler = handler;
    task->catchUserData = userData;
}

void lmk_task_raise_error(lmk_Task* task, lmk_Lifetime* lifetime, const char* code, const char* reason, const char* message) {
    if (is_undefined(task)) {
        return;
    }

    lmk_Lifetime* target = is_not_undefined(lifetime) ? lifetime
                          : (is_not_undefined(task->localLifetime) ? task->localLifetime : __static);
    if (target==__static && task->landmarkHandle) {
        task->exception=lm_new_block(sizeof(*task->exception));
        *task->exception=(lmk_LandmarkError){
            .message=lm_text(message ? message : "",message ? strlen(message) : 0),
            .code=lm_text(code ? code : "",code ? strlen(code) : 0),
            .reason=lm_stack_trace(lm_text(reason ? reason : "",reason ? strlen(reason) : 0)),
        };
    } else task->exception = lmk_runtime_error_new(target, code, reason, message);
    atomic_store_explicit(&task->exceptionFlag, true, memory_order_release);
}

bool lm_task_should_cancel(void) {
    lmk_Task *task = lmk_task_current();
    return task ? !task->cleanupDepth && task->cancellationRequested : lm_worker_cancelled();
}

void lmk_task_yield(void) {
    if (is_undefined($coopRuntime) || is_undefined($coopTask) || $coopTask->contextFastPath) {
        return;
    }

    if (lm_task_should_cancel()) return;

    if ($coopTask->executionBudget > 0) {
        $coopTask->executionBudget -= 1;
    }

    if ($coopTask->executionBudget > 0 &&
        (($coopTask->executionBudget & 15) || !turn_elapsed($coopRuntime))) {
        return;
    }

    $coopTask->executionBudget = $coopRuntime->schedulerState.executionBudget;
    $coopTask->contextYielded = true;
    __lmk_switch_to_scheduler($coopTask, false);
}

void landmark_task_yield(void) {
    lmk_task_yield();
}

lmk_Task* lmk_runtime_offload(lmk_Runtime* runtime,
                              lmk_Context parentContext,
                              lmk_OffloadWorkUnified worker,
                              lmk_OffloadComplete complete,
                              void* optionalReceiver,
                              size_t argCount,
                              ...) {
    if (is_undefined(runtime) || is_undefined(worker) || argCount > 8) {
        return null;
    }

    lmk_Task* task = lmk_task_alloc();
    task->runtime = runtime;
    task->state = lmk_TaskBlocked;

    lmk_OffloadRequest* request = (lmk_OffloadRequest*)lmk_chunk_alloc(__static, sizeof(lmk_OffloadRequest), lmk_TypeRunnable);
    memset(request, 0, sizeof(lmk_OffloadRequest));

    request->runtime = runtime;
    request->task = task;
    request->worker = worker;
    request->complete = complete;
    request->context = parentContext;
    request->receiver = optionalReceiver;
    request->argCount = argCount;
    request->work.data = request;

    if (request->argCount > 0) {
        request->args = (void**)lmk_chunk_alloc(__static, sizeof(void*) * request->argCount, lmk_TypeRunnable);
        va_list args;
        va_start(args, argCount);
        for (size_t i = 0; i < request->argCount; i++) {
            request->args[i] = va_arg(args, void*);
        }
        va_end(args);
    }

    int status = uv_queue_work(runtime->loop, &request->work, __lmk_runtime_execute_work, __lmk_runtime_after_work);
    if (status < 0) {
        if (is_not_undefined(request->args)) {
            lmk_chunk_dealloc(__static, request->args);
        }
        lmk_chunk_dealloc(__static, request);
        lmk_task_release(task);
        return null;
    }

    return task;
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

static bool completer_settled(const lmk_Completer* completer) {
    return completer->state == lmk_CompleterReady ||
           completer->state == lmk_CompleterCompleted ||
           completer->state == lmk_CompleterCancelled;
}

void lmk_completer_yield(lmk_Completer* completer, void* value) {
    if (completer_settled(completer)) return;
    completer->state = lmk_CompleterYielded;
    completer->value = value;
}

void lmk_completer_resolve(lmk_Completer* completer, void* value) {
    if (completer_settled(completer)) return;
    completer->state = lmk_CompleterReady;
    completer->value = value;
}

uint8_t lmk_completer_poll(lmk_Completer* completer, lmk_Task* task) {
    if (is_undefined(completer) || completer->state == lmk_CompleterCancelled || completer->state == lmk_CompleterCompleted) {
        return true;
    }

    // A callback may resolve between polls or cancel during a poll.
    // Preserve either decision before writing another transitional state.
    if (completer->state != lmk_CompleterReady) {
        completer->state = lmk_CompleterRunning;
        bool done = is_not_undefined(completer->poll) && completer->poll(completer, task);
        if (completer->state == lmk_CompleterCancelled) return true;
        if (done) completer->state = lmk_CompleterReady;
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
    lmk_CompleterTaskData* payload = lmk_chunk_alloc(__static, sizeof(lmk_CompleterTaskData), lmk_TypeRunnable);
    payload->completer = completer;
    payload->userData = data;
    return lmk_task_spawn(runtime, __lmk_completer_task_callback, payload, localLifetime, objectLifetime);
}

lmk_FrameCapture* lmk_frame_capture(lmk_Lifetime* lifetime, size_t count, ...) {
    size_t valuesSize = 0;
    if (__lmk_mul_overflow_size(sizeof(void*), count, &valuesSize)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Frame capture allocation overflow detected.", 43, false));
    }

    lmk_FrameCapture* capture = lmk_chunk_alloc(lifetime, sizeof(lmk_FrameCapture), lmk_TypeAny);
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

size_t lmk_runtime_task_load(lmk_Runtime* runtime) {
    if (is_undefined(runtime)) {
        return 0;
    }

    size_t local = atomic_load_explicit(&runtime->schedulerState.localSize, memory_order_acquire);
    return local + (runtime->isolated || !runtime->owner ? 0 :
        atomic_load_explicit(&$globalQueue.count, memory_order_acquire));
}

/* Check before a generated function recurses again. Guard pages also catch
 * unexpectedly large native calls that cannot insert a Landmark probe. */
void lm_stack_probe(void) {
    const lmk_Task *task=lmk_task_current();
    if (!task || !task->stack) return;
    uintptr_t frame=(uintptr_t)__builtin_frame_address(0);
    uintptr_t low=(uintptr_t)task->stack;
    if (frame >= low && frame-low < 16384) lm_fail("Task stack exhausted");
}
