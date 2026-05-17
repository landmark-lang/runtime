/*
 * examples/console_streaming/main.c
 *
 * TUTORIAL: Console Streaming with the Landmark Runtime
 * =====================================================
 *
 * This example demonstrates how the Landmark runtime abstracts libuv's TTY
 * I/O machinery.  We will:
 *
 *   1. Initialise the runtime and receive the lmk_Environment.
 *   2. Print to stdout using the fire-and-forget high-level API.
 *   3. Read a line from stdin using the async API and a Completer.
 *   4. Echo the input back to stdout.
 *   5. Let the runtime shut down gracefully.
 *
 * LANDMARK vs RAW LIBUV
 * ---------------------
 * In raw libuv you would:
 *   uv_tty_t tty_stdout;
 *   uv_tty_init(loop, &tty_stdout, 1, 0);   // fd 1 = stdout
 *   uv_buf_t buf = uv_buf_init(text, len);
 *   uv_write(&req, (uv_stream_t*)&tty_stdout, &buf, 1, write_cb);
 *   // Also manage write_cb, buffer lifetimes, error handling …
 *
 * With lmk_console_print / lmk_console_read_async all of that is hidden.
 * The arena allocator ensures no manual free is required, and the Completer
 * integrates seamlessly with the cooperative task scheduler.
 */

#include <lmk/const.h>
#include <lmk/landmark_console.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * Task: read a line from stdin, then echo it back.
 *
 * In the Landmark runtime a "task" is the schedulable unit of work —
 * analogous to a Tokio async task or a Go goroutine.  Tasks are created with
 * lmk_task_spawn / lmk_task_spawn_completer and run co-operatively inside
 * the libuv event loop.
 * ---------------------------------------------------------------------- */

typedef struct {
    lmk_Environment* env;
    lmk_Lifetime*    local;
    lmk_IoBuffer*    buffer;
    lmk_UvRequest*   readReq;
} EchoTaskData;

static void echo_task_cb(lmk_Task* task, void* raw) {
    EchoTaskData* d = (EchoTaskData*)raw;

    /* ----------------------------------------------------------------
     * STEP A — first invocation: start an async stdin read.
     *
     * lmk_console_read_async maps directly to uv_read_start on the
     * thread's stdin TTY handle.  Under the hood it:
     *   1. Temporarily attaches a lmk_UvHandleBase to stdIn->data.
     *   2. Calls uv_read_start with alloc/read callbacks.
     *   3. In the read callback: fills buffer, stops reading, and
     *      calls lmk_runtime_enqueue to wake this task back up.
     * ---------------------------------------------------------------- */
    if (is_undefined(d->readReq)) {
        lmk_Context ctx = {0};
        ctx.staticLifetime = __static;
        ctx.localLifetime  = d->local;

        lmk_console_println(d->env->thread,
                             "Type something and press Enter:", 31);

        d->readReq = lmk_console_read_async(
            d->local,       /* lifetime: arena that owns the request   */
            d->env->thread, /* thread:   stdin handle + runtime        */
            ctx,            /* ctx:      for lifetime/stack tracing    */
            task,           /* task:     THIS task — wake me when done */
            d->buffer       /* buffer:   pre-allocated read destination */
        );

        /* Suspend this task until the read callback re-enqueues it. */
        task->state = lmk_TaskBlocked;
        return;
    }

    /* ----------------------------------------------------------------
     * STEP B — second invocation: the read completed, echo the result.
     *
     * buffer->length now holds the number of bytes libuv delivered.
     * We print it back with a label, then complete the task.
     * ---------------------------------------------------------------- */
    int status = lmk_uv_request_status(d->readReq);
    if (status < 0) {
        const char* err = uv_err_name(status);
        lmk_console_eprint(d->env->thread, "Read error: ", 12);
        lmk_console_eprint(d->env->thread, err, strlen(err));
        lmk_console_eprint(d->env->thread, "\n", 1);
    } else {
        lmk_console_print(d->env->thread, "You typed: ", 11);
        lmk_console_print(d->env->thread,
                           d->buffer->data,
                           d->buffer->length);
        if (d->buffer->length == 0 ||
            d->buffer->data[d->buffer->length - 1] != '\n') {
            lmk_console_print(d->env->thread, "\n", 1);
        }
    }

    lmk_task_complete(task);
}

/* -------------------------------------------------------------------------
 * lmk_main — the user entry point called by the Landmark runtime.
 *
 * The runtime's main() in entry.c sets up the event loop, the static
 * lifetime, the primary thread, and the task pool before invoking this
 * function.  Think of it as an async-aware replacement for C's main().
 * ---------------------------------------------------------------------- */
void lmk_main(lmk_Environment* env) {
    /*
     * STEP 1 — allocate a local arena lifetime for this call frame.
     *
     * A "local" lifetime mirrors a stack frame: everything allocated here is
     * freed when the frame conceptually returns.  For async code that means
     * after the task completes — not after lmk_main returns, because the
     * event loop keeps running.
     *
     * We pass lmk_LifetimeLocal to mark it as a frame-scoped lifetime so
     * the runtime can enforce async safety: a local lifetime cannot be
     * released while async work is still pinning it.
     */
    lmk_Lifetime* local =
        lmk_lifetime_newClass(env->thread, lmk_LifetimeLocal, __static);

    /* ----------------------------------------------------------------
     * STEP 2 — fire-and-forget print.
     *
     * lmk_console_println copies the text into the static arena before
     * issuing a uv_write.  The caller's string literal on the stack is
     * safe to go away immediately — no use-after-free is possible.
     *
     * Compare with raw libuv where you must ensure buf.base stays valid
     * until the write callback fires.
     * ---------------------------------------------------------------- */
    lmk_console_println(env->thread,
                         "=== Landmark Console Streaming Example ===", 42);

    /* ----------------------------------------------------------------
     * STEP 3 — allocate an IoBuffer for the stdin read.
     *
     * lmk_io_buffer_new allocates the data array inside `local`.  The
     * runtime will pin `local` during the async read so it cannot be
     * freed prematurely.
     * ---------------------------------------------------------------- */
    lmk_IoBuffer* buffer = lmk_io_buffer_new(local, 1024);

    /* ----------------------------------------------------------------
     * STEP 4 — spawn a task that drives the read → echo loop.
     *
     * lmk_task_spawn registers the callback with the scheduler.  The
     * runtime's cooperative loop (run via uv_idle in the event loop)
     * will call echo_task_cb until it marks itself complete.
     * ---------------------------------------------------------------- */
    EchoTaskData* d = (EchoTaskData*)lmk_chunk_alloc(
        local, sizeof(EchoTaskData), lmk_TypeRunnable);
    d->env     = env;
    d->local   = local;
    d->buffer  = buffer;
    d->readReq = null;

    lmk_task_spawn(env->thread->runtime, echo_task_cb, d, local, null);

    /*
     * lmk_main returns here.  Control passes back to the libuv event loop
     * (uv_run in entry.c) which keeps running until no more handles are
     * active.  The echo_task_cb will be invoked by the cooperative scheduler
     * from within that loop.
     */
}
