#include <lmk/const.h>
#include <stdlib.h>
#include <strings.h>

static size_t arenaSize = 0;

static size_t getArenaSize() {
    size_t length = 512;
    char* buffer = lmk_libc_malloc(length);
    char* unused;

    //? The default value is this good one.
    size_t value = LMK_ARENA_CAPACITY;
    int result = uv_os_getenv("LMK_ARENA_SIZE", buffer, &length);

    //? If this was fine...
    if (!result) {
        value = strtoul(buffer, &unused, 10);

        //? If this is less than 1024...
        if (value < 1024) {
            value = LMK_ARENA_CAPACITY;
        }
    }

    //? We just move on.
    lmk_libc_free(buffer);
    return value;
}

lmk_Lifetime* lmk_lifetime_new(lmk_Thread* thread, uint8_t isArena) {
    return lmk_lifetime_newClass(thread, isArena, lmk_LifetimeLocal, null);
}

lmk_Lifetime* lmk_lifetime_newClass(lmk_Thread* thread, uint8_t isArena, lmk_LifetimeClass klass, lmk_Lifetime* parent) {
    (void)isArena;

    //? If the arena size is still unknown....
    if (arenaSize == 0) {
        arenaSize = getArenaSize();
    }

    //? Now, create the lifetime.
    lmk_Lifetime* lifetime = (lmk_Lifetime*)lmk_libc_malloc(sizeof(lmk_Lifetime));

    // This is fair enough.
    lifetime->head = null;
    lifetime->tail = null;
    lifetime->length = 0;
    lifetime->size = 0;
    lifetime->next = null;
    lifetime->last = null;
    lifetime->group = null;
    lifetime->arena = lmk_arena_new(arenaSize);
    lifetime->thread = thread;
    lifetime->klass = klass;
    lifetime->parent = parent;
    atomic_init(&lifetime->pinCount, 0);
    atomic_init(&lifetime->alive, true);

    // Return this one.
    return lifetime;
}

lmk_Lifetime* lmk_lifetime_root(lmk_Lifetime* lifetime) {
    lmk_Lifetime* current = lifetime;
    while (is_not_undefined(current) && is_not_undefined(current->parent)) {
        current = current->parent;
    }
    return current;
}

void lmk_lifetime_pin(lmk_Lifetime* lifetime) {
    if (is_undefined(lifetime)) {
        return;
    }
    atomic_fetch_add_explicit(&lifetime->pinCount, 1, memory_order_relaxed);
}

void lmk_lifetime_unpin(lmk_Lifetime* lifetime) {
    if (is_undefined(lifetime)) {
        return;
    }

    size_t current = atomic_load_explicit(&lifetime->pinCount, memory_order_relaxed);
    while (current > 0) {
        if (atomic_compare_exchange_weak_explicit(
                &lifetime->pinCount,
                &current,
                current - 1,
                memory_order_release,
                memory_order_relaxed)) {
            return;
        }
    }
}

uint8_t lmk_lifetime_canRelease(lmk_Lifetime* lifetime) {
    if (is_undefined(lifetime)) {
        return true;
    }
    return atomic_load_explicit(&lifetime->pinCount, memory_order_acquire) == 0;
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

    if (!lmk_lifetime_canRelease(lifetime)) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Attempted to deallocate a pinned lifetime while async tasks still reference it.", 78, false));
    }

    atomic_store_explicit(&lifetime->alive, false, memory_order_release);

    //? If this was not configured to use arena allocation.
    if (is_undefined(lifetime->arena)) {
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
    } else {
        lmk_arena_deallocate(lifetime->arena);
        lifetime->arena = null;
    }

    // Next, we deallocate each child.
    lmk_Lifetime* child = lifetime->next;

    // While child is not null...
    while (is_not_undefined(child)) {
        lmk_Lifetime* next = child->next;
        // This is fine too.
        lmk_lifetime_dealloc(child);

        // Move forward afterwards.
        child = next;
    }

    // Deallocate the memory used by this lifetime itself.
    lmk_libc_free(lifetime);
}

void lmk_lifetime_append(lmk_Lifetime* lifetime, void* address) {
    //? If you are trying to append memory to an arena allocated lifetime...
    if (is_not_undefined(lifetime->arena)) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Memory cannot be appended to a lifetime that uses the arena allocator.", 70, false));
    }

    //! Validate the memory to ensure we made it.
    if (!lmk_alloc_validate(address)) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Unable to add unsafe memory into a lifetime.", 44, false));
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
    //? If you are trying to append memory to an arena allocated lifetime...
    if (is_not_undefined(lifetime->arena)) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Memory cannot be removed from a lifetime that uses the arena allocator.", 71, false));
    }

    //! Validate the memory to ensure we made it.
    if (!lmk_alloc_validate(address)) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Unable to remove unsafe memory from a lifetime's scope.", 55, false));
    }

    // Fetch the first entry in this lifetime that matches this one.
    lmk_Chunk* chunk = lmk_alloc_getChunk(address);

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

    if (is_not_undefined(chunk->next)) {
        chunk->next->previous = chunk->previous;
    } else {
        lifetime->tail = chunk->previous;
    }

    chunk->lifetime = null;
    chunk->next = null;
    chunk->previous = null;
}

void lmk_lifetime_move(lmk_Lifetime* destination, void* address) {
    if (is_not_undefined(destination->arena)) {
        lmk_runtime_panic(destination->thread, __lmk_string_new("Memory cannot be moved to a lifetime that uses the arena allocator.", 67, false));
    }

    //! Validate the memory to ensure we made it.
    if (!lmk_alloc_validate(address)) {
        lmk_runtime_panic(destination->thread, __lmk_string_new("Unable to move unsafe memory between different lifetimes.", 57, false));
    }

    // Fetch the first entry in this lifetime that matches this one.
    lmk_Chunk* chunk = lmk_alloc_getChunk(address);
    lmk_Lifetime* lifetime = chunk->lifetime;

    // Deallocate this one.
    lifetime->size -= chunk->$size;
    lifetime->length -= 1;

    // Adjust this out of existence.
    if (is_not_undefined(chunk->previous)) {
        chunk->previous->next = chunk->next;
    } else {
        lifetime->head = chunk->next;
    }

    if (is_not_undefined(chunk->next)) {
        chunk->next->previous = chunk->previous;
    } else {
        lifetime->tail = chunk->previous;
    }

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
    lmk_Chunk* mem = (lmk_Chunk*)lmk_libc_malloc(size + sizeof(lmk_Chunk));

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
        lmk_runtime_panic($mainThread, __lmk_string_new("Attempted to deallocate an unsafe pointer using the internal memory deallocation utilities.", 91, false));
    }

    //! Invoke the deallocator if any one is configured.
    if (is_not_undefined(chunk->deallocator)) {
        chunk->deallocator(chunk->$this);
    }

    // Let all of this go.
    lmk_libc_free(chunk);
}
