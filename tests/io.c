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

/* Consume a recoverable failure before the next operation on the same task. */
static void expect_code(const char *code) {
    assert(lm_failure_pending());
    lmk_String actual = lm_take_failure()->code;
    assert(actual.length == strlen(code) && !memcmp(actual.data, code, actual.length));
}

/* Cancelling the waiter must withdraw its candidate, leaving the listener
 * available for the next connection. */
static void parked_accept(void *capture, void *out) {
    *(lm_IO **)out = lm_tcp_accept_session(capture);
}

/* Stack storage stays borrowed until cancellation stops the subscription. */
static void parked_read(void *capture, void *out) {
    char bytes[4] = "abc";
    lmk_Array buffer = {.data = bytes, .width = 1, .length = sizeof bytes};
    *(int64_t *)out = lm_tcp_read_until(capture, buffer, 2, lm_monotonic_ms() + 5000);
    assert(!memcmp(bytes, "abc", 4));
}

typedef struct {
    lm_IO *socket;
    lmk_String data;
} PendingWrite;

static void queued_write(void *capture, void *out) {
    PendingWrite *write = capture;
    *(int64_t *)out = lm_tcp_write_until(&write->socket, write->data, lm_monotonic_ms() + 5000);
}

/* Force a short write, then exercise both successful draining and abort.
 * No pending callback may reference the stack after a cancelled task exits. */
static void check_timed_tcp(void) {
    lmk_String host = lm_text("127.0.0.1", 9);
    lm_IO *listener = await_object(lm_tcp_listen(host, 0, 8));
    int64_t port = lm_io_local_port(&listener);
    lm_Task *pending = lm_spawn(parked_accept, &listener, sizeof(lm_IO *));
    lm_yield();
    assert(lm_task_cancel(&pending));
    assert(lm_await_discard(pending) == LM_AWAIT_TARGET_CANCELLED);
    // Connect before installing an accept waiter. Give the loop a poll so
    // libuv can hold the incoming descriptor until the session claims it.
    lm_IO *early = await_object(lm_tcp_connect(host, port));
    lm_await(lm_sleep(1), sizeof(uint8_t));
    lm_IO *accepted = lm_tcp_accept_session(&listener);
    assert(lm_io_local_port(&accepted) == port);
    assert(lm_io_peer_port(&accepted) == lm_io_local_port(&early));
    lm_tcp_finish_session(&accepted, lm_monotonic_ms());
    expect_code("ETIMEDOUT");
    // An expired finish must still close the socket and leave the listener usable.
    assert(!lm_stream_writable(&accepted));
    expect_code("EBADF");
    lm_io_close(&early);
    static char payload[2 * 1024 * 1024];
    for (size_t i = 0; i < sizeof payload; i++) payload[i] = (char)(i % 251);
    lmk_String data = lm_text(payload, sizeof payload);
    for (int trial = 0; trial < 3; trial++) {
        lm_Task *connecting = lm_tcp_connect(host, port);
        lm_IO *socket = lm_tcp_accept_session(&listener);
        lm_IO *peer = await_object(connecting);
        lm_socket_send_buffer(&socket, 8192);
        PendingWrite write = {socket, data};
        if (trial == 2) {
            assert(!lm_tcp_write_until(&socket, data, lm_monotonic_ms() + 20));
            expect_code("ETIMEDOUT");
        } else {
            char bytes[16384] = "xy";
            lmk_Array buffer = {.data = bytes, .length = sizeof bytes, .width = 1};
            assert(!lm_tcp_read_until(&socket, buffer, 2, lm_monotonic_ms() + 5));
            expect_code("ETIMEDOUT");
            lm_Task *read = lm_spawn(parked_read, &socket, sizeof(int64_t));
            lm_yield();
            // An exclusive read cannot displace the existing subscription.
            assert(!lm_tcp_read_until(&socket, buffer, 2, lm_monotonic_ms() + 5000));
            expect_code("EBUSY");
            assert(lm_task_cancel(&read));
            assert(lm_await_discard(read) == LM_AWAIT_TARGET_CANCELLED);
            // Both prior reads left the same connection usable.
            int64_t deadline = lm_monotonic_ms() + 5000;
            assert(lm_tcp_write_until(&peer, lm_text("z", 1), deadline) == 1);
            // Already buffered data must survive an expired read.
            assert(!lm_tcp_read_until(&socket, buffer, 2, lm_monotonic_ms()));
            expect_code("ETIMEDOUT");
            assert(lm_tcp_read_until(&socket, buffer, 2, deadline) == 1);
            assert(!memcmp(bytes, "xyz", 3));
            lm_Task *writer = lm_spawn(queued_write, &write, sizeof(int64_t));
            lm_yield();
            assert(!lm_task_completed(&writer));
            if (trial == 1) {
                assert(lm_task_cancel(&writer));
                assert(lm_await_discard(writer) == LM_AWAIT_TARGET_CANCELLED);
            } else {
                size_t offset = 0;
                while (offset < sizeof payload) {
                    int64_t count = lm_tcp_read_until(&peer, buffer, 0, deadline);
                    assert(count > 0 && (size_t)count <= sizeof payload - offset);
                    assert(!memcmp(bytes, payload + offset, (size_t)count));
                    offset += (size_t)count;
                }
                assert(*(const int64_t *)lm_await(writer, sizeof(int64_t)) == sizeof payload);
                lm_tcp_shutdown_until(&socket, deadline);
                assert(!lm_tcp_read_until(&peer, buffer, 0, deadline));
                // Half-close keeps the read side usable. The peer can still
                // send its final byte before finishing the entire session.
                assert(lm_tcp_write_until(&peer, lm_text("!", 1), deadline) == 1);
                lm_tcp_finish_session(&peer, deadline);
                lm_tcp_finish_session(&peer, deadline);
                assert(lm_tcp_read_until(&socket, buffer, 0, deadline) == 1);
                assert(bytes[0] == '!');
                assert(!lm_tcp_read_until(&socket, buffer, 0, deadline));
                assert(!lm_failure_pending());
                assert(!lm_stream_writable(&peer));
                expect_code("EBADF");
            }
        }
        lm_io_close(&socket);
        lm_io_close(&peer);
    }
    lm_io_close(&listener);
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
    check_timed_tcp();
    assert(env->thread->runtime->schedulerState.pendingResults == 0);
}
