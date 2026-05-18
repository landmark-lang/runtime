#include <lmk/const.h>
#include <limits.h>
#include <stdlib.h>

void* __lmk_chunk_alloc(size_t size) {
    return lmk_chunk_alloc(__static, size, 0);
}

void* __lmk_chunk_realloc(void* ptr, size_t size) {
    //? If this is undefined,  just do a regular malloc.
    //? We do this because realloc has the same behaviour, so we probably should too.
    if (is_undefined(ptr)) {
        return __lmk_chunk_alloc(size);
    }

    //! Validate the memory to ensure we made it.
    if (!lmk_alloc_validate(ptr)) {
        return realloc(ptr, size);
    }

    // Get the previous chunk of memory.
    lmk_Chunk* previous = lmk_alloc_getChunk(ptr);

    //* If the size is what it already was before, there is no reallocation need.
    if (previous->$size == size) {
        return ptr;
    }

    if (is_undefined(previous->lifetime) || is_undefined(previous->lifetime->arena)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Runtime internal realloc requires arena-backed lifetime ownership.", 64, false));
    }

    return lmk_arena_realloc(previous->lifetime->arena, ptr, size);
}

void* __lmk_chunk_calloc(size_t count, size_t size) {
    if (count != 0 && size > (SIZE_MAX / count)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Overflow detected while allocating zeroed runtime memory.", 58, false));
    }
    return lmk_chunk_alloc(__static, count * size, 0);
}

void __lmk_chunk_dealloc(void* address) {
    if (is_undefined(address)) {
        return;
    }
    if (!lmk_alloc_validate(address)) {
        free(address);
        return;
    }
    lmk_chunk_dealloc(__static, address);
}
