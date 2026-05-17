#include <lmk/const.h>
#include <stdlib.h>

void* lmk_chunk_alloc(lmk_Lifetime* lifetime, size_t size, int type) {
    if (is_undefined(lifetime) || !lifetime->alive) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot allocate memory in an inactive lifetime.", 46, false));
    }

    lmk_Chunk* chunk = null;

    //? If this is arena allocated...
    if (is_undefined(lifetime->arena)) {
        chunk = lmk_mem_alloc(size, type);
    }

    //? Since this has an arena...
    else {
        chunk = lmk_arena_allocChunk(lifetime->arena, size, type);
    }

    // This is fine.
    chunk->lifetime = lifetime;

    //? If this is the first item in the list.
    if (is_undefined(lifetime->head)) {
        lifetime->head = chunk;
        lifetime->tail = chunk;
    }

    //? Since this is not the first, make it the last one.
    else {
        chunk->previous = lifetime->tail;
        lifetime->tail->next = chunk;
        lifetime->tail = chunk;
    }

    // Do the general things.
    lifetime->size += chunk->$size;
    lifetime->length += 1;

    // Do the needful.
    return chunk->$this;
}

void lmk_chunk_dealloc(lmk_Lifetime* lifetime, void* mem) {
    //? If the lifetime is no longer allocated... we basically do this to fix the libuv postoperation cleanup
    //? bugs with memory management.
    if (is_undefined(lifetime)) {
        return;
    }

    // Fetch the first entry in this lifetime that matches this one.
    lmk_Chunk* chunk = lmk_alloc_getChunk(mem);

    //! If this does not come from the lifetime you want to remove it from...
    if (chunk->lifetime != lifetime) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Unable to remove a reference from a lifetime which does not own it.", 67, false));
    }

    //? While this is fine.
    lifetime->size -= chunk->$size;
    lifetime->length -= 1;

    // Adjust this out of existence.
    if (is_not_undefined(chunk->previous)) {
        chunk->previous->next = chunk->next;
    } else {
        lifetime->head = chunk->next;
    }

    //? Do the clap back.
    if (is_not_undefined(chunk->next)) {
        chunk->next->previous = chunk->previous;
    } else {
        lifetime->tail = chunk->previous;
    }

    chunk->next = null;
    chunk->previous = null;

    //? Free the memory used by this chunk if it was allocated using the "linear" allocation model.
    if (is_undefined(lifetime->arena)) {
        lmk_mem_dealloc(chunk);
    }

    //? If this was allocated with the arena allocation strategy...
    else {
        lmk_arena_free(lifetime->arena, mem);
    }
}

void lmk_libc_free(unsafe void* chunk) {
    free(chunk);
}

void* lmk_libc_malloc(unsafe size_t size) {
    return calloc(1, size);
}
