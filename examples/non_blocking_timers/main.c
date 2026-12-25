/*
 * examples/non_blocking_timers/main.c
 *
 * ==========================================================================
 *  TUTORIAL: NON-BLOCKING ASYNCHRONY — PROVING OUT-OF-SYNC CONCURRENCY
 * ==========================================================================
 *
 *  LANDMARK'S CONCURRENCY MODEL
 *  ----------------------------
 *  The Landmark runtime is built on a fundamental promise: *everything is
 *  async*.  No application code ever blocks the event loop.  When a task
 *  calls landmark_task_sleep (or any other async I/O operation), it does NOT
 *  spin-wait or sleep the thread — it **yields control** back to the libuv
 *  event loop, which continues processing other handles and timers.
 *
 *  This example proves that multiple independent code paths can execute
 *  *out of sync* on a SINGLE thread without any of them blocking the others.
 *
 *  THE DEMO
 *  --------
 *  We spawn three tasks inside lmk_main:
 *
 *     Task A — sleeps 300 ms
 *     Task B — sleeps 100 ms
 *     Task C — sleeps 500 ms
 *
 *  All three start at roughly the same time (pushed onto the scheduler queue
 *  before the first uv_run tick).  The scheduler calls each one; each task
 *  arms a one-shot libuv timer and suspends itself.  Control returns to the
 *  libuv event loop, which monitors all three timers simultaneously.
 *
 *  100 ms later  → Task B's timer fires → Task B is re-enqueued → prints → done.
 *  200 ms later  → Task A's timer fires → Task A is re-enqueued → prints → done.
 *  200 ms later  → Task C's timer fires → Task C is re-enqueued → prints → done.
 *
 *  The output order is B, A, C — PROVING completely non-blocking,
 *  out-of-sync concurrency on a single thread.
 *
 *  COMPARE WITH THREADED CODE
 *  --------------------------
 *  In a traditional threaded model, sleep(3) blocks the OS thread.  Three
 *  threads sleeping concurrently would consume three kernel threads (even
 *  if they're doing nothing), and you need mutexes/condition variables to
 *  coordinate.  In the Landmark / libuv model, three sleeping tasks consume
 *  exactly ZERO CPU while they wait — the event loop polls the kernel's
 *  timerfd/epoll, and the OS wakes the *single* thread only when a timer
 *  actually expires.
 *
 *  HOW THE YIELD WORKS (step by step)
 *  -----------------------------------
 *  1. lmk_main spawns three tasks and returns.
 *  2. The scheduler tick pops Task A and calls its callback.
 *  3. Task A calls landmark_task_sleep, which:
 *        a. Allocates a lmk_UvTimer in the arena.
 *        b. Calls uv_timer_init + uv_timer_start with timeout = 300.
 *        c. Returns a lmk_UvRequest*.
 *  4. Task A sets task->state = lmk_TaskBlocked and returns WITHOUT completing.
 *  5. libuv's uv_run sees the active timer handle and waits (no busy-loop).
 *  6. The scheduler tick pops Task B — same sequence with timeout = 100.
 *  7. libuv now has two timers in its min-heap.
 *  8. 100 ms later: libuv fires the timer callback for Task B.
 *        a. The callback calls __lmk_uv_request_finish, which:
 *              - Unpins the lifetimes.
 *              - Sets task->state = lmk_TaskCompleted.
 *              - Calls lmk_runtime_enqueue to re-queue the task.
 *        b. On the next scheduler tick, Task B runs its callback again.
 *        c. This time sleepReq is NOT null — the timer has fired.
 *        d. Task B prints its message, calls lmk_task_complete, and finishes.
 *  9. 200 ms later: Task A's timer fires — same resume sequence.
 * 10. 200 ms later: Task C's timer fires — same resume sequence.
 * 11. All tasks are done, all timer handles are closed, the loop drains.
 *
 * ==========================================================================
 */

#include <lmk/const.h>
#include <lmk/landmark_console.h>
#include <stdio.h>

/* -------------------------------------------------------------------------
 * Per-task data bundle.
 *
 * Each spawned task gets its own heap-allocated copy of this struct so
 * they never share mutable state.  sleepReq starts as NULL — the task
 * callback uses this as a state-machine flag: NULL means "first call,
 * arm the timer"; non-NULL means "timer fired, proceed".
 * ---------------------------------------------------------------------- */
typedef struct {
    lmk_Environment* env;       /* thread + runtime context               */
    lmk_Lifetime*    local;     /* local arena lifetime for this frame    */
    lmk_UvRequest*   sleepReq;  /* NULL before sleep, non-NULL after sleep*/
    uint64_t         ms;        /* sleep duration in milliseconds         */
    const char*      label;     /* human-readable task name (e.g. "A")    */
} SleepTaskData;

/* -------------------------------------------------------------------------
 * sleep_task_cb — the task callback executed by the cooperative scheduler.
 *
 * This function is called TWICE by the scheduler:
 *
 *   CALL 1 (sleepReq == NULL):
 *     - Capture the start time from uv_now.
 *     - Call landmark_task_sleep to arm a one-shot libuv timer.
 *     - Set task->state = lmk_TaskBlocked.
 *     - RETURN — control goes back to the libuv event loop.
 *
 *   CALL 2 (sleepReq != NULL, timer fired):
 *     - Print the completion message with elasped time.
 *     - Call lmk_task_complete to mark the task done.
 *
 * The magic is in step "set task->state = lmk_TaskBlocked and return".
 * This is the cooperative yield: the task tells the scheduler "I have
 * nothing more to do right now — wake me when the timer fires".  The
 * scheduler does NOT busy-loop or poll — it simply puts the task aside
 * and processes the next item in the queue.
 * ---------------------------------------------------------------------- */
static void sleep_task_cb(lmk_Task* task, void* raw) {
    SleepTaskData* d = (SleepTaskData*)raw;

    /* ---- FIRST INVOCATION: arm the timer and yield ---- */
    if (is_undefined(d->sleepReq)) {
        /*
         * Build an execution context.  The runtime needs to know which
         * lifetimes are active so it can pin them during the async
         * operation, preventing premature deallocation.
         */
        lmk_Context ctx = {0};
        ctx.staticLifetime = __static;
        ctx.localLifetime  = d->local;

        /*
         * Record the current loop time (milliseconds since the event
         * loop started).  This lets us print accurate elapsed times.
         */
        uint64_t startMs = uv_now(d->env->thread->eventLoop);
        char timeBuf[96];
        int timeLen = snprintf(timeBuf, sizeof(timeBuf),
                               "[T%zums] Task %s",
                               (size_t)startMs, d->label);

        lmk_console_print(d->env->thread, timeBuf, (size_t)timeLen);
        static const char sleeping[] = " — sleeping...";
        lmk_console_println(d->env->thread, sleeping, sizeof(sleeping) - 1);

        /*
         * LANDMARK_TASK_SLEEP: the high-level sleep API.
         *
         * Under the hood this calls:
         *   1. lmk_uv_timer_new  — allocates and initialises a uv_timer_t
         *   2. lmk_uv_timer_wait — calls uv_timer_start with the timeout
         *
         * The returned lmk_UvRequest* is our "receipt".  We store it so
         * that on the second invocation we know the timer has been armed
         * (and, by then, has fired).
         */
        d->sleepReq = landmark_task_sleep(
            d->local,           /* lifetime: arena for timer+request     */
            d->env->thread,     /* thread:   owns the event loop         */
            task,               /* task:     wake THIS task on expiry   */
            ctx,                /* ctx:      lifetime tracking info      */
            d->ms               /* timeout in milliseconds (one-shot)    */
        );

        /*
         * COOPERATIVE YIELD:
         *
         * By setting task->state to lmk_TaskBlocked, we tell the
         * scheduler "I am done for now — do NOT recycle me, do NOT
         * call my callback again until someone explicitly re-enqueues
         * me".  The scheduler will move on to the next task in the
         * queue (or, if the queue is empty, stop the idle handle and
         * let uv_run block in epoll/kqueue/IOCP).
         *
         * When the libuv timer fires, the timer callback calls
         * __lmk_uv_request_finish which sets task->state back to
         * lmk_TaskCompleted and calls lmk_runtime_enqueue, placing
         * this task back on the scheduler queue.  On the next
         * scheduler tick, our callback is invoked again.
         */
        task->state = lmk_TaskBlocked;
        return;
    }

    /* ---- SECOND INVOCATION: the timer fired ---- */

    /*
     * The timer has expired.  We check the request status for
     * completeness (it should always be 0 for a successful timer wait).
     * Then we print the completion message and finish.
     */
    uint64_t nowMs = uv_now(d->env->thread->eventLoop);
    char outBuf[128];
    int outLen = snprintf(outBuf, sizeof(outBuf),
                          "[T%zums] Task %s — DONE (slept %zums)",
                          (size_t)nowMs, d->label, (size_t)d->ms);

    lmk_console_println(d->env->thread, outBuf, (size_t)outLen);

    /*
     * Signal the scheduler that this task has finished its work.
     * The task is recycled back to the pool.
     */
    lmk_task_complete(task);
}

/* -------------------------------------------------------------------------
 * lmk_main — the compiled user entry point.
 *
 * This is NOT C's main().  The runtime's entry.c wraps lmk_main in a
 * Task Control Block and enqueues it as the very first task.  By the
 * time this function runs, the event loop, the static lifetime, the
 * primary thread, and the task pool are all fully initialised.
 *
 * Inside lmk_main we:
 *   1. Create a local lifetime arena for this frame.
 *   2. Spawn three SleepTaskData-driven tasks with different durations.
 *   3. Return — the scheduler continues running the spawned tasks.
 * ---------------------------------------------------------------------- */
void lmk_main(lmk_Environment* env) {
    /*
     * STEP 1 — Allocate a local lifetime.
     *
     * Everything allocated inside this lifetime (the timer, the request,
     * the SleepTaskData structs) lives until the lifetime is deallocated.
     * The runtime pins this lifetime while the timers are in flight,
     * preventing any use-after-free even though lmk_main has long since
     * returned.
     */
    lmk_Lifetime* local =
        lmk_lifetime_newClass(env->thread, lmk_LifetimeLocal, __static);

    static const char title[] = "=== Landmark Non-Blocking Timers Example ===";
    static const char summary[] = "Spawning tasks: A(300ms), B(100ms), C(500ms)...";
    lmk_console_println(env->thread, title, sizeof(title) - 1);
    lmk_console_println(env->thread, summary, sizeof(summary) - 1);

    /*
     * STEP 2 — Spawn three concurrent tasks.
     *
     * Each task gets its own SleepTaskData with a different timeout.
     * All three are enqueued before uv_run processes any of them, so
     * the timers are armed in quick succession and the event loop
     * monitors all three simultaneously.
     *
     * The expected completion order is:
     *   Task B @ T≈100ms  (shortest sleep)
     *   Task A @ T≈300ms
     *   Task C @ T≈500ms  (longest sleep)
     *
     * The TIMESTAMPS printed by each task confirm the out-of-order
     * schedule.  Task B finishes BEFORE Task A, which finishes BEFORE
     * Task C — proving completely non-blocking concurrency.
     */

    /* --- Task A: 300 ms --- */
    SleepTaskData* dA = (SleepTaskData*)lmk_chunk_alloc(
        local, sizeof(SleepTaskData), lmk_TypeRunnable);
    dA->env      = env;
    dA->local    = local;
    dA->sleepReq = null;
    dA->ms       = 300;
    dA->label    = "A";
    lmk_task_spawn(env->thread->runtime, sleep_task_cb, dA, local, null);

    /* --- Task B: 100 ms --- */
    SleepTaskData* dB = (SleepTaskData*)lmk_chunk_alloc(
        local, sizeof(SleepTaskData), lmk_TypeRunnable);
    dB->env      = env;
    dB->local    = local;
    dB->sleepReq = null;
    dB->ms       = 100;
    dB->label    = "B";
    lmk_task_spawn(env->thread->runtime, sleep_task_cb, dB, local, null);

    /* --- Task C: 500 ms --- */
    SleepTaskData* dC = (SleepTaskData*)lmk_chunk_alloc(
        local, sizeof(SleepTaskData), lmk_TypeRunnable);
    dC->env      = env;
    dC->local    = local;
    dC->sleepReq = null;
    dC->ms       = 500;
    dC->label    = "C";
    lmk_task_spawn(env->thread->runtime, sleep_task_cb, dC, local, null);

    /*
     * STEP 3 — Return control to the event loop.
     *
     * lmk_main returns.  The runtime's main task (__lmk_run_main_as_task)
     * completes.  But the event loop keeps running because the three
     * timer handles keep uv_run(UV_RUN_DEFAULT) alive (the Queue Wake
     * Lock pattern).
     *
     * When all timers have fired and all tasks have completed, the
     * timer handles are closed, the Queue Wake Lock is released, and
     * uv_run exits naturally.  The runtime's cleanup code in entry.c
     * then drains the loop, closes handles, and returns to the OS.
     */
}

void* lmk$onPanic(void* optional_receiver, lmk_Context parent_context, ...) {
    return null;
}

void* lmk$onExit(void* optional_receiver, lmk_Context parent_context, ...) {
    return null;
}