#ifdef NDEBUG
#undef NDEBUG
#endif
#include <lmk/values.h>
#include <assert.h>
#include <fenv.h>
#include <stdlib.h>

/* A yield returns to the same C call frame, even after the queue shrinks
 * to one runnable task. Re-entering the producer would increment twice. */
static unsigned starts;
static void produce(void *capture, void *result) {
    lmk_Task *self = lmk_task_current();
    starts++;
    int before = *(int *)capture;
    lm_yield();
    (void)lm_await(lm_sleep(1), sizeof(uint8_t));
    assert(lmk_task_current() == self);
    *(int *)result = before + 1;
}

static void follow(void *capture, void *result) {
    int first = *(const int *)lm_await(capture, sizeof(int));
    int again = *(const int *)lm_await(capture, sizeof(int));
    assert(first == again);
    *(int *)result = first + again;
}

static void simple(void *capture, void *result) {
    lmk_Task *task = lmk_task_current();
    assert(!task->cancellationRequested && !task->cleanupDepth && !task->awaitError);
    assert(!task->waitingHandle && !task->regionFrame);
    *(int *)result = *(const int *)capture;
}

/* Force more live stacks than the loop can cache. All producers park
 * before the first one returns. An old result must survive both stack
 * recycling and the release of excess mappings. */
static void park_once(void *capture, void *result) {
    lmk_Task *producer = lmk_task_current();
    lm_yield();
    assert(producer == lmk_task_current());
    simple(capture, result);
}

static void test_reuse(lmk_Runtime *runtime) {
    int answer = 42;
    lm_Task *batch[160];
    lm_Task *cancelled = lm_spawn(simple, &answer, sizeof(answer));
    assert(lm_task_cancel(&cancelled));
    assert(lm_await_discard(cancelled) == LM_AWAIT_TARGET_CANCELLED);
    for (size_t i = 0; i < 160; ++i)
        batch[i] = lm_spawn(park_once, &answer, sizeof(answer));
    for (size_t i = 0; i < 160; ++i)
        assert(*(const int *)lm_await(batch[i], sizeof(answer)) == answer);
    size_t limit = (32u * 1024 * 1024) / lmk_task_current()->stackSize;
    if (limit > 128) limit = 128;
    assert(runtime->idleCoroutineCount == limit);
    assert(lm_loop_cached_stacks() == (int64_t)limit);
    assert(lm_loop_stack_bytes() == (int64_t)((limit + 1) * lmk_task_current()->stackMappingSize));
    lmk_Task *idle = runtime->idleCoroutines;
    uint8_t *stack = idle->stack;
    lm_Task *next = lm_spawn(simple, &answer, sizeof(answer));
    assert(*(const int *)lm_await(next, sizeof(answer)) == answer);
    assert(runtime->idleCoroutines == idle && idle->stack == stack);
    assert(*(const int *)lm_await(batch[0], sizeof(answer)) == answer);
}

/* A native completion thread can signal a waiting continuation. It may
 * neither drive the destination loop nor make the suspended stack stealable. */
static void foreign_wake(void *arg) {
    lmk_Task *waiting = arg;
    lmk_runtime_enqueue(waiting->runtime, waiting);
}

static void wait_on_owner(void *capture, void *out) {
    lmk_Task *self = lmk_task_current();
    uv_thread_t owner = uv_thread_self();
    *(lmk_Task **)capture = self;
    lmk_task_park();
    uv_thread_t resumed = uv_thread_self();
    assert(uv_thread_equal(&owner, &resumed));
    assert(self == lmk_task_current());
    *(int *)out = 17;
}

static void test_foreign_wakeup(lmk_Runtime *rt) {
    lmk_Task *waiting = NULL;
    lm_Task *job = lm_spawn(wait_on_owner, &waiting, sizeof(int));
    lm_yield();
    assert(waiting && lm_loop_parked() == 1);
    uv_thread_t thread;
    assert(!uv_thread_create(&thread, foreign_wake, waiting));
    assert(!uv_thread_join(&thread));
    assert(atomic_load(&rt->schedulerState.localSize) == 1);
    assert(*(const int *)lm_await(job, sizeof(int)) == 17);
    assert(!lmk_runtime_task_load(rt) && !lm_loop_parked());
}

static uint8_t cancel_poll(lmk_Completer *completer, lmk_Task *task) {
    (void)task;
    completer->state = lmk_CompleterCancelled;
    return false;
}

static void test_completers(lmk_Task *entry) {
    int first = 21, late = 99;
    lmk_Completer raw = {.poll = cancel_poll};
    lmk_completer_resolve(&raw, &first);
    lmk_completer_yield(&raw, &late);
    assert(lmk_completer_poll(&raw, entry));
    lmk_completer_resolve(&raw, &late);
    assert(raw.state == lmk_CompleterCompleted && raw.value == &first);
    lmk_Completer cancelled = {.poll = cancel_poll};
    assert(lmk_completer_poll(&cancelled, entry));
    lmk_completer_resolve(&cancelled, &late);
    assert(cancelled.state == lmk_CompleterCancelled);

    lm_Task *manual = lm_task_pending(sizeof(first));
    assert(!lm_task_completed(&manual));
    assert(entry->runtime->schedulerState.pendingResults == 0);
    lm_Task *waiting = lm_spawn(follow, manual, sizeof(first));
    lm_yield();
    assert(lm_loop_parked() == 1 && lm_loop_runnable() == 0);
    assert(lm_task_resolve(manual, &first, sizeof(first)));
    assert(lm_loop_runnable() == 1);
    first = 0; // The result owns a copy independent of the producer's stack.
    assert(!lm_task_resolve(manual, &late, sizeof(late)));
    assert(!lm_task_cancel(&manual));
    assert(*(const int *)lm_await(waiting, sizeof(int)) == 42);
    assert(!lm_loop_parked() && !lm_loop_runnable());
    lm_Task *unused = lm_task_pending(sizeof(int));
    assert(lm_task_cancel(&unused));
    assert(!lm_task_resolve(unused, &late, sizeof(late)));
    assert(entry->runtime->schedulerState.pendingResults == 0);
}

/* Two tasks keep conflicting FP control settings across scheduler turns.
 * A third dispatch reuses a completed stack and must inherit the scheduler
 * environment. The system backend follows the host's ucontext FP rules. */
#ifndef LMK_CONTEXT_SYSTEM
static void round_task(void *capture, void *out) {
    int mode = *(int *)capture;
    assert(fegetround() == FE_TONEAREST);
    assert(!fesetround(mode));
    for (int i = 0; i < 256; i++) {
        lm_yield();
        assert(fegetround() == mode);
    }
    *(int *)out = mode;
}

static void test_rounding(void) {
    int down = FE_DOWNWARD, up = FE_UPWARD;
    lm_Task *a = lm_spawn(round_task, &down, sizeof(int));
    lm_Task *b = lm_spawn(round_task, &up, sizeof(int));
    assert(*(const int *)lm_await(a, sizeof(int)) == down);
    assert(*(const int *)lm_await(b, sizeof(int)) == up);
    assert(fegetround() == FE_TONEAREST);
    a = lm_spawn(round_task, &up, sizeof(int));
    assert(*(const int *)lm_await(a, sizeof(int)) == up);
}
#endif

void lmk_main(lmk_Environment *env) {
    lmk_Task *entry = lmk_task_current();
    assert(entry && entry->runtime == env->thread->runtime);
    if (env->argc == 2) {
        // Meson supplies the expected usable size in KiB.
        assert(entry->stackSize == strtoul(env->argv[1], NULL, 10) * 1024);
    }
#ifndef LMK_CONTEXT_SYSTEM
    test_rounding();
#endif
    test_completers(entry);
    test_foreign_wakeup(entry->runtime);

    int input = 20;
    lm_Task *shared = lm_spawn(produce, &input, sizeof(int));
    assert(!lm_task_ready(&shared));
    lm_Task *waiters[16];
    for (size_t i = 0; i < 16; i++)
        waiters[i] = lm_spawn(follow, shared, sizeof(int));

    for (size_t i = 0; i < 16; i++) {
        int value = *(const int *)lm_await(waiters[i], sizeof(int));
        assert(value == 42);
    }

    /* Force repeated control block reuse. A handle must continue to read the
     * original result after the pool recycles its producer's scheduler slot. */
    for (int i = 0; i < 300; i++) {
        lm_Task *next = lm_spawn(simple, &i, sizeof(int));
        int actual = *(const int *)lm_await(next, sizeof(int));
        assert(i == actual);
    }
    int original = *(const int *)lm_await(shared, sizeof(int));
    assert(lm_task_ready(&shared) && original == 21 && starts == 1);
    assert(lmk_task_current() == entry);
    assert(entry->runtime->idleCoroutineCount > 0);
    test_reuse(entry->runtime);
    assert(entry->runtime->schedulerState.pendingResults == 0);
}
