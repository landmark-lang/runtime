#include <lmk/const.h>
#include <stdlib.h>
#include <string.h>

void lmk_runtime_panic(lmk_Thread* isolate, uint8_t* data, size_t size) {
    char buffer[size + 1];
    memset(buffer, 0, size + 1);
    memcpy(buffer, data, size);
    fprintf(stderr, "[\x1b[31mLmk.Runtime\x1b[0m] %s\n", buffer);

    //? If this is alive...
    if (is_not_undefined(isolate) && uv_loop_alive(isolate->eventLoop)) {
        //? Stop the isolate.
        uv_stop(isolate->eventLoop);

        //? Now busy loop until we can close it.
        while (uv_loop_close(isolate->eventLoop));

        //? We want to probably clap back into a given context of execution.
    }
}