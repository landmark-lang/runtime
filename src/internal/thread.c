#include <lmk/const.h>
#include <limits.h>

lmk_Thread* __lmk_thread_initPrimary() {
    lmk_Thread* thread = lmk_thread_init();
    thread->threadID = uv_thread_self();
    thread->primary = true;
    thread->eventLoop = uv_default_loop();
    return thread;
}

lmk_Environment* __lmk_env_init(char** args) {
    lmk_Environment* env = lmk_env_init(__static, $mainThread);
    // argv remains alive throughout the main task and child tasks.
    env->argv = args;
    env->argc = 0;
    while (args && args[env->argc]) ++env->argc;
    return env;
}

lmk_Context __lmk_context_make(lmk_String* file, lmk_String* function, size_t line, size_t column) {
    lmk_Thread* thread = $mainThread;
    lmk_Context* parent = null;
    if (is_not_undefined(thread) && thread->stack.current != (size_t)-1) {
        parent = &thread->stack.data[thread->stack.current];
    }

    return (lmk_Context){
        .column = column,
        .filename = file,
        .function = function,
        .line = line,
        .parent = parent,
        .staticLifetime = __static,
        .localLifetime = null,
        .objectLifetime = null,
    };
}

void __lmk_context_save(lmk_Thread* thread, lmk_Context context) {
    lmk_CallStack* stack = &thread->stack;
    stack->current += 1;

    //? Reallocate the stack.
    if (stack->current >= stack->capacity) {
        if (stack->capacity > (SIZE_MAX / 2)) {
            lmk_runtime_panic($mainThread, __lmk_string_new("Thread stack capacity overflow detected.", 40, false));
        }
        stack->capacity = stack->capacity * 2;

        if (stack->capacity > (SIZE_MAX / sizeof(lmk_Context))) {
            lmk_runtime_panic($mainThread, __lmk_string_new("Thread stack allocation overflow detected.", 42, false));
        }
        stack->data = (lmk_Context*)__lmk_chunk_realloc(stack->data, sizeof(lmk_Context) * stack->capacity);
    }

    // Now, we can move forward.
    stack->data[stack->current] = context;
}

void __lmk_context_drop(lmk_Thread* thread) {
    lmk_CallStack* stack = &thread->stack;
    if (stack->current == (size_t)-1) {
        return;
    }

    lmk_Context context = stack->data[stack->current];

    //? If this is set...
    if (is_not_undefined(context.filename))
        __lmk_string_destroy(context.filename);

    //? If this is set...
    if (is_not_undefined(context.function))
        __lmk_string_destroy(context.function);

    // Zero this out...
    stack->data[stack->current] = (lmk_Context){0};
    stack->current -= 1;
}
