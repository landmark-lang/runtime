// Load the runtime feature macros before system headers. On Darwin the
// layout of ucontext_t depends on _XOPEN_SOURCE at the first include.
#include <lmk/values.h>
#include <signal.h>
#include <stdlib.h>
#include <stdio.h>

/**
 * The external main function that the Landmark function would call to actually start running the user's code. Everything
 * up until the point this is executed would ONLY be Landmark configuring the environment it is using to make it possible
 * and easy for the app to run the way we want it to. Which is pretty much securely and properly.
 */
extern void lmk_main(lmk_Environment* env);

// For the globals required to maintain the program state.
int $objectCount = 0;
lmk_TypeTable* $typeTable = null;
lmk_Thread* $mainThread = null;
_Thread_local lmk_Lifetime* __static = null;

/**
 * Task callback that wraps the user's lmk_main entry point.
 *
 * This is the bridge between the Landmark task scheduler and the compiled
 * user code.  The C main() enqueues this as the very first Task Control Block
 * (TCB); the cooperative scheduler pops it on the first tick and calls
 * lmk_main.  When lmk_main returns, the task is marked complete and the
 * scheduler continues serving any tasks that lmk_main spawned.
 *
 * Unified Signature conformance:
 *   void(*)(lmk_Task* task, void* data)
 *   where data = lmk_Environment* allocated in the static lifetime.
 */
static void __lmk_run_main_as_task(lmk_Task* task, void* data) {
    lmk_Environment* env = data;
    lmk_main(env);
    if (task->awaitError) lm_uncaught(task->awaitError);
    if (task->cancellationRequested) lm_fail("Entry task was cancelled");
    lmk_task_complete(task);
}

/**
 * The entry point for all Landmark programs. Sets up the state and environment in order to prepare any Landmark app for the correct behavior when it is started up.
 */
/* Each loop runs the compiled global initializers once in its own arena.
 * The initializer pointer is published before the first thread is created. */
static void (*globalInit)(void);
static _Thread_local void (*globalCleanup)(void);
void lm_register_global_init(void (*init)(void)) { globalInit = init; }
void lm_init_loop_globals(void) {
    if (!globalInit) return;
    lmk_Runtime *rt = lmk_task_current()->runtime;
    rt->initializingGlobals = true;
    globalInit();
    rt->initializingGlobals = false;
}
void lm_register_global_cleanup(void (*cleanup)(void)) { globalCleanup=cleanup; }

void lm_destroy_loop_globals(lmk_Task *task,void *unused) {
    (void)unused;
    if(globalCleanup)globalCleanup();
    lm_region_shutdown();
    if (task->awaitError) lm_uncaught(task->awaitError);
    lmk_task_complete(task);
}

int main(int argc, char** args) {
    /* libuv reads this process-wide setting when the first pool job starts.
     * Configure it before any loop, DNS, filesystem or user initialization. */
    if (!getenv("UV_THREADPOOL_SIZE")) {
        char size[4];
        int workers = lm_default_pool_size(lm_parallelism());
        snprintf(size, sizeof size, "%d", workers);
        if (uv_os_setenv("UV_THREADPOOL_SIZE", size)) {
            fputs("Cannot configure libuv worker pool\n", stderr);
            return EXIT_FAILURE;
        }
    }
#ifdef SIGPIPE
    // A subprocess can exit while libuv is still writing stdin. Let the
    // write callback handle EPIPE without replacing a host signal handler.
    struct sigaction action;
    if (sigaction(SIGPIPE, NULL, &action) == 0 && action.sa_handler == SIG_DFL)
        signal(SIGPIPE, SIG_IGN);
#endif
    // First, set up the program arguments and all other variables that might be used in this function and during the
    // ENTIRE lifetime of the application.
    __static = lmk_lifetime_newClass(null, lmk_LifetimeStatic, null);
    $mainThread = __lmk_thread_initPrimary();
    __static->thread = $mainThread;
    lm_region_start();
    $typeTable = __lmk_chunk_alloc(sizeof(lmk_TypeTable));

    // Keep libuv on its own allocator across initialization and shutdown.
    // Configure the runtime arguments...
    args = uv_setup_args(argc, args);

    // Execute the contents of this thread.
    lmk_task_pool_init(2048);
    if (lmk_thread_setup($mainThread))
        lm_fail("Cannot initialize primary event loop");

    // ---------------------------------------------------------------
    // BOOTSTRAP: Wrap lmk_main in a Task Control Block and enqueue it.
    //
    // The C `main` must NOT call lmk_main directly — it must be
    // scheduled through the cooperative task scheduler so that it
    // participates in the same yield/resume lifecycle as every other
    // async task in the system.
    //
    // 1. Allocate the lmk_Environment (pinned to the static lifetime).
    // 2. Spawn a task whose callback invokes lmk_main.
    // 3. Call uv_run — the scheduler dequeues the task on the first
    //    tick and the user code begins executing asynchronously.
    //
    // This guarantees that lmk_main runs inside the event loop, can
    // spawn child tasks, and properly yields control back to libuv
    // through the standard task suspension mechanism.
    // ---------------------------------------------------------------
    lmk_Environment* env = __lmk_env_init(args);
    lmk_task_spawn_resumable(
        $mainThread->runtime,
        __lmk_run_main_as_task,
        env,
        __static,   /* localLifetime  — static, lives forever */
        null        /* objectLifetime — none                   */
    );

    // The referenced idle scheduler keeps the loop alive while work is
    // runnable. Once it stops, only outstanding referenced I/O keeps it up.
    int result = uv_run($mainThread->eventLoop, UV_RUN_DEFAULT);
    if ($mainThread->runtime->schedulerState.pendingResults) {
        lm_fail("Event loop stopped with unfinished Landmark tasks");
    }
    __lmk_runtime_invoke_on_exit($mainThread, result);
    {
        lmk_task_spawn_resumable($mainThread->runtime,lm_destroy_loop_globals,NULL,__static,NULL);
        result=uv_run($mainThread->eventLoop,UV_RUN_DEFAULT);
        if ($mainThread->runtime->schedulerState.pendingResults)
            lm_fail("Global cleanup left unfinished tasks");
    }

    // After running the event loop, clean up all memory that was allocated while it was still up and running.
    lmk_runtime_shutdown($mainThread->runtime);
    while (uv_loop_alive($mainThread->eventLoop)) {
        uv_run($mainThread->eventLoop, UV_RUN_NOWAIT);
    }
    uv_loop_close($mainThread->eventLoop);
    uv_mutex_destroy(&$mainThread->runtime->schedulerState.localLock);
    lmk_task_pool_deinit();
    lmk_lifetime_dealloc(__static);
    __static = null;

    // We can close here.
    return result;
}
