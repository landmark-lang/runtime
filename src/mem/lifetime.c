#include <lmk/region.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static size_t arenaSize = 0;
static const size_t LMK_LIFETIME_LEDGER_INITIAL_CAPACITY = 16;

/* Index the backing allocations of local lifetimes. Arena segments never
 * overlap or move. A predecessor search selects at most one lifetime whose
 * range ledger can contain an address. Only its owning thread can see it.
 * Cross-thread jobs copy their inputs or borrow pinned handles explicitly.
 * They must never discover ownership by walking another loop's ledgers. */
typedef struct {
    uintptr_t base;
    size_t capacity;
    lmk_Lifetime *owner;
} ArenaRange;

static _Thread_local struct {
    ArenaRange *ranges;
    size_t count, capacity;
    // The legacy C thread API can append to its parent's static arena.
    // Only the creator resolves those addresses, via its one static ledger.
    lmk_Lifetime *root;
    // Only default-sized storage is retained, at most 384 KiB per loop.
    void *idle[32];
    size_t idleCount;
} registry;

/* Short-lived call frames repeatedly request aligned backing blocks. Keep
 * a bounded supply on the allocating thread, separate from live ranges.
 * Every chunk, including its header and padding, is zeroed before use. */
void *lm_take_segment(size_t capacity) {
    if (capacity == LMK_ARENA_CAPACITY && registry.idleCount)
        return registry.idle[--registry.idleCount];
    void *block;
    if (posix_memalign(&block, LMK_CACHELINE_SIZE, capacity)) abort();
    return block;
}

/* Called only after all destructors ran and the owner left the lookup index.
 * Do not cache unmanaged blocks or keep anything after root retirement. */
void lm_return_segment(lmk_Arena *arena) {
    if (registry.root && arena->owner && arena->data && arena->capacity == LMK_ARENA_CAPACITY &&
        registry.idleCount < sizeof(registry.idle) / sizeof(registry.idle[0])) {
        registry.idle[registry.idleCount++] = arena->data;
    } else {
        lmk_libc_free(arena->data);
    }
}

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

static uv_once_t registryOnce = UV_ONCE_INIT;
static void init_registry(void) { arenaSize = getArenaSize(); }

/* Upper bound also gives the insertion point for a new, disjoint segment. */
static size_t after_address(uintptr_t address) {
    size_t lo = 0, hi = registry.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (registry.ranges[mid].base <= address) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

void lm_index_arena(lmk_Lifetime *owner, lmk_Arena *arena) {
    // The legacy C bootstrap borrows its parent's static lifetime. Never
    // publish a borrowed segment in the child's address index.
    if (owner == registry.root || (owner == __static && !registry.root)) return;
    uv_thread_t caller = uv_thread_self();
    if (!uv_thread_equal(&caller, &owner->ledgerOwner)) abort();
    if (registry.count == registry.capacity) {
        if (registry.capacity > SIZE_MAX / 2 / sizeof(ArenaRange)) abort();
        size_t capacity = registry.capacity ? registry.capacity * 2 : 32;
        ArenaRange *ranges = realloc(registry.ranges, capacity * sizeof(*ranges));
        if (!ranges) abort();
        registry.ranges = ranges;
        registry.capacity = capacity;
    }
    uintptr_t base = (uintptr_t)arena->data;
    size_t pos = after_address(base);
    ArenaRange *slot = registry.ranges + pos;
    memmove(slot + 1, slot, (registry.count - pos) * sizeof(*slot));
    *slot = (ArenaRange){base, arena->capacity, owner};
    registry.count++;
}

/* Unpublish all segments before any destructor can re-enter the allocator.
 * The final lifetime releases the index even on short-lived worker threads. */
static void unindex_lifetime(lmk_Lifetime *owner) {
    uv_thread_t caller = uv_thread_self();
    if (!uv_thread_equal(&caller, &owner->ledgerOwner)) abort();
    if (owner == registry.root) {
        registry.root = NULL;
        while (registry.idleCount) lmk_libc_free(registry.idle[--registry.idleCount]);
    } else {
        for (lmk_Arena *a = owner->arena; a; a = a->next) {
            if (!a->data) continue;
            size_t pos = after_address((uintptr_t)a->data);
            if (!pos || registry.ranges[pos - 1].base != (uintptr_t)a->data ||
                registry.ranges[pos - 1].owner != owner) abort();
            memmove(registry.ranges + pos - 1, registry.ranges + pos,
                    (registry.count - pos) * sizeof(ArenaRange));
            registry.count--;
        }
    }
    if (!registry.count && !registry.root) {
        free(registry.ranges);
        registry.ranges = NULL;
        registry.capacity = 0;
    }
}

static int __lmk_lifetime_ledger_find_index(lmk_Lifetime* lifetime,
                                            uintptr_t address,
                                            uint8_t allowSubChunk,
                                            uintptr_t* outStart,
                                            uintptr_t* outEnd) {
    if (is_undefined(lifetime) ||
        lifetime->rangeCount == 0 ||
        is_undefined(lifetime->rangeStarts) ||
        is_undefined(lifetime->rangeEnds)) {
        return -1;
    }

    size_t lo = 0;
    size_t hi = lifetime->rangeCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (lifetime->rangeStarts[mid] <= address) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    if (lo == 0) {
        return -1;
    }

    size_t index = lo - 1;
    uintptr_t start = lifetime->rangeStarts[index];
    uintptr_t end = lifetime->rangeEnds[index];
    if (start != address && (!allowSubChunk || address >= end)) {
        return -1;
    }

    if (is_not_undefined(outStart)) {
        *outStart = start;
    }
    if (is_not_undefined(outEnd)) {
        *outEnd = end;
    }
    return (int)index;
}

void __lmk_lifetime_ledger_remove(lmk_Lifetime* lifetime, uintptr_t start, uintptr_t end) {
    int index = __lmk_lifetime_ledger_find_index(lifetime, start, false, null, null);
    if (index < 0) {
        return;
    }

    if (lifetime->rangeEnds[index] != end) {
        return;
    }

    size_t tailCount = lifetime->rangeCount - (size_t)index - 1;
    if (tailCount > 0) {
        memmove(&lifetime->rangeStarts[index],
                &lifetime->rangeStarts[index + 1],
                tailCount * sizeof(uintptr_t));
        memmove(&lifetime->rangeEnds[index],
                &lifetime->rangeEnds[index + 1],
                tailCount * sizeof(uintptr_t));
    }

    lifetime->rangeCount--;
}

lmk_Lifetime* lmk_lifetime_new(lmk_Thread* thread) {
    return lmk_lifetime_newClass(thread, lmk_LifetimeLocal, null);
}

lmk_Lifetime* lmk_lifetime_newClass(lmk_Thread* thread, lmk_LifetimeClass klass, lmk_Lifetime* parent) {
    //? If the arena size is still unknown....
    uv_once(&registryOnce, init_registry);

    //? Now, create the lifetime.
    lmk_Lifetime* lifetime = (lmk_Lifetime*)lmk_libc_malloc(sizeof(lmk_Lifetime));

    // This is fair enough.
    lifetime->ledgerOwner = uv_thread_self();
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

    // Range ledger: start with no capacity; the first allocation will grow it.
    lifetime->rangeStarts = null;
    lifetime->rangeEnds = null;
    lifetime->rangeCount = 0;
    lifetime->rangeCapacity = 0;

    if (klass == lmk_LifetimeStatic && !registry.root) registry.root = lifetime;
    lifetime->arena->owner = lifetime;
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
    if(lifetime->region)lm_region_retain(lifetime);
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
            if(lifetime->region)lm_region_release(lifetime);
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

/* The caller relinquishes ownership permanently. The final libuv close
 * callback releases a remaining handle pin on the owner thread. */
void lmk_lifetime_retire(lmk_Lifetime *lifetime) {
    if (!lifetime || lifetime==__static || lifetime->retired) abort();
    lifetime->retired=true;
    if (lmk_lifetime_canRelease(lifetime)) lmk_lifetime_dealloc(lifetime);
}

void lmk_lifetime_dealloc(lmk_Lifetime* lifetime) {
    //? If this is undefined...
    if (is_undefined(lifetime)) {
        return;
    }

    if (!lmk_lifetime_canRelease(lifetime)) {
        lmk_runtime_panic(lifetime->thread, __lmk_string_new("Attempted to deallocate a pinned lifetime while async tasks still reference it.", 79, false));
        return;
    }

    unindex_lifetime(lifetime);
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
            lmk_Chunk* next = chunk->next;
            lmk_mem_dealloc(chunk);
            chunk = next;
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
        child->next = NULL; // siblings are released by this loop
        child->group = NULL;
        lmk_lifetime_dealloc(child);

        // Move forward afterwards.
        child = next;
    }

    // Release the range ledger — always heap-allocated independently of the arena.
    if (is_not_undefined(lifetime->rangeStarts)) {
        free(lifetime->rangeStarts);
        lifetime->rangeStarts = null;
    }
    if (is_not_undefined(lifetime->rangeEnds)) {
        free(lifetime->rangeEnds);
        lifetime->rangeEnds = null;
    }
    lifetime->rangeCount = 0;
    lifetime->rangeCapacity = 0;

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
    lmk_Chunk* mem = (lmk_Chunk*)lmk_libc_malloc(lmk_chunk_allocation_span(size));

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

void lmk_mem_dealloc(lmk_Chunk* chunk) {
    // If this is defined...
    if (!lmk_mem_validate(chunk)) {
        lmk_runtime_panic($mainThread, __lmk_string_new("Attempted to deallocate an unsafe pointer using the internal memory deallocation utilities.", 91, false));
    }

    //! Invoke the deallocator if any one is configured.
    if (is_not_undefined(chunk->deallocator)) {
        chunk->deallocator(lmk_chunk_data(chunk));
    }

    // Let all of this go.
    lmk_libc_free(chunk);
}

/* ---------------------------------------------------------------------------
 * Internal helper: insert a [start, end) range into the lifetime's sorted
 * range ledger.  The ledger is a plain heap-allocated pair of uintptr_t[]
 * arrays managed outside the arena so that it remains valid while the arena
 * itself is being interrogated.
 * --------------------------------------------------------------------------- */
void __lmk_lifetime_ledger_insert(lmk_Lifetime* lifetime, uintptr_t start, uintptr_t end) {
    // Grow the ledger if needed (doubling strategy, initial capacity 16).
    if (lifetime->rangeCount >= lifetime->rangeCapacity) {
        if (lifetime->rangeCapacity > SIZE_MAX / 2 / sizeof(uintptr_t)) abort();
        size_t newCap = lifetime->rangeCapacity == 0
                      ? LMK_LIFETIME_LEDGER_INITIAL_CAPACITY
                      : lifetime->rangeCapacity * 2;
        uintptr_t* newStarts = (uintptr_t*)malloc(newCap * sizeof(uintptr_t));
        uintptr_t* newEnds = (uintptr_t*)malloc(newCap * sizeof(uintptr_t));
        // Returning an untracked allocation would bypass lifetime barriers.
        if (!newStarts || !newEnds) abort();
        if (lifetime->rangeCount > 0) {
            memcpy(newStarts, lifetime->rangeStarts, lifetime->rangeCount * sizeof(uintptr_t));
            memcpy(newEnds, lifetime->rangeEnds, lifetime->rangeCount * sizeof(uintptr_t));
        }
        free(lifetime->rangeStarts);
        free(lifetime->rangeEnds);
        lifetime->rangeStarts   = newStarts;
        lifetime->rangeEnds     = newEnds;
        lifetime->rangeCapacity = newCap;
    }

    // Find insertion point via binary search to maintain ascending order.
    size_t lo = 0, hi = lifetime->rangeCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (lifetime->rangeStarts[mid] < start) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    // Shift everything from lo onward to make room using memmove for efficiency.
    size_t count = lifetime->rangeCount;
    if (lo < count) {
        memmove(&lifetime->rangeStarts[lo + 1], &lifetime->rangeStarts[lo], (count - lo) * sizeof(uintptr_t));
        memmove(&lifetime->rangeEnds[lo + 1],   &lifetime->rangeEnds[lo],   (count - lo) * sizeof(uintptr_t));
    }

    lifetime->rangeStarts[lo] = start;
    lifetime->rangeEnds[lo]   = end;
    lifetime->rangeCount++;
}

/* ---------------------------------------------------------------------------
 * Public API: lmk_lifetime_contains
 * --------------------------------------------------------------------------- */
uint8_t lmk_lifetime_contains(lmk_Lifetime* lifetime, const void* ptr, uint8_t allowSubChunk) {
    if (is_undefined(lifetime) || is_undefined(ptr)) {
        return false;
    }

    return lmk_lifetime_resolve_chunk(lifetime,ptr,allowSubChunk)!=NULL;
}

static lmk_Chunk* storage(lmk_Lifetime* lifetime, const void* ptr, uint8_t allowSubChunk) {
    uintptr_t start = 0;
    if (__lmk_lifetime_ledger_find_index(lifetime, (uintptr_t)ptr, allowSubChunk, &start, null) < 0) {
        return null;
    }

    lmk_Chunk* chunk = (lmk_Chunk*)(start - sizeof(lmk_Chunk));
    return lmk_mem_validate(chunk) ? chunk : null;
}

lmk_Chunk* lmk_lifetime_resolve_chunk(lmk_Lifetime *lifetime,const void *ptr,uint8_t allowSubChunk){
    uv_thread_t caller = uv_thread_self();
    if (!lifetime || !uv_thread_equal(&caller, &lifetime->ledgerOwner)) return NULL;
    lmk_Chunk *c=storage(lifetime,ptr,allowSubChunk);
    return c && !c->invalidated ? c : NULL;
}

lmk_Chunk* lmk_alloc_resolve_chunk(const void* address) {
    lmk_Chunk *c=lmk_alloc_resolve_storage(address);
    return c && !c->invalidated ? c : NULL;
}

lmk_Chunk* lmk_alloc_resolve_storage(const void* address) {
    if (is_undefined(address)) {
        return null;
    }


    // Never read a candidate header until the allocation ledger has
    // verified the exact payload interval. Padding and removed chunks miss.
    uintptr_t key = (uintptr_t)address;
    size_t pos = after_address(key);
    if (pos) {
        ArenaRange range = registry.ranges[pos - 1];
        if (key - range.base < range.capacity) return storage(range.owner, address, true);
    }
    return registry.root ? storage(registry.root, address, true) : NULL;
}

/* ---------------------------------------------------------------------------
 * Public API: lmk_lifetime_common_ancestor
 * --------------------------------------------------------------------------- */
lmk_Lifetime* lmk_lifetime_common_ancestor(lmk_Lifetime* a, lmk_Lifetime* b) {
    if (is_undefined(a)) { return b; }
    if (is_undefined(b)) { return a; }
    if (a == b)          { return a; }

    // Count the depth of each lifetime to the static root so we can align them.
    size_t depthA = 0, depthB = 0;
    for (lmk_Lifetime* p = a; is_not_undefined(p); p = p->parent) { depthA++; }
    for (lmk_Lifetime* p = b; is_not_undefined(p); p = p->parent) { depthB++; }

    // Advance the deeper one up so both are at the same depth.
    lmk_Lifetime* pa = a;
    lmk_Lifetime* pb = b;
    while (depthA > depthB) { pa = pa->parent; depthA--; }
    while (depthB > depthA) { pb = pb->parent; depthB--; }

    // Walk both up together until they meet.
    while (is_not_undefined(pa) && pa != pb) {
        pa = pa->parent;
        pb = pb->parent;
    }
    return pa;
}

/* ---------------------------------------------------------------------------
 * Public API: lmk_lifetime_validate_ptr
 *
 * Bottom-up traversal with Common Ancestor Optimization:
 *  - Check localLifetime first (innermost scope).
 *  - Check objectLifetime next.
 *  - Compute the common ancestor of both to avoid re-traversing the shared
 *    prefix of the parent chain.
 *  - Walk from the common ancestor (or from the deeper of the two checked
 *    lifetimes) up to the Static root.
 * --------------------------------------------------------------------------- */
uint8_t lmk_lifetime_validate_ptr(const void* ptr, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime, uint8_t allowSubChunk) {
    if (is_undefined(ptr)) {
        return false;
    }

    // 1. Innermost scope first.
    if (is_not_undefined(localLifetime) && lmk_lifetime_contains(localLifetime, ptr, allowSubChunk)) {
        return true;
    }

    // 2. Object lifetime.
    if (is_not_undefined(objectLifetime) && lmk_lifetime_contains(objectLifetime, ptr, allowSubChunk)) {
        return true;
    }

    // 3. Walk the parent chain starting at the common ancestor to avoid
    //    redundant traversal over the shared prefix of the two lifetime trees.
    lmk_Lifetime* ancestor = lmk_lifetime_common_ancestor(localLifetime, objectLifetime);

    // Skip past the ancestor itself if we already implicitly checked it through
    // one of the direct lifetime checks above; begin walking from its parent.
    lmk_Lifetime* cursor = is_not_undefined(ancestor) ? ancestor->parent : null;

    while (is_not_undefined(cursor)) {
        if (lmk_lifetime_contains(cursor, ptr, allowSubChunk)) {
            return true;
        }
        // Static lifetime has no parent — stop here.
        if (cursor->klass == lmk_LifetimeStatic) {
            break;
        }
        cursor = cursor->parent;
    }

    return false;
}
