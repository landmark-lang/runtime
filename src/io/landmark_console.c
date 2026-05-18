/*
 * landmark_console.c — High-level console I/O wrappers.
 *
 * These functions bridge the gap between elegant user-space code and the
 * underlying libuv TTY / stream machinery.  See landmark_console.h for the
 * full API documentation.
 */

#include <lmk/landmark_console.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * Fire-and-forget writes
 * ---------------------------------------------------------------------- */

void lmk_console_print(lmk_Thread* thread, const char* text, size_t length) {
    if (is_undefined(thread) || is_undefined(text) || length == 0) {
        return;
    }
    /*
     * Delegate to the low-level lmk_io_printStdout which now copies the text
     * into static arena memory before issuing uv_write.  We build a minimal
     * lmk_String wrapper on the stack — no heap allocation needed here.
     */
    lmk_String str;
    str.capacity = length;
    str.length   = length;
    str.data     = (uint8_t*)text;
    lmk_io_printStdout(thread, &str);
}

void lmk_console_println(lmk_Thread* thread, const char* text, size_t length) {
    if (is_undefined(thread)) {
        return;
    }
    lmk_console_print(thread, text, length);
    lmk_console_print(thread, "\n", 1);
}

void lmk_console_eprint(lmk_Thread* thread, const char* text, size_t length) {
    if (is_undefined(thread) || is_undefined(text) || length == 0) {
        return;
    }
    lmk_String str;
    str.capacity = length;
    str.length   = length;
    str.data     = (uint8_t*)text;
    lmk_io_printStdErr(thread, &str);
}

/* -------------------------------------------------------------------------
 * Async write
 * ---------------------------------------------------------------------- */

lmk_UvRequest* lmk_console_write_async(lmk_Lifetime* lifetime,
                                         lmk_Thread*   thread,
                                         lmk_Context   ctx,
                                         lmk_IoBuffer* buffer,
                                         int           use_stderr) {
    /*
     * lmk_uv_stream_write pins `lifetime` and the context lifetimes for the
     * duration of the write, ensuring the IoBuffer data is not freed early.
     * Compare with the raw libuv pattern:
     *
     *   uv_write_t req;
     *   uv_write(&req, stream, &buf, 1, on_write_cb);
     *   // caller must keep `buf.base` alive until on_write_cb fires
     *
     * Here we hand off that responsibility to the Landmark lifetime system.
     */
    int status = 0;
    uv_file fd = use_stderr ? LMK_IO_STDERR : LMK_IO_STDOUT;
    lmk_LandmarkTTYStream* ttyStream =
        lmk_tty_stream_acquire(thread, fd, 0, false, &status);
    if (is_undefined(ttyStream)) {
        return null;
    }

    lmk_UvRequest* request = lmk_uv_stream_write(lifetime, thread->runtime, null, ctx,
                                                 lmk_tty_stream_uv(ttyStream), buffer);
    if (is_undefined(request)) {
        lmk_tty_stream_release(ttyStream);
        return null;
    }
    request->ttyStream = ttyStream;
    return request;
}

/* -------------------------------------------------------------------------
 * Async stdin read
 * ---------------------------------------------------------------------- */

lmk_UvRequest* lmk_console_read_async(lmk_Lifetime* lifetime,
                                        lmk_Thread*   thread,
                                        lmk_Context   ctx,
                                        lmk_Task*     task,
                                        lmk_IoBuffer* buffer) {
    /*
     * lmk_uv_stdin_read handles the fact that thread->stdIn does not have a
     * lmk_UvHandleBase attached (it was set up as a raw uv_tty_t via
     * uv_tty_init in lmk_thread_setup).  It creates a temporary base in
     * `lifetime`, attaches it for the single-shot read, then clears it.
     *
     * Compare with the raw libuv read pattern:
     *
     *   uv_read_start(stdin, my_alloc_cb, my_read_cb);
     *   // inside my_read_cb: copy data, stop reading, wake the task
     *
     * lmk_uv_stdin_read packages all of that behind a consistent
     * lmk_UvRequest* interface compatible with lmk_uv_request_completer.
     */
    return lmk_uv_stdin_read(lifetime, thread->runtime, task, ctx,
                               thread, buffer);
}
