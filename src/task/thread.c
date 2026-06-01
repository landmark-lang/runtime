#include <lmk/const.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct __lmk_ThreadStartData {
    lmk_Thread* thread;
    lmk_ThreadEntryPoint entry;
} lmk_ThreadStartData;

static lmk_Thread** $threads = null;
static size_t $threadCount = 0;
static size_t $threadCapacity = 32;
static atomic_uchar $threadListReady = false;
static atomic_ullong $threadNameCounter = 0;
static uv_mutex_t $threadListLock;

static void __lmk_thread_ensure_registry(void) {
    uint8_t expected = false;
    if (atomic_compare_exchange_strong_explicit(
            &$threadListReady,
            &expected,
            true,
            memory_order_acq_rel,
            memory_order_relaxed)) {
        uv_mutex_init(&$threadListLock);
    }
}

static ssize_t __lmk_thread_findById_unlocked(uv_thread_t handle) {
    for (size_t i = 0; i < $threadCount; i++) {
        if (uv_thread_equal(&$threads[i]->threadID, &handle)) {
            return (ssize_t)i;
        }
    }

    return -1;
}

static void __lmk_thread_appendToList(lmk_Thread* thread) {
    __lmk_thread_ensure_registry();

    uv_mutex_lock(&$threadListLock);

    if (is_undefined($threads)) {
        $threads = __lmk_chunk_alloc(sizeof(lmk_Thread*) * $threadCapacity);
    }

    if ($threadCount >= $threadCapacity) {
        if ($threadCapacity > (SIZE_MAX / 2)) {
            uv_mutex_unlock(&$threadListLock);
            lmk_runtime_panic($mainThread, __lmk_string_new("Thread list capacity overflow detected.", 40, false));
        }
        $threadCapacity = $threadCapacity * 2;

        if ($threadCapacity > (SIZE_MAX / sizeof(lmk_Thread*))) {
            uv_mutex_unlock(&$threadListLock);
            lmk_runtime_panic($mainThread, __lmk_string_new("Thread list allocation overflow detected.", 41, false));
        }
        $threads = __lmk_chunk_realloc($threads, sizeof(lmk_Thread*) * $threadCapacity);
    }

    ssize_t index = __lmk_thread_findById_unlocked(thread->threadID);
    if (index == -1) {
        index = (ssize_t)$threadCount;
        $threadCount += 1;
    }

    $threads[(size_t)index] = thread;
    uv_mutex_unlock(&$threadListLock);
}

static void __lmk_thread_mark_inactive(lmk_Thread* thread) {
    if (is_undefined(thread)) {
        return;
    }
    atomic_store_explicit(&thread->active, false, memory_order_release);
}

static lmk_String* __lmk_thread_make_name(const char* requestedName) {
    const char* source = requestedName;
    char generated[64] = {0};

    if (is_undefined(source) || source[0] == '\0') {
        unsigned long long id = atomic_fetch_add_explicit(&$threadNameCounter, 1, memory_order_acq_rel) + 1ULL;
        int written = snprintf(generated, sizeof(generated), "thread-%llu", id);
        if (written < 0) {
            source = "thread-unknown";
        } else {
            source = generated;
        }
    }

    return lmk_string_new(__static, (char*)source, strlen(source), false);
}

static void __lmk_thread_bootstrap(void* data) {
    lmk_ThreadStartData* startData = (lmk_ThreadStartData*)data;
    lmk_Thread* thread = startData->thread;
    lmk_ThreadEntryPoint entry = startData->entry;
    lmk_libc_free(startData);

    thread->threadID = uv_thread_self();
    lmk_thread_setup(thread);
    __lmk_thread_appendToList(thread);

    if (is_not_undefined(entry)) {
        entry(lmk_env_init(__static, thread));
    }

    uv_run(thread->eventLoop, UV_RUN_DEFAULT);
    __lmk_runtime_invoke_on_exit(thread, 0);
    lmk_runtime_shutdown(thread->runtime);
    while (uv_loop_alive(thread->eventLoop)) {
        uv_run(thread->eventLoop, UV_RUN_NOWAIT);
    }
    uv_loop_close(thread->eventLoop);
    __lmk_thread_mark_inactive(thread);
}

lmk_Thread* lmk_thread_initKindNamed(lmk_ThreadKind kind, const char* name) {
    (void)kind;
    lmk_Thread* thread = __lmk_chunk_alloc(sizeof(lmk_Thread));
    memset(thread, 0, sizeof(lmk_Thread));
    thread->eventLoop = (uv_loop_t*)__lmk_chunk_alloc(sizeof(uv_loop_t));
    thread->runtime = (lmk_Runtime*)__lmk_chunk_alloc(sizeof(lmk_Runtime));
    thread->threadID = (uv_thread_t)0;
    thread->kind = lmk_ThreadStandard;
    thread->primary = false;
    thread->name = __lmk_thread_make_name(name);
    thread->uncaught_error = null;
    atomic_init(&thread->active, false);

    thread->stack.capacity = 32;
    thread->stack.data = __lmk_chunk_alloc(sizeof(lmk_Context) * thread->stack.capacity);
    thread->stack.current = (size_t)-1;

    thread->eventLoop->data = thread;
    return thread;
}

lmk_Thread* lmk_thread_initKind(lmk_ThreadKind kind) {
    (void)kind;
    return lmk_thread_initKindNamed(kind, null);
}

lmk_Thread* lmk_thread_init() {
    return lmk_thread_initKind(lmk_ThreadStandard);
}

lmk_Thread* lmk_thread_initNamed(const char* name) {
    return lmk_thread_initKindNamed(lmk_ThreadStandard, name);
}

void lmk_thread_setup(lmk_Thread* thread) {
    uv_loop_t* isolate = thread->eventLoop;

    if (!thread->primary) {
        uv_loop_init(isolate);
    }

    thread->stdIn = null;
    thread->stdOut = null;
    thread->stdErr = null;
    thread->uncaught_error = null;

    lmk_runtime_init(thread->runtime, isolate, 256);
    thread->runtime->owner = thread;
    atomic_store_explicit(&thread->active, true, memory_order_release);

    if (thread->primary) {
        __lmk_thread_appendToList(thread);
    }
}

lmk_Environment* lmk_env_init(lmk_Lifetime* lifetime, lmk_Thread* thread) {
    lmk_Environment* env = lmk_chunk_alloc(lifetime, sizeof(lmk_Environment), lmk_TypeEnvironment);
    env->thread = thread;
    return env;
}

int lmk_thread_start(lmk_Thread* thread, lmk_ThreadEntryPoint entry) {
    lmk_ThreadStartData* data = lmk_libc_malloc(sizeof(lmk_ThreadStartData));
    if (is_undefined(data)) {
        return UV_ENOMEM;
    }

    data->thread = thread;
    data->entry = entry;
    return uv_thread_create(&thread->threadID, __lmk_thread_bootstrap, data);
}

void lmk_thread_join(lmk_Thread* thread) {
    uv_thread_join(&thread->threadID);
}

lmk_Thread* lmk_thread_getCallingThread(void) {
    __lmk_thread_ensure_registry();
    uv_mutex_lock(&$threadListLock);
    ssize_t index = __lmk_thread_findById_unlocked(uv_thread_self());
    uv_mutex_unlock(&$threadListLock);

    if (index < 0) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Unable to get the thread that a given context is calling from.", 62, false));
    }

    return $threads[index];
}

size_t lmk_thread_count(void) {
    __lmk_thread_ensure_registry();
    uv_mutex_lock(&$threadListLock);
    size_t total = $threadCount;
    uv_mutex_unlock(&$threadListLock);
    return total;
}

lmk_Thread* lmk_thread_at(size_t index) {
    __lmk_thread_ensure_registry();
    uv_mutex_lock(&$threadListLock);
    lmk_Thread* thread = index < $threadCount ? $threads[index] : null;
    uv_mutex_unlock(&$threadListLock);
    return thread;
}
