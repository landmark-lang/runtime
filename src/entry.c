
#include <lmk/const.h>

uv_loop_t* mainIsolate = null;
extern void lmk_main();

void fs_callback(uv_fs_t* fs) {
    printf("How interesting.\n");
}

/**
 * The entry point for all
 */
int main(int argc, char** args) {
    // Start the default event loop
    mainIsolate = uv_default_loop();

    // Next, we would ideally want to parse all of the arguments here.
    uv_run(mainIsolate, UV_RUN_DEFAULT);

    // We can close here.
    return 0;
}