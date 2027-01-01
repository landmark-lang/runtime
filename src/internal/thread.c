#include <lmk/const.h>

lmk_Environment* __lmk_env_init(char** args) {
    lmk_Environment* env = lmk_env_init(__static, $mainThread);
    // argv remains alive throughout the main task and child tasks.
    env->argv = args;
    env->argc = 0;
    while (args && args[env->argc]) ++env->argc;
    return env;
}
