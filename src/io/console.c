#include <lmk/const.h>
#include <string.h>

static void __lmk_readAllocCallback(uv_handle_t* handle, size_t suggestedSize, uv_buf_t* buffer) {
    buffer->base = (char*)__lmk_chunk_alloc(suggestedSize);
    buffer->len = suggestedSize;
}

static void __lmk_readCallback(uv_stream_t* stream, ssize_t read, const uv_buf_t* buffer) {
    lmk_IOReadBlock* data = (lmk_IOReadBlock*)stream->data;
    lmk_String* output = data->output;

    //? If we are good...
    if (read > 0 && output->length < output->capacity) {
        for (int i = 0; i < buffer->len; i++) {
            char c = buffer->base[i];

            //? Then if this is a newline.... break.
            if (c == '\n') {
                break;
            }

            //? Next we do this.
            if (c != '\r') {
                if (output->length >= output->capacity) {
                    break;
                }

                // This is fair enough.
                output->data[output->length++] = c;
            }
        }
    }

    // Clear this out.
    stream->data = null;
    uv_read_stop(stream);
    data->callback(data);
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

void lmk_io_readLineStdIn(lmk_Thread* isolate, lmk_String* output, lmk_IOReadBlock* readBlock) {
    if (is_not_undefined(isolate->stdIn->data)) {
        lmk_runtime_panic(isolate, __lmk_string_new("Shit", 4, false));
        return;
    }

    isolate->stdIn->data = readBlock;

    //? Only one thing in a thread can read from STDIN at the same time. Therefore....
    uv_read_start((uv_stream_t*)isolate->stdIn, &__lmk_readAllocCallback, &__lmk_readCallback);
}
