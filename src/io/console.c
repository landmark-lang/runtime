#include <lmk/const.h>
#include <string.h>

static void __lmk_readAllocCallback(uv_handle_t* handle, size_t suggestedSize, uv_buf_t* buffer) {
    buffer->base = (char*)__lmk_chunk_alloc(suggestedSize);
    buffer->len = suggestedSize;
}

static void __lmk_readCallback(uv_stream_t* stream, ssize_t read, const uv_buf_t* buffer) {
    //? If we are good...
    if (read >= 0) {
    }

    // Clear this out.
    stream->data = null;
}

static void __lmk_onWriteComplete(uv_write_t* request, int status) {
    if (status < 0) {
        const char* err = uv_err_name(status);
        lmk_runtime_panic((lmk_Thread*)request->data, __lmk_string_new(err, strlen(err), false));
    }

    /// Free it up.
    __lmk_chunk_dealloc(request);
}

void lmk_io_printStdout(lmk_Thread* isolate, lmk_String* str) {
    uv_write_t* request = __lmk_chunk_alloc(sizeof(uv_write_t));
    request->data = isolate;
    uv_buf_t buffer;
    buffer.base = (char*)str->data;
    buffer.len = str->length;
    uv_write(request, (uv_stream_t*)isolate->stdOut, (uv_buf_t[]){buffer}, 1, &__lmk_onWriteComplete);
}

void lmk_io_printStdErr(lmk_Thread* isolate, lmk_String* str) {
    uv_write_t* request = __lmk_chunk_alloc(sizeof(uv_write_t));
    request->data = isolate;
    uv_buf_t buffer;
    buffer.base = (char*)str->data;
    buffer.len = str->length;
    uv_write(request, (uv_stream_t*)isolate->stdErr, (uv_buf_t[]){buffer}, 1, &__lmk_onWriteComplete);
}

void lmk_io_readStdIn(lmk_Thread* isolate, lmk_String* output) {
    //? Only one thing in a thread can read from STDIN at the same time. Therefore....
    uv_read_start((uv_stream_t*)isolate->stdIn, &__lmk_readAllocCallback, &__lmk_readCallback);
}
