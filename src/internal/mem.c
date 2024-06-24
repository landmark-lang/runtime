#include <lmk/const.h>
#include <string.h>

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
        lmk_runtime_panic($mainThread, __lmk_string_new("Unable to reallocate memory that was created outside of the Landmark runtime using the Landmark internal helpers.", 113, false));
    }

    // Get the previous chunk of memory.
    lmk_Chunk* previous = lmk_alloc_getChunk(ptr);

    //* If the size is what it already was before, there is no reallocation need.
    if (previous->$size == size) {
        return ptr;
    }

    // Do the needful ourselves....
    void* data = null;

    //? Then you can just drop this.
    if (previous->lifetime->arena) {
        data = lmk_arena_realloc(previous->lifetime->arena, ptr, size);
    }

    //? Since this was not allocated using an arena.
    else {
        // First, initialize this.
        data = __lmk_chunk_alloc(size);

        //? If the size of this chunk is less than the previous chunk...
        if (size < previous->$size) {
            memcpy(data, ptr, size);
        } else {
            memcpy(data, ptr, previous->$size);
        }
    }

    // Return the data in the chunk.
    return data;
}

void* __lmk_chunk_calloc(size_t count, size_t size) {
    return lmk_chunk_alloc(__static, count * size, 0);
}

void __lmk_chunk_dealloc(void* address) {
    lmk_chunk_dealloc(__static, address);
}