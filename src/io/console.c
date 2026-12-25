#include <lmk/const.h>
#include <string.h>
#include <limits.h>

/*
 * Console streaming implementation.
 *
 * Key design invariant: the data pointed to by uv_buf_t::base MUST remain
 * valid until the libuv write-complete callback fires.  The original code
 * passed str->data directly, meaning the caller's arena could be released
 * before the async write finished — a use-after-free.
 *
 * Fix: allocate a single arena chunk that contains both the uv_write_t
 * header and a copy of the text to write.  The copy is embedded at a
 * flexible-array offset immediately after the header, so both live and die
 * together when the callback calls __lmk_chunk_dealloc.
 */

typedef struct {
    uv_write_t req; /* must be first — cast-compatible with uv_write_t* */
    lmk_Thread *thread;
    lmk_LandmarkTTYStream *stream;
    size_t length;
    char data[]; /* inline copy of the text to be written */
} lmk_ConsoleWriteFrame;

static void __lmk_onWriteComplete(uv_write_t *req, int status) {
    lmk_ConsoleWriteFrame *frame = (lmk_ConsoleWriteFrame *) req;
    if (status < 0) {
        const char *err = uv_err_name(status);
        lmk_runtime_panic(frame->thread, __lmk_string_new(err, strlen(err), false));
    }
    lmk_tty_stream_release(frame->stream);
    __lmk_chunk_dealloc(frame);
}

/* Redirected files do not support uv_tty_init. Submit one write at a time
 * so the worker pool cannot reorder a line and its terminating newline.
 * The request and its byte copy survive suspension of the caller. */
typedef struct __lmk_FileWrite {
    uv_fs_t request;
    uv_buf_t buffer;
    struct __lmk_FileWrite *next;
    lmk_Thread *thread;
    uv_file fd;
    size_t offset, length;
    char bytes[];
} lmk_FileWrite;

static void __lmk_submit_console_file(lmk_FileWrite *frame);

static void __lmk_console_file_complete(uv_fs_t *request) {
    lmk_FileWrite *frame = request->data;
    lmk_Thread *thread = frame->thread;
    ssize_t written = request->result;
    uv_fs_req_cleanup(request);
    if (written <= 0) {
        const char *reason = uv_err_name(written < 0 ? (int)written : UV_EIO);
        lmk_runtime_panic(thread, __lmk_string_new(reason, strlen(reason), false));
        return;
    }
    frame->offset += (size_t)written;
    if (frame->offset == frame->length) {
        thread->writeHead = frame->next;
        if (!thread->writeHead) thread->writeTail = NULL;
        lmk_libc_free(frame);
    }
    if (thread->writeHead) __lmk_submit_console_file(thread->writeHead);
}

static void __lmk_submit_console_file(lmk_FileWrite *frame) {
    size_t remaining = frame->length - frame->offset;
    frame->buffer = uv_buf_init(frame->bytes + frame->offset,
        remaining > INT_MAX ? INT_MAX : (unsigned int)remaining);
    frame->request.data = frame;
    int status = uv_fs_write(frame->thread->eventLoop, &frame->request, frame->fd,
                             &frame->buffer, 1, -1, __lmk_console_file_complete);
    if (status < 0) {
        frame->request.result = status;
        __lmk_console_file_complete(&frame->request);
    }
}

static void __lmk_queue_console_file(lmk_Thread *thread, uv_file fd,
                                      const char *data, size_t length) {
    if (length > SIZE_MAX - sizeof(lmk_FileWrite)) {
        const char *reason = uv_err_name(UV_EOVERFLOW);
        lmk_runtime_panic(thread, __lmk_string_new(reason, strlen(reason), false));
        return;
    }
    lmk_FileWrite *frame = lmk_libc_malloc(sizeof(*frame) + length);
    frame->thread = thread;
    frame->fd = fd;
    frame->length = length;
    memcpy(frame->bytes, data, length);
    if (thread->writeTail) thread->writeTail->next = frame;
    else thread->writeHead = frame;
    thread->writeTail = frame;
    if (thread->writeHead == frame) __lmk_submit_console_file(frame);
}

/*
 * __lmk_write_to_stream — internal helper shared by stdout and stderr paths.
 *
 * Allocates a lmk_ConsoleWriteFrame in the static lifetime (which survives
 * the entire program), copies `length` bytes from `data` into it, then
 * issues an async uv_write.  The frame is freed once the OS finishes writing.
 *
 * Using the static lifetime ensures the buffer survives across the async
 * boundary regardless of which task-local or object lifetime the caller
 * was running in.
 */
static void __lmk_write_to_stream(lmk_Thread *thread, uv_file fd,
                                  const char *data, size_t length) {
    if (is_undefined(thread) || is_undefined(data) || length == 0) {
        return;
    }

    if (uv_guess_handle(fd) == UV_FILE) {
        __lmk_queue_console_file(thread, fd, data, length);
        return;
    }

    int streamStatus = 0;
    lmk_LandmarkTTYStream *ttyStream = lmk_tty_stream_acquire(thread, fd, 0, false, &streamStatus);
    if (is_undefined(ttyStream)) {
        const char *err = uv_err_name(streamStatus);
        lmk_runtime_panic(thread, __lmk_string_new(err, strlen(err), false));
        return;
    }

    lmk_ConsoleWriteFrame *frame =
            (lmk_ConsoleWriteFrame *) __lmk_chunk_alloc(sizeof(lmk_ConsoleWriteFrame) + length);
    frame->thread = thread;
    frame->stream = ttyStream;
    frame->length = length;
    memcpy(frame->data, data, length);
    uv_buf_t buf = uv_buf_init(frame->data, (unsigned int) length);
    int writeStatus = uv_write(&frame->req, lmk_tty_stream_uv(ttyStream), &buf, 1, __lmk_onWriteComplete);
    if (writeStatus < 0) {
        lmk_tty_stream_release(ttyStream);
        __lmk_chunk_dealloc(frame);
        lmk_runtime_panic(thread, __lmk_string_new(uv_err_name(writeStatus), strlen(uv_err_name(writeStatus)), false));
    }
}

void lmk_io_printStdout(lmk_Thread *isolate, lmk_String *str) {
    __lmk_write_to_stream(isolate, LMK_IO_STDOUT,
                          (const char *) str->data, str->length);
}

void lmk_io_printStdErr(lmk_Thread *isolate, lmk_String *str) {
    __lmk_write_to_stream(isolate, LMK_IO_STDERR,
                          (const char *) str->data, str->length);
}

/*
 * Tracking context for a single async stdin read.  Allocated in the static
 * lifetime so it survives until the libuv callback fires.
 */
typedef struct {
    lmk_String *output;
    lmk_Task *task;
    lmk_LandmarkTTYStream *stream;
} lmk_ReadStdinCtx;

static void __lmk_stdin_alloc_cb(uv_handle_t *handle, size_t suggested_size,
                                 uv_buf_t *buf) {
    lmk_ReadStdinCtx *ctx = (lmk_ReadStdinCtx *) handle->data;
    (void) suggested_size;
    if (is_undefined(ctx) || is_undefined(ctx->output) ||
        is_undefined(ctx->output->data)) {
        *buf = uv_buf_init(null, 0);
        return;
    }
    *buf = uv_buf_init((char *) ctx->output->data,
                       (unsigned int) ctx->output->capacity);
}

static void __lmk_stdin_read_cb(uv_stream_t *stream, ssize_t nread,
                                const uv_buf_t *buf) {
    (void) buf;
    lmk_ReadStdinCtx *ctx = (lmk_ReadStdinCtx *) stream->data;
    if (is_undefined(ctx)) {
        return;
    }

    lmk_String *output = ctx->output;
    lmk_Task *task = ctx->task;

    /* Stop reading and restore the handle's data pointer. */
    uv_read_stop(stream);
    stream->data = ctx->stream;
    lmk_tty_stream_release(ctx->stream);
    __lmk_chunk_dealloc(ctx);

    if (is_not_undefined(output)) {
        output->length = nread > 0 ? (size_t) nread : 0;
    }

    /* Resume the waiting task on its owning runtime scheduler. */
    if (is_not_undefined(task) && is_not_undefined(task->runtime)) {
        task->state = lmk_TaskCompleted;
        lmk_runtime_enqueue(task->runtime, task);
    }
}

/*
 * lmk_io_readStdIn — async, non-blocking stdin read.
 *
 * Starts a single-shot read from the thread's stdin TTY handle.  When data
 * arrives the bytes are written into output->data (up to output->capacity)
 * and output->length is updated.  The supplied task is then re-enqueued on
 * its runtime so execution continues after the await point.
 *
 * The handle's ->data field is temporarily overwritten with a tracking struct
 * for the duration of the read; it is restored to NULL once the callback
 * fires, so subsequent calls work correctly.
 */
void lmk_io_readStdIn(lmk_Thread *isolate, lmk_String *output, lmk_Task *task) {
    if (is_undefined(isolate) || is_undefined(output)) {
        return;
    }
    lmk_ReadStdinCtx *ctx = __lmk_chunk_alloc(sizeof(lmk_ReadStdinCtx));
    ctx->output = output;
    ctx->task = task;
    int streamStatus = 0;
    lmk_LandmarkTTYStream *stdinStream = lmk_tty_stream_acquire(isolate, LMK_IO_STDIN, 1, true, &streamStatus);
    if (is_undefined(stdinStream)) {
        lmk_runtime_panic(
            isolate, __lmk_string_new(uv_err_name(streamStatus), strlen(uv_err_name(streamStatus)), false));
        __lmk_chunk_dealloc(ctx);
        return;
    }
    ctx->stream = stdinStream;

    stdinStream->handle.data = ctx;
    const int readStatus = uv_read_start((uv_stream_t *) &stdinStream->handle, __lmk_stdin_alloc_cb, __lmk_stdin_read_cb);
    if (readStatus < 0) {
        stdinStream->handle.data = stdinStream;
        lmk_tty_stream_release(stdinStream);
        __lmk_chunk_dealloc(ctx);
        lmk_runtime_panic(isolate, __lmk_string_new(uv_err_name(readStatus), strlen(uv_err_name(readStatus)), false));
    }
}
