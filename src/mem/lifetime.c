#include <lmk/const.h>
#include <stdlib.h>

lmk_Lifetime* lmk_lifetime_new(uint8_t isArena) {
    // TODO: There would be a need to manually allocate a chunk for this lifetime so that the lmk_Lifetime type can be correctly mapped during runtime.
    lmk_Lifetime* lifetime = (lmk_Lifetime*)malloc(sizeof(lmk_Lifetime));

    // This is fair enough.
    lifetime->head = null;
    lifetime->tail = null;
    lifetime->length = 0;
    lifetime->size = 0;
    lifetime->next = null;
    lifetime->last = null;
    lifetime->group = null;
    lifetime->arenaAllocated = isArena;

    // Return this one.
    return lifetime;
}

void lmk_lifetime_group(lmk_Lifetime* lifetime, lmk_Lifetime* other) {
    //? If this is not the owner of its lifetime group....
    if (is_not_undefined(lifetime->group)) {
        lmk_lifetime_group(lifetime->group, other);
        return;
    }

    //? Set the group this lifetime comes from.
    other->group = lifetime;

    //? If this is the first lifetime put in the same group with this one...
    if (is_undefined(lifetime->next)) {
        lifetime->next = other;
        lifetime->last = other;
    } else {
        lifetime->last->next = other;
        lifetime->last = other;
    }
}

void lmk_lifetime_dealloc(lmk_Lifetime* lifetime) {
    //? If this is undefined...
    if (is_undefined(lifetime)) {
        return;
    }

    // Continue.
    lmk_Chunk* chunk = lifetime->head;

    //? Keep on cleaning until we meet an empty block.
    while (is_not_undefined(chunk)) {
        // Deallocate this one.
        lifetime->size -= chunk->$size;
        lifetime->length -= 1;

        //* Invoke any configured deallocator for this one.
        lmk_mem_dealloc(chunk);

        // Advance.
        chunk = chunk->next;
    }

    // Next, we deallocate each child.
    lmk_Lifetime* child = lifetime->next;

    // While child is not null...
    while (is_not_undefined(child)) {
        // This is fine too.
        lmk_lifetime_dealloc(child);

        // Move forward afterwards.
        child = child->next;
    }

    // Deallocate the memory used by this lifetime itself.
    free(lifetime);
}

void lmk_lifetime_append(lmk_Lifetime* lifetime, void* address) {
    //! Validate the memory to ensure we made it.
    if (!lmk_alloc_validate(address)) {
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Unable to add unsafe memory into a lifetime.", 44);
    }

    // Now, do the needful.
    lmk_Chunk* chunk = lmk_alloc_getChunk(address);

    //? If this has a negligible lifetime bound to it already...
    if (is_not_undefined(chunk->lifetime)) {
        lmk_lifetime_remove(chunk->lifetime, address);
    }

    //? Just do this.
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
}

void lmk_lifetime_remove(lmk_Lifetime* lifetime, void* address) {
    //! Validate the memory to ensure we made it.
    if (!lmk_alloc_validate(address)) {
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Unable to remove unsafe memory from a lifetime's scope.", 55);
    }

    // Fetch the first entry in this lifetime that matches this one.
    lmk_Chunk* chunk = lmk_alloc_getChunk(address);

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
    chunk->lifetime = null;
}

void lmk_lifetime_move(lmk_Lifetime* destination, void* address) {
    //! Validate the memory to ensure we made it.
    if (!lmk_alloc_validate(address)) {
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Unable to move unsafe memory between different lifetimes.", 57);
    }

    // Fetch the first entry in this lifetime that matches this one.
    lmk_Chunk* chunk = lmk_alloc_getChunk(address);
    lmk_Lifetime* lifetime = chunk->lifetime;

    // Deallocate this one.
    lifetime->size -= chunk->$size;
    lifetime->length -= 1;

    // Adjust this out of existence.
    chunk->previous->next = chunk->next;
    chunk->next->previous = chunk->previous;

    //? Now, append it to destination...
    if (is_undefined(destination->head)) {
        destination->head = chunk;
        destination->tail = chunk;
    }

    //? Since this is not the first, make it the last one.
    else {
        chunk->previous = destination->tail;
        destination->tail->next = chunk;
        destination->tail = chunk;
    }

    // Do the general things.
    destination->size += chunk->$size;
    destination->length += 1;
    chunk->lifetime = destination;
}

lmk_Chunk* lmk_mem_alloc(size_t size, int type) {
    lmk_Chunk* mem = (lmk_Chunk*)malloc(size + sizeof(lmk_Chunk));

    // Set the verification parameters we'd be using internally.
    mem->$magic0 = LMK_OBJ_MAGIC0;
    mem->$magic1 = LMK_OBJ_MAGIC1;
    mem->$magic2 = LMK_OBJ_MAGIC2;

    // Set the other values.
    mem->$size = size;
    mem->$type = type;
    mem->$this = (void*)(((char*)mem) + sizeof(lmk_Chunk));

    // Now, the empty parameters.
    mem->deallocator = null;
    mem->lifetime = null;
    mem->next = null;
    mem->previous = null;

    // Return the memory.
    return mem;
}

void lmk_mem_dealloc(lmk_Chunk* chunk) {
    // If this is defined...
    if (!lmk_mem_validate(chunk)) {
        lmk_runtime_panic(mainIsolate, (uint8_t*)"Attempted to deallocate an unsafe pointer using the internal memory deallocation utilities.", 91);
    }

    //! Invoke the deallocator if any one is configured.
    if (is_not_undefined(chunk->deallocator)) {
        chunk->deallocator(chunk->$this);
    }

    // Let all of this go.
    free(chunk);
}
