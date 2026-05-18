
#include <stdbool.h>
#include <lmk/const.h>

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
lmk_Lifetime* __static = null;

static void __lmk_run_main(uv_idle_t* mainFn) {
    // Save the args pointer before freeing the idle handle so we don't
    // access mainFn->data after it has been logically deallocated.
    char** args = (char**)mainFn->data;

    // We only want to call this once.
    uv_idle_stop(mainFn);
    __lmk_chunk_dealloc(mainFn);

    // Then move one.
    lmk_io_printStdout($mainThread, __lmk_string_new("Hello World from the Landmark runtime!\n", 39, false));

    //? Initialize the environment.
    lmk_main(__lmk_env_init(args));
}

/**
 * The entry point for all Landmark programs. Sets up the state and environment in order to prepare any Landmark app for the correct behavior when it is started up.
 */
int main(int argc, char** args) {
    // First, set up the program arguments and all other variables that might be used in this function and during the
    // ENTIRE lifetime of the application.
    __static = lmk_lifetime_newClass(null, lmk_LifetimeStatic, null);
    $mainThread = __lmk_thread_initPrimary();
    __static->thread = $mainThread;
    $typeTable = __lmk_chunk_alloc(sizeof(lmk_TypeTable));

    // Replace the allocators we have here with what is actually correct.
    uv_replace_allocator(&__lmk_chunk_alloc, &__lmk_chunk_realloc, &__lmk_chunk_calloc, &__lmk_chunk_dealloc);

    // Configure the runtime arguments...
    args = uv_setup_args(argc, args);

    // Execute the contents of this thread.
    lmk_task_pool_init(2048);
    lmk_thread_setup($mainThread);

    // Run the program entry point.
    uv_idle_t* mainFn = __lmk_chunk_alloc(sizeof(uv_idle_t));
    mainFn->data = args;
    uv_idle_init($mainThread->eventLoop, mainFn);
    uv_idle_start(mainFn, &__lmk_run_main);

    // Next, we would ideally want to parse all the arguments here.
    int result = uv_run($mainThread->eventLoop, UV_RUN_DEFAULT);
    __lmk_runtime_invoke_on_exit($mainThread, result);

    // After running the event loop, clean up all memory that was allocated while it was still up and running.
    lmk_runtime_shutdown($mainThread->runtime);
    while (uv_loop_alive($mainThread->eventLoop)) {
        uv_run($mainThread->eventLoop, UV_RUN_NOWAIT);
    }
    uv_loop_close($mainThread->eventLoop);
    lmk_task_pool_deinit();
    lmk_lifetime_dealloc(__static);
    __static = null;

    // We can close here.
    return result;
}
