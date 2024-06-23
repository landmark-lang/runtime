
#include <lmk/const.h>

/**
 * The external main function that the Landmark function would call to actually start running the user's code. Everything
 * up until the point this is executed would ONLY be Landmark configuring the environment it is using to make it possible
 * and easy for the app to run the way we want it to. Which is pretty much securely and properly.
 */
extern void lmk_main();

// For the globals required to maintain the program state.
int $objectCount = 0;
lmk_TypeTable* $typeTable = null;
uv_loop_t* mainIsolate = null;
lmk_Lifetime* __static = null;

/**
 * The entry point for all Landmark programs. Sets up the state and environment in order to prepare any Landmark app for the correct behavior when it is started up.
 */
int main(int argc, char** argv) {
    // First, setup the program arguments and all other variables that might be used in this function and during the
    // ENTIRE lifetime of the application.
    __static = lmk_lifetime_new(false);
    $typeTable = __lmk_chunk_alloc(sizeof(lmk_TypeTable));
    uv_replace_allocator(&__lmk_chunk_alloc, &__lmk_chunk_realloc, &__lmk_chunk_calloc, &__lmk_chunk_dealloc);
    char** args = uv_setup_args(argc, argv);

    // Try to make console I/O a non-blocking.
    uv_tty_t* lmk_stdin = __lmk_chunk_alloc(sizeof(uv_tty_t));
    uv_tty_t* lmk_stdout = __lmk_chunk_alloc(sizeof(uv_tty_t));
    uv_tty_t* lmk_stderr = __lmk_chunk_alloc(sizeof(uv_tty_t));

    // Create and run the initial isolate.
    mainIsolate = __lmk_chunk_alloc(sizeof(uv_loop_t));
    uv_loop_init(mainIsolate);

    // Next, set up console I/O
    uv_tty_init(mainIsolate, lmk_stdin, LMK_IO_STDIN, 0);
    uv_tty_init(mainIsolate, lmk_stdout, LMK_IO_STDOUT, 0);
    uv_tty_init(mainIsolate, lmk_stderr, LMK_IO_STDERR, 0);

    // Next, we would ideally want to parse all of the arguments here.
    int result = uv_run(mainIsolate, UV_RUN_DEFAULT);

    // After running the event loop, clean up all memory that was allocated while it was still up and running.
    uv_loop_close(mainIsolate);
    lmk_lifetime_dealloc(__static);
    __static = null;

    // We can close here.
    return 0;
}