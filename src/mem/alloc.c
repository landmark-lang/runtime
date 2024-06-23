#include <lmk/const.h>
#include <stdlib.h>

void* lmk_chunk_alloc(lmk_Lifetime* lifetime, size_t size, int type) {
    lmk_Chunk* chunk = lmk_mem_alloc(size, type);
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
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Unable to remove a reference from a lifetime which does not own it.", 67);
    }

    //? While this is fine.
    lifetime->size -= chunk->$size;
    lifetime->length -= 1;

    // Adjust this out of existence.
    chunk->previous->next = chunk->next;
    chunk->next->previous = chunk->previous;

    // Free the memory used by this chunk.
    lmk_mem_dealloc(chunk);
}

void lmk_libc_free(unsafe void* chunk) {
    free(chunk);
}

void* lmk_libc_malloc(unsafe size_t size) {
    return malloc(size);
}