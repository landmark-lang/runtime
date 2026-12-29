#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <lmk/values.h>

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
    assert(runtime->idleCoroutineCount == 128);
    lmk_Task *idle = runtime->idleCoroutines;
    uint8_t *stack = idle->stack;
    lm_Task *next = lm_spawn(simple, &answer, sizeof(answer));
    assert(*(const int *)lm_await(next, sizeof(answer)) == answer);
    assert(runtime->idleCoroutines == idle && idle->stack == stack);
    assert(*(const int *)lm_await(batch[0], sizeof(answer)) == answer);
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
    assert(lm_task_resolve(manual, &first, sizeof(first)));
    first = 0; // The result owns a copy independent of the producer's stack.
    assert(!lm_task_resolve(manual, &late, sizeof(late)));
    assert(!lm_task_cancel(&manual));
    assert(*(const int *)lm_await(waiting, sizeof(int)) == 42);
    lm_Task *unused = lm_task_pending(sizeof(int));
    assert(lm_task_cancel(&unused));
    assert(!lm_task_resolve(unused, &late, sizeof(late)));
    assert(entry->runtime->schedulerState.pendingResults == 0);
}

void lmk_main(lmk_Environment *env) {
    lmk_Task *entry = lmk_task_current();
    assert(entry && entry->runtime == env->thread->runtime);
    test_completers(entry);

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
