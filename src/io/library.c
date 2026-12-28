/* Native library loading is exposed only through unsafe Landmark methods.
 * The address returned by symbol() is borrowed until the last explicit close
 * or reclamation of the library's arena. It is never a managed Ref. */
#include <lmk/values.h>
#include <string.h>

struct lm_Library {
    uv_lib_t library;
    bool open;
};

static void release(void *data) {
    lm_Library *lib = data;
    if (lib->open) {
        lib->open = false;
        uv_dlclose(&lib->library);
    }
}

static const char *name(lmk_String s) {
    if (!s.length || memchr(s.data, 0, s.length)) {
        lm_uv_error(UV_EINVAL);
        return NULL;
    }
    return (const char *)lm_text((const char *)s.data, s.length).data;
}

static void failure(lm_Library *lib, const char *code) {
    const char *description = uv_dlerror(&lib->library);
    if (!description)
        description = "Dynamic library error";
    lm_raise(lm_text(description, strlen(description)), (lmk_String){0}, lm_text(code, strlen(code)));
}

lm_Library *lm_library_open(lmk_String path) {
    const char *file = name(path);
    if (!file)
        return NULL;
    lm_Library *lib = lm_new_block(sizeof(*lib));
    *lib = (lm_Library){0};
    if (uv_dlopen(file, &lib->library)) {
        failure(lib, "EDLOPEN");
        uv_dlclose(&lib->library);
        return NULL;
    }
    lib->open = true;
    lmk_alloc_getChunk(lib)->deallocator = release;
    return lib;
}

void *lm_library_symbol(lm_Library *const *self, lmk_String symbol) {
    if (!self || !*self || !(*self)->open) {
        lm_uv_error(UV_EBADF);
        return NULL;
    }
    const char *key = name(symbol);
    if (!key)
        return NULL;
    void *address = NULL;
    if (uv_dlsym(&(*self)->library, key, &address)) {
        failure(*self, "EDLSYM");
        return NULL;
    }
    return address;
}

void lm_library_close(lm_Library *const *self) {
    if (self && *self)
        release(*self);
}
