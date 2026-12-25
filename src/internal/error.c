#include <lmk/const.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Darwin requires definitions for optional hooks at static link time.
// Strong definitions emitted by the compiler override these defaults.
__attribute__((weak)) void* lmk$onPanic(void* receiver, lmk_Context context, ...) {
    (void)receiver;
    (void)context;
    return NULL;
}
__attribute__((weak)) void* lmk$onExit(void* receiver, lmk_Context context, ...) {
    (void)receiver;
    (void)context;
    return NULL;
}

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

static lmk_String __lmk_error_copy(lmk_Lifetime* lifetime, const char* value) {
    const char* text = is_not_undefined(value) ? value : "";
    const size_t length = strlen(text);
    uint8_t* copy = lmk_chunk_alloc(lifetime, length + 1, lmk_TypeString);
    memcpy(copy, text, length);
    copy[length] = '\0';
    return (lmk_String){
        .capacity = length + 1,
        .length = length,
        .data = copy,
    };
}

static lmk_Context __lmk_hook_context_for_thread(lmk_Thread* thread) {
    lmk_Context context = {0};
    context.staticLifetime = __static;
    if (is_not_undefined(thread) && thread->stack.current != (size_t)-1) {
        context = thread->stack.data[thread->stack.current];
    }
    return context;
}

void __lmk_runtime_invoke_on_panic(lmk_Thread* thread, lmk_LandmarkError* error) {
    lmk_Context context = __lmk_hook_context_for_thread(thread);
    lmk$onPanic(null, context, thread, error);
}

void __lmk_runtime_invoke_on_exit(lmk_Thread* thread, int exitCode) {
    lmk_Context context = __lmk_hook_context_for_thread(thread);
    lmk$onExit(null, context, thread, (void*)(intptr_t)exitCode);
}

lmk_LandmarkError* lmk_runtime_error_new(lmk_Lifetime* lifetime, const char* code, const char* reason, const char* message) {
    lmk_Lifetime* target = is_not_undefined(lifetime) ? lifetime : __static;
    lmk_LandmarkError* error = (lmk_LandmarkError*)lmk_chunk_alloc(target, sizeof(lmk_LandmarkError), lmk_TypeRunnable);
    error->code = __lmk_error_copy(target, code);
    error->reason = __lmk_error_copy(target, reason);
    error->message = __lmk_error_copy(target, message);
    return error;
}

void lmk_runtime_log_error(const lmk_LandmarkError* error) {
    if (is_undefined(error)) {
        return;
    }
    fprintf(stderr, "[\x1b[31mLandmark.Runtime\x1b[0m] code=%s reason=%s message=%s\n",
            error->code.data,
            error->reason.data,
            error->message.data);
}

void lmk_runtime_panic(lmk_Thread* isolate, lmk_String* str) {
    lmk_Thread* thread = is_not_undefined(isolate) ? isolate : $mainThread;
    const char* message = is_not_undefined(str) && is_not_undefined(str->data) ? (const char*)str->data : "Unhandled runtime panic.";

    if (is_not_undefined(thread) &&
        is_not_undefined(thread->runtime) &&
        is_not_undefined(thread->runtime->schedulerState.currentTask)) {
        lmk_task_raise_error(thread->runtime->schedulerState.currentTask,
                             thread->runtime->schedulerState.currentTask->localLifetime,
                             "ERR_RUNTIME_PANIC",
                             "Runtime panic raised",
                             message);
        return;
    }

    lmk_LandmarkError* error = lmk_runtime_error_new(__static,
                                                     "ERR_RUNTIME_PANIC",
                                                     "Runtime panic raised",
                                                     message);
    if (is_not_undefined(thread)) {
        thread->uncaught_error = error;
    }
    __lmk_runtime_invoke_on_panic(thread, error);
    lmk_runtime_log_error(error);

    if (is_not_undefined(thread)) {
        __lmk_thread_dumpCallStack(&thread->stack);
        if (is_not_undefined(thread->eventLoop) && uv_loop_alive(thread->eventLoop)) {
            uv_stop(thread->eventLoop);
        }
    }
}
