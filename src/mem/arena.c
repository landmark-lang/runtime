#include <lmk/region.h>
#include <string.h>
#include <strings.h>
#include <stddef.h>
#include <stdalign.h>

lmk_Arena *lmk_arena_new(size_t capacity) {
    lmk_Arena *arena = (lmk_Arena *)lmk_libc_malloc(sizeof(lmk_Arena));
    arena->capacity = capacity;
    arena->size = 0;
    arena->next = null;
    arena->last = null;
    // A lifetime used only for dependency edges needs no payload storage.
    arena->data = NULL;
    return arena;
}

static lmk_Arena *lmk_arena_makeChild(lmk_Arena *parent, size_t required) {
    size_t previous=parent->last ? parent->last->capacity : parent->capacity;
    size_t nextCapacity=previous>SIZE_MAX/2 ? required : previous*2;
    if (nextCapacity < required) {
        nextCapacity = required;
    }
    lmk_Arena *arena = lmk_arena_new(nextCapacity);
    arena->owner = parent->owner;
    if (arena->owner) arena->firstRange = arena->owner->rangeCount;

    //? If this is the first entry...
    if (is_undefined(parent->next)) {
        parent->next = arena;
        parent->last = arena;
    }

    //? This is fine.
    else {
        parent->last->next = arena;
        parent->last = arena;
    }

    // This is fair.
    arena->last = null;
    arena->next = null;

    // Return this child that has  been made.
    return arena;
}

static void lmk_arena_destroy(lmk_Arena *arena) {
    size_t cursor = 0;

    //? While this is is good space...
    while (cursor < arena->size) {
        // Get this reference.
        uint8_t *data = &arena->data[cursor];

        //? We have encountered freed up arena memory. So, do something about it.
        if (!lmk_mem_validate(data)) {
            abort(); // Corrupt header: scanning payload bytes as chunks is unsafe.
        }

        //? This is fine.
        lmk_Chunk *chunk = (lmk_Chunk *)data;

        // Move forward.
        cursor += lmk_chunk_allocation_span(chunk->$size);

        // Then we move forward.
        if (is_not_undefined(chunk->deallocator)) {
            chunk->deallocator(lmk_chunk_data(chunk));
        }
    }

    // Then move one.
    lm_return_segment(arena);
    lmk_libc_free(arena);
}

lmk_Chunk *lmk_arena_allocChunk(lmk_Arena *arena, size_t size, int type) {
    lmk_Arena *current = arena->last ? arena->last : arena;
    const size_t required = lmk_chunk_allocation_span(size);

    // While there is still more space to be given...
    if (required > current->capacity - current->size) current=lmk_arena_makeChild(arena,required);

    // Reserve the segment once, then initialize only the bytes actually
    // handed out. This also clears reused request buffers and chunk flags.
    if (!current->data) {
        current->data = lm_take_segment(current->capacity);
        if (current->owner) lm_index_arena(current->owner, current);
    }
    uint8_t *data = &current->data[current->size];
    current->size += required;
    memset(data, 0, required);

    // Modify and then build the memory here.
    lmk_Chunk *mem = (lmk_Chunk *)data;

    // Set the verification parameters we'd be using internally.
    mem->$magic0 = LMK_OBJ_MAGIC0;
    mem->$magic1 = LMK_OBJ_MAGIC1;
    mem->$magic2 = LMK_OBJ_MAGIC2;

    // Set the other values.
    mem->$size = size;
    mem->$type = type;

    // Now, the empty parameters.
    mem->deallocator = null;
    mem->lifetime = null;
    mem->next = null;
    mem->previous = null;

    // Return the memory.
    return mem;
}

void *lmk_arena_alloc(lmk_Arena *arena, size_t size, int type) {
    return lmk_chunk_data(lmk_arena_allocChunk(arena, size, type));
}

void *lmk_arena_realloc(lmk_Arena *arena, void *mem, size_t size) {
    // If this is defined...
    if (!lmk_alloc_validate(mem)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Attempted to reallocate an unsafe pointer using the internal memory reallocation utilities.", 91, false));
    }

    // Do some more stuff...
    lmk_Chunk *chunk = lmk_alloc_getChunk(mem);

    //? If this is in right range.
    if (chunk->$size >= size) {
        return mem;
    }

    //? Since we can be fine...
    void *result = chunk->lifetime ? lmk_chunk_alloc(chunk->lifetime, size, chunk->$type)
                                  : lmk_arena_alloc(arena, size, chunk->$type);
    size_t copySize = chunk->$size < size ? chunk->$size : size;
    memcpy(result, lmk_chunk_data(chunk), copySize);

    //? Return this.
    return result;
}

void lmk_arena_free(void *mem) {
    // If this could not be validated...
    if (!lmk_alloc_validate(mem)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Cannot deallocate any memory inside of an arena if it was not allocated using the Landmark runtime.", 99, false));
    }
}

void lmk_arena_deallocate(lmk_Arena *arena) {
    //? Check for undefined.
    if (is_undefined(arena)) {
        return;
    }

    //? Look at all of the allocator's children....
    lmk_Arena *child = arena->next;

    //? While there are children to consume... consume them.
    while (is_not_undefined(child) && is_not_undefined(arena->last)) {
        lmk_Arena *next = child->next;

        // Destroy this one.
        lmk_arena_destroy(child);

        // Move forward.
        child = next;
    }

    //? Destroy this one last.
    lmk_arena_destroy(arena);
}
