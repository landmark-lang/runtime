/* Exercise readiness, cancellation and the final close callback with real
 * descriptors. Leave one idle timer alive to test owner-loop shutdown. */
#include <lmk/values.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <unistd.h>

/* Deliberately leave the handle and request with just their native pins.
 * Completion or cancellation releases the request. The handle retains its
 * separate arena until uv_close runs on the loop. */
static void check_last_pins(lmk_Thread *thread) {
    int64_t baseline = lm_region_count();
    for (int cancel = 0; cancel < 2; cancel++) {
        lmk_Lifetime *owner = lm_region_new(), *scratch = lm_region_new();
        lmk_Context ctx = {.staticLifetime = __static};
        lmk_UvTimer *timer = lmk_uv_timer_new(owner, thread, ctx);
        lmk_UvRequest *req = lmk_uv_timer_wait(scratch, thread->runtime, NULL, ctx, timer, 0, 0);
        lm_region_release(owner);
        lm_region_release(scratch);
        assert(lm_region_count() == baseline + 2);
        if (cancel) lmk_uv_request_cancel(req);
        // Both timers can fire in one batch on a busy machine. Allow the
        // close phase to follow the wakeup before checking the last pin.
        for (int i = 0; i < 4 && lm_region_count() != baseline; i++)
            lm_await(lm_sleep(1), 1);
        assert(lm_region_count() == baseline);
    }
}

static void check_poll(void) {
    int descriptors[2];
    assert(pipe(descriptors) == 0);
    lm_Task *pending = lm_loop_poll(descriptors[0], UV_READABLE);
    lm_await(lm_sleep(2), 1);
    assert(!lm_task_completed(&pending));
    assert(lm_task_cancel(&pending));
    assert(lm_await_discard(pending) == LM_AWAIT_TARGET_CANCELLED);
    assert(write(descriptors[1], "x", 1) == 1);
    lm_Task *ready = lm_loop_poll(descriptors[0], UV_READABLE);
    assert(*(const int64_t *)lm_await(ready, sizeof(int64_t)) & UV_READABLE);
    char ch;
    assert(read(descriptors[0], &ch, 1) == 1 && ch == 'x');
    close(descriptors[0]);
    close(descriptors[1]);
}

static void check_turns(void) {
    lm_Task *(*phases[])(void) = {lm_loop_prepare, lm_loop_check, lm_loop_idle};
    for (int i = 0; i < 48; ++i) {
        lm_Task *event = phases[i % 3]();
        lm_yield();
        if (lm_task_cancel(&event))
            assert(lm_await_discard(event) == LM_AWAIT_TARGET_CANCELLED);
        else
            assert(lm_await_discard(event) == LM_AWAIT_READY);
        lm_await(phases[i % 3](), 1);
        lm_Task *random = lm_entropy(128);
        lm_yield();
        if (lm_task_cancel(&random))
            assert(lm_await_discard(random) == LM_AWAIT_TARGET_CANCELLED);
        else
            assert(lm_await_discard(random) == LM_AWAIT_READY);
    }
}

/* The native repeat API remains reusable after delivery and rejects a
 * conflicting sleep without replacing the original waiter. */
static void check_native_timer(lmk_Thread *thread) {
    lmk_Lifetime *storage = lmk_lifetime_new(thread);
    lmk_Context ctx = {.staticLifetime = __static};
    lmk_TaskScope scope = lmk_task_scope(storage, thread, ctx, NULL);
    lmk_UvTimer *timer = lmk_uv_timer_new(storage, thread, ctx);
    lmk_UvRequest *first = lmk_uv_timer_wait(storage, thread->runtime, NULL, ctx, timer, 0, 2);
    assert(lm_wait_request(lmk_uv_timer_wait(storage, thread->runtime, NULL, ctx, timer, 0, 0)) ==
           UV_EBUSY);
    assert(lm_wait_request(first) == 0 && first->result == 1);
    lmk_UvRequest *second = lmk_uv_timer_next(scope, timer);
    assert(lm_wait_request(second) == 0 && second->result > first->result);
    assert(lmk_uv_timer_stop(timer) == 0);
    assert(lm_wait_request(lmk_uv_timer_next(scope, timer)) == UV_EOF);
    assert(lmk_uv_handle_close(&timer->base) == 0);
    assert(lm_wait_request(lmk_uv_timer_next(scope, timer)) == UV_EBADF);
    lmk_lifetime_retire(storage);
}

void lmk_main(lmk_Environment *env) {
    check_last_pins(lmk_task_current()->runtime->owner);
    assert(lm_default_pool_size(0) == 4);
    assert(lm_default_pool_size(1) == 4);
    assert(lm_default_pool_size(5) == 4);
    assert(lm_default_pool_size(6) == 5);
    assert(lm_default_pool_size(64) == 63);
    assert(lm_default_pool_size(65) == 64);
    assert(lm_default_pool_size(INT64_MAX) == 64);
    check_native_timer(env->thread);
    check_poll();
    check_turns();
    lm_IO *timer = lm_timer_start(0, 2);
    int64_t tick = *(const int64_t *)lm_await(lm_timer_next(&timer), sizeof(int64_t));
    lm_await(lm_sleep(15), 1);
    assert(*(const int64_t *)lm_await(lm_timer_next(&timer), sizeof(int64_t)) > tick);
    lm_timer_reset(&timer, 60000, 60000);
    assert(lm_timer_active(&timer));
    assert(env->thread->runtime->schedulerState.pendingResults == 0);
}
