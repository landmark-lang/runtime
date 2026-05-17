
#include <lmk/const.h>
#include <limits.h>
#include <string.h>

static lmk_Thread** $threads = null;
static size_t count = 0;
static size_t capacity = 32;

static ssize_t __lmk_thread_findById(uv_thread_t handle) {
    for (size_t i = 0; i < count; i++) {
        if ($threads[i]->threadID == handle) {
            return (ssize_t)i;
        }
    }

    return -1;
}

static void __lmk_thread_appendToList(lmk_Thread* thread) {
    //? First, check if this is undefined.
    if (is_undefined($threads)) {
        $threads = __lmk_chunk_alloc(sizeof(lmk_Thread*) * capacity);
    }

    //? This is fine.
    if (count >= capacity) {
        if (capacity > (SIZE_MAX / 2)) {
            lmk_runtime_panic($mainThread, __lmk_string_new("Thread list capacity overflow detected.", 40, false));
        }
        capacity = capacity * 2;

        if (capacity > (SIZE_MAX / sizeof(lmk_Thread*))) {
            lmk_runtime_panic($mainThread, __lmk_string_new("Thread list allocation overflow detected.", 41, false));
        }
        $threads = __lmk_chunk_realloc($threads, sizeof(lmk_Thread*) * capacity);
    }

    //? Find the index of the duplicate if we have any good matches.
    ssize_t index = __lmk_thread_findById(thread->threadID);

    //? If this is fine....
    if (index == -1) {
        index = (ssize_t)count;
        count += 1;
    }

    // Append this to the list.
    $threads[(size_t)index] = thread;
}

lmk_Thread* lmk_thread_init() {
    lmk_Thread* thread = __lmk_chunk_alloc(sizeof(lmk_Thread));
    memset(thread, 0, sizeof(lmk_Thread));
    thread->eventLoop = (uv_loop_t*)__lmk_chunk_alloc(sizeof(uv_loop_t));
    thread->runtime = (lmk_Runtime*)__lmk_chunk_alloc(sizeof(lmk_Runtime));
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
    if (!thread->primary) {
        uv_loop_init(isolate);
    }

    // Next, set up console I/O
    uv_tty_init(isolate, lmk_stdin, LMK_IO_STDIN, 0);
    uv_tty_init(isolate, lmk_stdout, LMK_IO_STDOUT, 0);
    uv_tty_init(isolate, lmk_stderr, LMK_IO_STDERR, 0);

    // Set the thread IO handles...
    thread->stdIn = lmk_stdin;
    thread->stdOut = lmk_stdout;
    thread->stdErr = lmk_stderr;

    //? If this is the main thread.
    if (!thread->primary) {
        thread->threadID = uv_thread_self();
        __lmk_thread_appendToList(thread);
    } else {
        __lmk_thread_appendToList(thread);
    }

    // Initialize the cooperative runtime scheduler for this thread.
    lmk_runtime_init(thread->runtime, isolate, 256);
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

    //? Then we do this here.
    __lmk_thread_appendToList(thread);

    // Next, we would ideally want to parse all of the arguments here.
    int result = uv_run(thread->eventLoop, UV_RUN_DEFAULT);

    // After running the event loop, clean up all memory that was allocated while it was still up and running.
    lmk_runtime_shutdown(thread->runtime);
    while (uv_loop_alive(thread->eventLoop)) {
        uv_run(thread->eventLoop, UV_RUN_NOWAIT);
    }
    uv_loop_close(thread->eventLoop);

    // Then close this thread
    return result;
}

void lmk_thread_join(lmk_Thread* thread) {
    uv_thread_join(&thread->threadID);
}

lmk_Thread* lmk_thread_getCallingThread(void) {
    ssize_t index = __lmk_thread_findById(uv_thread_self());

    if (index < 0) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Unable to get the thread that a given context is calling from.", 62, false));
    }

    // Return this.
    return $threads[index];
}
