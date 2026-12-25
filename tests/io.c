#include <lmk/values.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Use a private pseudo-terminal and working directory supplied by io.py.
 * The Meson timeout also detects lost wakeups and referenced idle handles. */
static lm_IO *await_object(lm_Task *task) {
    return *(lm_IO *const *)lm_await(task, sizeof(lm_IO *));
}

static void self_cancel(void *capture, void *result) {
    assert(lm_task_cancel(capture));
    assert(lm_task_should_cancel());
    *(int *)result = 123;
}

static void check_workers(void) {
    /* The callback may already be pending when cancellation reaches libuv.
     * Either path must release the request exactly once and drain the job. */
    lmk_String host = lm_text("127.0.0.1", 9);
    lmk_String path = lm_text("sample", 6);
    for (int i = 0; i < 32; i++) {
        lm_Task *work = i % 2 ? lm_dns_resolve(host) : lm_file_open(path);
        lm_yield();
        if (lm_task_cancel(&work)) {
            assert(lm_await_discard(work) == LM_AWAIT_TARGET_CANCELLED);
            assert(!lm_task_cancel(&work));
        } else {
            assert(lm_await_discard(work) == LM_AWAIT_READY);
            if (i % 2 == 0) {
                lm_IO *file = await_object(work);
                lm_await(lm_file_close(&file), sizeof(uint8_t));
            }
        }
    }
}

void lmk_main(lmk_Environment *env) {
    lm_Task *self = lm_spawn(self_cancel, &self, sizeof(int));
    assert(lm_await_discard(self) == LM_AWAIT_TARGET_CANCELLED);
    assert(lm_task_cancelled(&self));
    lm_Task *signal = lm_signal_wait(SIGUSR1);
    lm_yield();
    assert(!lm_task_completed(&signal));
    assert(kill(getpid(), SIGUSR1) == 0);
    assert(*(const int64_t *)lm_await(signal, sizeof(int64_t)) == SIGUSR1);

    lm_IO *tty = await_object(lm_terminal_open());
    lm_await(lm_terminal_mode(&tty, true), sizeof(uint8_t));
    lm_Task *read = lm_stream_read(&tty, 1);
    lm_yield();
    assert(lm_task_cancel(&read));
    assert(lm_await_discard(read) == LM_AWAIT_TARGET_CANCELLED);
    puts("ready");
    fflush(stdout);
    const lmk_String *input = lm_await(lm_stream_read(&tty, 1), sizeof(lmk_String));
    assert(input->length == 1 && input->data[0] == 'x');
    lm_io_close(&tty);

    lmk_String path = lm_text("sample", 6);
    lm_IO *file = await_object(lm_file_create(path));
    lm_Task *watch = lm_fs_watch(path);
    lm_Task *poll = lm_fs_poll(path, 5);
    /* Allow the initial stat to establish a baseline, then keep changing
     * the size so even a delayed first poll can observe a subsequent change. */
    for (int i = 0; i < 100 && (!lm_task_completed(&watch) || !lm_task_completed(&poll)); i++) {
        lm_await(lm_sleep(10), sizeof(uint8_t));
        lm_await(lm_file_write(&file, lm_text("a\0b", 3)), sizeof(int64_t));
    }
    lm_IO *event = await_object(watch);
    lm_IO *info = await_object(poll);
    assert(lm_event_changed(&event) && lm_stat_size(&info) >= 3);
    const lmk_String *data = lm_await(lm_file_read_at(&file, 3, 0), sizeof(lmk_String));
    assert(data->length == 3 && memcmp(data->data, "a\0b", 3) == 0);
    lm_await(lm_file_close(&file), sizeof(uint8_t));
    check_workers();
    assert(env->thread->runtime->schedulerState.pendingResults == 0);
}
