#include <lmk/const.h>
#include <stdlib.h>
#include <string.h>

/**
 * The callback that can be declared inside of the main.lmk file of a Landmark application. It allows the developer to do something when
 * a panic happens. Like a 'catch-all' in a try-catch based language.
 */
extern uint8_t onPanic(void* error);

static void __lmk_thread_dumpCallStack(lmk_CallStack* stack) {
    if (is_undefined(stack) || stack->current == (size_t)-1) {
        return;
    }

    for (size_t i = stack->current + 1; i > 0; i--) {
        lmk_Context* context = &stack->data[i - 1];
        if (is_undefined(context->filename) || is_undefined(context->function)) {
            continue;
        }

        fprintf(stderr, "  at %s (%s:%zu:%zu)\n", context->function->data, context->filename->data, context->line, context->column);
    }
}

void lmk_runtime_panic(lmk_Thread* isolate, lmk_String* str) {
    // I want to assume you tried to catch this error.
    // TODO: Uncomment this when we are no longer in test mode so the onPanic callback actually gets meaningfully used.
    // if (is_not_undefined(isolate->error) && onPanic(isolate->error)) {
    //     isolate->error = null;  // Clear out the error code from here.
    //     return;
    // }

    //? Report the error if the user caught it.
    lmk_CallStack* stack = &isolate->stack;
    fprintf(stderr, "[\x1b[31mLandmark.Runtime\x1b[0m] %s\n", str->data);

    // Next, we print the call stack.
    __lmk_thread_dumpCallStack(stack);

    //? If this is alive...
    if (is_not_undefined(isolate) && uv_loop_alive(isolate->eventLoop)) {
        //? Stop the isolate.
        uv_stop(isolate->eventLoop);

        //? Now busy loop until we can close it.
        while (uv_loop_close(isolate->eventLoop));

        //? We want to probably clap back into a given context of execution.
    }
}
