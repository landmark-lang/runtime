
#include <lmk/const.h>

lmk_Thread* lmk_thread_init() {
    lmk_Thread* thread = __lmk_chunk_alloc(sizeof(lmk_Thread));
    thread->eventLoop = (uv_loop_t*)__lmk_chunk_alloc(sizeof(uv_loop_t));
    thread->threadID = -1;
    thread->primary = false;

    // Then initialize the stack.
    thread->stack.capacity = 32;
    thread->stack.data = __lmk_chunk_alloc(sizeof(lmk_Context) * thread->stack.capacity);
    thread->stack.current = -1;

    // Map this back to the thread itself.
    thread->eventLoop->data = thread;
    return thread;
}

void lmk_thread_setup(lmk_Thread* thread) {
    // We do it this way.
    uv_loop_t* isolate = thread->eventLoop;

    // Try to make console I/O a non-blocking.
    uv_tty_t* lmk_stdin = __lmk_chunk_alloc(sizeof(uv_tty_t));
    uv_tty_t* lmk_stdout = __lmk_chunk_alloc(sizeof(uv_tty_t));
    uv_tty_t* lmk_stderr = __lmk_chunk_alloc(sizeof(uv_tty_t));

    // Initialize the thread's event loop.
    uv_loop_init(isolate);

    // Next, set up console I/O
    uv_tty_init(isolate, lmk_stdin, LMK_IO_STDIN, 0);
    uv_tty_init(isolate, lmk_stdout, LMK_IO_STDOUT, 0);
    uv_tty_init(isolate, lmk_stderr, LMK_IO_STDERR, 0);
}

lmk_Environment* lmk_env_init(lmk_Lifetime* lifetime, lmk_Thread* thread) {
    lmk_Environment* env = lmk_chunk_alloc(lifetime, sizeof(lmk_Environment), lmk_TypeEnvironment);
    env->thread = thread;
    return env;
}

int lmk_thread_start(lmk_Thread* thread, lmk_ThreadEntryPoint entry) {
    // First, setup the thread.
    lmk_thread_setup(thread);

    // Second, actually allocate the OS thread.
    uv_thread_create(&thread->threadID, entry, lmk_env_init(__static, thread));

    // Next, we would ideally want to parse all of the arguments here.
    int result = uv_run(thread->eventLoop, UV_RUN_DEFAULT);

    // After running the event loop, clean up all memory that was allocated while it was still up and running.
    uv_loop_close(thread->eventLoop);

    // Then close this thread
    return result;
}

void lmk_thread_join(lmk_Thread* thread) {
    uv_thread_join(&thread->threadID);
}
