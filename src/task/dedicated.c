/* A Thread::start producer lives on its caller's loop until the OS thread
 * exits. It keeps the input's owning arenas alive, including any synchronized
 * handles. Only the entry adapter, copied input, output and cancellation
 * mailbox cross threads. No task or continuation migrates between loops. */
#include "result.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    uv_thread_t thread;
    uv_async_t done, stop;
    uv_mutex_t lock;
    bool stopping, listening;
    lmk_Task *parent;
    lm_TaskWork work;
    void *input, *output;
    size_t width;
    int status;
    bool failed, cancelled;
    lmk_String message, code, trace;
} Launch;

/* IDs are stable for the life of a thread and do not expose OS handles. */
int64_t lm_thread_id(void) {
    static atomic_int_fast64_t next = 1;
    static _Thread_local int64_t id;
    if (!id)
        id = atomic_fetch_add_explicit(&next, 1, memory_order_relaxed);
    return id;
}

/* The child's arenas are destroyed before join. Copy even embedded NULs in
 * recoverable errors. Rebuild the error on the caller's own task stack. */
static lmk_String snapshot(lmk_String value) {
    if (!value.length)
        return (lmk_String){0};
    uint8_t *data = malloc(value.length);
    if (!data)
        abort();
    memcpy(data, value.data, value.length);
    return (lmk_String){value.length, value.length, data};
}

static lmk_String restore(lmk_String value) {
    lmk_String copy = lm_text((const char *)value.data, value.length);
    free(value.data);
    return copy;
}

/* Run cancellation from a resumable task so ordinary cancellation hooks
 * (groups, timers, parked channels and nested threads) have an owner. */
static void cancel_all(lmk_Task *task, void *unused) {
    (void)unused;
    for (lm_Task *p = task->runtime->producers; p; p = p->nextProducer)
        lm_task_cancel(&p);
    lmk_task_complete(task);
}

static void stop_loop(uv_async_t *stop) {
    lmk_Runtime *runtime = stop->data;
    lmk_task_spawn_resumable(runtime, cancel_all, NULL, __static, NULL);
}

/* Serialize send with publication and retirement of the child handle.
 * A cancellation during startup is latched until initialization finishes. */
static void request_stop(void *raw) {
    Launch *job = raw;
    uv_mutex_lock(&job->lock);
    job->stopping = true;
    if (job->listening)
        uv_async_send(&job->stop);
    uv_mutex_unlock(&job->lock);
}

static void enter(void *raw, void *out) {
    Launch *job = raw;
    lm_init_loop_globals();
    if (!lm_task_unwinding())
        job->work(job->input, out);
}

/* Root failures travel through the joining Task, independently of other
 * producers that may still be draining their own cleanup on this loop. */
static void start_root(lmk_Task *task, void *raw) {
    Launch *job = raw;
    lm_Task *root = lm_spawn(enter, job, job->width);
    lm_AwaitStatus status = lm_await_into(root, job->output, job->width);
    if (status == LM_AWAIT_FAILED) {
        job->failed = true;
        job->message = snapshot(root->error->message);
        job->trace = snapshot(root->error->reason);
        job->code = snapshot(root->error->code);
    } else if (status != LM_AWAIT_READY) {
        job->cancelled = true;
    }
    lmk_task_complete(task);
}

/* Use the same scheduler and per-loop shutdown order as the process entry.
 * Keep this loop private to prevent work stealing across arena boundaries. */
static void run_loop(void *raw) {
    Launch *job = raw;
    __static = lmk_lifetime_newClass(NULL, lmk_LifetimeStatic, NULL);
    lmk_Thread *thread = lmk_thread_init();
    __static->thread = thread;
    thread->threadID = uv_thread_self();
    lm_region_start();
    job->status = lmk_thread_setup(thread);
    if (job->status) {
        lm_region_shutdown();
        lmk_lifetime_dealloc(__static);
        __static = NULL;
        uv_async_send(&job->done);
        return;
    }
    lmk_Runtime *runtime = thread->runtime;
    runtime->isolated = true;
    uv_loop_t *loop = runtime->loop;
    job->status = uv_async_init(loop, &job->stop, stop_loop);
    if (!job->status) {
        job->stop.data = runtime;
        uv_unref((uv_handle_t *)&job->stop);
        uv_mutex_lock(&job->lock);
        job->listening = true;
        bool stopped = job->stopping;
        uv_mutex_unlock(&job->lock);

        if (!stopped) {
            /* Bootstrap inside a scheduler task. lm_spawn needs a current
             * task, just like an ordinary nested Landmark spawn. */
            lmk_task_spawn_resumable(runtime, start_root, job, __static, NULL);
            uv_run(loop, UV_RUN_DEFAULT);
            if (runtime->schedulerState.pendingResults)
                lm_fail("Thread loop stopped with unfinished Landmark tasks");
        }
        uv_mutex_lock(&job->lock);
        job->listening = false;
        uv_mutex_unlock(&job->lock);
        uv_close((uv_handle_t *)&job->stop, NULL);
    }
    lmk_task_spawn_resumable(runtime, lm_destroy_loop_globals, NULL, __static, NULL);
    uv_run(loop, UV_RUN_DEFAULT);
    if (runtime->schedulerState.pendingResults)
        lm_fail("Thread cleanup left unfinished Landmark tasks");
    lmk_runtime_shutdown(runtime);
    uv_run(loop, UV_RUN_DEFAULT);
    if (uv_loop_close(loop))
        lm_fail("Thread exited with open libuv handles");
    uv_mutex_destroy(&runtime->schedulerState.localLock);
    lmk_lifetime_dealloc(__static);
    __static = NULL;
    uv_async_send(&job->done);
}

/* Resume the joining task only after libuv no longer retains the handle. */
static void joined(uv_handle_t *handle) {
    Launch *job = handle->data;
    lmk_runtime_enqueue(job->parent->runtime, job->parent);
}

static void complete(uv_async_t *done) {
    Launch *job = done->data;
    if (uv_thread_join(&job->thread))
        lm_fail("Cannot join Landmark thread");
    uv_close((uv_handle_t *)done, joined);
}

/* No libuv pool worker is consumed waiting for join. A referenced async
 * handle keeps the parent alive even when the caller drops its Task. */
static void submit(void *raw, void *out) {
    Launch *job = raw;
    job->parent = lmk_task_current();
    lm_Task *handle = job->parent->landmarkHandle;
    int status = uv_mutex_init(&job->lock);
    if (status) {
        lm_uv_error(status);
        return;
    }
    status = uv_async_init(job->parent->runtime->loop, &job->done, complete);
    if (!status) {
        job->done.data = job;
        status = uv_thread_create(&job->thread, run_loop, job);
        if (status)
            uv_close((uv_handle_t *)&job->done, joined);
        else
            handle->cancelWork = request_stop;
        lmk_task_park();
        handle->cancelWork = NULL;
    }
    uv_mutex_destroy(&job->lock);
    if (status || job->status)
        lm_uv_error(status ? status : job->status);
    else if (job->failed)
        lm_raise(restore(job->message), restore(job->trace), restore(job->code));
    else if (job->cancelled)
        lm_propagate(NULL, LM_AWAIT_TARGET_CANCELLED);
    else if (!lm_task_should_cancel())
        memcpy(out, job->output, job->width);
}

lm_Task *lm_thread_start(lm_TaskWork work, const void *input, size_t inputWidth, size_t outputWidth) {
    /* Replaying an initializer that starts a thread would recursively
     * launch the same initializer on every new loop. Fail before spawning. */
    if (lmk_task_current()->runtime->initializingGlobals) {
        static const char message[] = "Cannot start a thread in a global initializer";
        lm_Task *failed = lm_task_pending(outputWidth);
        lm_task_reject(failed, lm_text(message, sizeof message - 1), (lmk_String){0}, lm_text("EBUSY", 5));
        return failed;
    }
    Launch *job = lm_new_block(sizeof(*job));
    *job = (Launch){.work = work, .width = outputWidth, .output = lm_new_block(outputWidth)};
    if (inputWidth) {
        job->input = lm_new_block(inputWidth);
        memcpy(job->input, input, inputWidth);
    }
    return lm_spawn(submit, job, outputWidth);
}
