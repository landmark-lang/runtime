/* One CPU-bound coroutine competes with a ready descriptor and a timer on
 * its own loop. Check progress in work units rather than wall-clock cutoffs
 * so a descheduled test runner cannot fail a latency assertion. */
#include <lmk/values.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <unistd.h>

static uv_timer_t timer;
static uv_poll_t poller;
static int ends[2];
static uint64_t started, timerNs, ioNs;
static unsigned polls;

static void on_timer(uv_timer_t *handle) {
    timerNs = uv_hrtime() - started;
    uv_close((uv_handle_t *)handle, NULL);
}

static void on_readable(uv_poll_t *handle, int status, int events) {
    assert(!status && (events & UV_READABLE));
    ioNs = uv_hrtime() - started;
    uv_close((uv_handle_t *)handle, NULL);
}

static void spin(void *unused, void *out) {
    (void)unused;
    lmk_Task *task = lmk_task_current();
    started = uv_hrtime();
    uv_update_time(task->runtime->loop);
    assert(!uv_timer_start(&timer, on_timer, 1, 0));
    assert(write(ends[1], "x", 1) == 1);
    while (!timerNs || !ioNs) {
        // Model nontrivial work between generated loop checkpoints.
        uint64_t start = uv_hrtime();
        while (uv_hrtime() - start < 20000) {}
        polls++;
        assert(!lm_task_poll(task));
    }
    *(int *)out = 1;
}

void lmk_main(lmk_Environment *env) {
    uv_loop_t *loop = env->thread->eventLoop;
    assert(!pipe(ends));
    assert(!uv_timer_init(loop, &timer));
    assert(!uv_poll_init(loop, &poller, ends[0]));
    assert(!uv_poll_start(&poller, UV_READABLE, on_readable));
    assert(*(const int *)lm_await(lm_spawn(spin, NULL, sizeof(int)), sizeof(int)) == 1);
    printf("checkpoints=%u timer_us=%llu io_us=%llu\n", polls,
           (unsigned long long)(timerNs / 1000), (unsigned long long)(ioNs / 1000));
    // A full count-only turn would run over 65,000 iterations.
    assert(polls < 4096);
    close(ends[0]);
    close(ends[1]);
}
