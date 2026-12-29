#include <lmk/region.h>
#include <stdlib.h>
#include <string.h>

/* Forward declaration for the range-ledger helper defined in lifetime.c */
void __lmk_lifetime_ledger_insert(lmk_Lifetime* lifetime, uintptr_t start, uintptr_t end);
lmk_Chunk *__lmk_lifetime_ledger_remove(lmk_Lifetime *lifetime, uintptr_t start);

void* lmk_chunk_alloc(lmk_Lifetime* lifetime, size_t size, int type) {
    if (is_undefined(lifetime) || !atomic_load_explicit(&lifetime->alive, memory_order_acquire)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot allocate memory in an inactive lifetime.", 47, false));
    }

    // The legacy C bootstrap explicitly borrows its parent static arena.
    // Ordinary arenas may only be allocated from on their creating thread.
    if (lifetime != __static) lm_require_owner(lifetime);
    if (is_undefined(lifetime->arena)) {
        lifetime->arena = lmk_arena_new(LMK_ARENA_CAPACITY);
        lifetime->arena->owner = lifetime;
    }
    lmk_Arena *last=lifetime->arena->last;
    lmk_Chunk* chunk = lmk_arena_allocChunk(lifetime->arena, size ? size : 1, type);
    if (last != lifetime->arena->last) {
        lm_region_grew(lifetime, lifetime->arena->last->capacity);
    }
    size=chunk->$size;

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

    // Record the chunk's user-data address range in the per-lifetime ledger so
    // that lmk_lifetime_contains / lmk_lifetime_validate_ptr can locate it later.
    void* data = lmk_chunk_data(chunk);
    __lmk_lifetime_ledger_insert(lifetime, (uintptr_t)data, (uintptr_t)data + size);

    // Do the needful.
    return data;
}

void lmk_chunk_dealloc(lmk_Lifetime* lifetime, void* mem) {
    //? If the lifetime is no longer allocated... we basically do this to fix the libuv postoperation cleanup
    //? bugs with memory management.
    if (is_undefined(lifetime) || !mem) {
        return;
    }

    // Validate and erase in one lookup, before a destructor can re-enter.
    lmk_Chunk *chunk = __lmk_lifetime_ledger_remove(lifetime, (uintptr_t)mem);
    if (!chunk) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Unable to remove a reference from a lifetime which does not own it.", 67, false));
        return;
    }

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
    if (chunk->deallocator) {
        lmk_destructor drop = chunk->deallocator;
        chunk->deallocator = NULL;
        drop(mem);
    }

    // Arena-backed memory is released in bulk at lifetime teardown.
}

void lmk_libc_free(void* chunk) {
    free(chunk);
}

void* lmk_libc_malloc(size_t size) {
    // Arenas and task pool blocks both contain cache-aligned records.
    void *ptr;
    if (posix_memalign(&ptr, LMK_CACHELINE_SIZE, size ? size : 1)) abort();
    return memset(ptr, 0, size);
}
