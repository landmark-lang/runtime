#include <lmk/const.h>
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
    arena->data = (uint8_t *)lmk_libc_malloc(sizeof(uint8_t) * capacity);
    return arena;
}

static size_t __lmk_align_up(size_t value, size_t alignment) {
    return (value + (alignment - 1)) & ~(alignment - 1);
}

static lmk_Arena *lmk_arena_makeChild(lmk_Arena *parent, size_t required) {
    size_t nextCapacity = parent->capacity * 2;
    if (nextCapacity < required) {
        nextCapacity = required;
    }
    lmk_Arena *arena = lmk_arena_new(nextCapacity);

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
            cursor += 1;
            continue;
        }

        //? This is fine.
        lmk_Chunk *chunk = (lmk_Chunk *)data;

        // Move forward.
        cursor += sizeof(lmk_Chunk) + chunk->$size;

        // Then we move forward.
        if (is_not_undefined(chunk->deallocator)) {
            chunk->deallocator(chunk->$this);
        }
    }

    // Then move one.
    lmk_libc_free(arena->data);
    lmk_libc_free(arena);
}

lmk_Chunk *lmk_arena_allocChunk(lmk_Arena *arena, size_t size, int type) {
    lmk_Arena *current = arena;
    size_t required = __lmk_align_up(size + sizeof(lmk_Chunk), alignof(max_align_t));

    // While there is still more space to be given...
    while (current->capacity < current->size + required) {
        //? If this is null...
        if (is_undefined(current->next)) {
            current = lmk_arena_makeChild(arena, required);
            break;
        }

        // This is fine.
        current = current->next;
    }

    // Handle the memory related stuff here.
    uint8_t *data = &current->data[current->size];
    current->size += required;

    // Modify and then build the memory here.
    lmk_Chunk *mem = (lmk_Chunk *)data;

    // Set the verification parameters we'd be using internally.
    mem->$magic0 = LMK_OBJ_MAGIC0;
    mem->$magic1 = LMK_OBJ_MAGIC1;
    mem->$magic2 = LMK_OBJ_MAGIC2;

    // Set the other values.
    mem->$size = size;
    mem->$type = type;
    mem->$this = (void *)(data + sizeof(lmk_Chunk));

    // Now, the empty parameters.
    mem->deallocator = null;
    mem->lifetime = null;
    mem->next = null;
    mem->previous = null;

    // Return the memory.
    return mem;
}

void *lmk_arena_alloc(lmk_Arena *arena, size_t size, int type) {
    return lmk_arena_allocChunk(arena, size, type)->$this;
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
    void *result = lmk_arena_alloc(arena, size, chunk->$type);
    size_t copySize = chunk->$size < size ? chunk->$size : size;
    memcpy(result, chunk->$this, copySize);

    //? Return this.
    return result;
}

void lmk_arena_free(lmk_Arena *arena, void *mem) {
    (void)arena;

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
