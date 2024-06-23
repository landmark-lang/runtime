#ifndef __std_lmk_runtime
#define __std_lmk_runtime

#include <stdint.h>
#include <uv.h>

#define LMK_OBJ_MAGIC0 (0xDE)
#define LMK_OBJ_MAGIC1 (0xAD)
#define LMK_OBJ_MAGIC2 (0xFEED)

#define LMK_IO_STDIN (0)
#define LMK_IO_STDOUT (1)
#define LMK_IO_STDERR (2)

#define LMK_ARENA_CAPACITY (12 * 1024)

#define null (NULL)
#define undefined null
#define is_undefined(p) (p == null)
#define is_not_undefined(p) (p != null)
#define true (1)
#define false (0)
#define mut
#define Nullable
#define final
#define unsafe
#define public
#define exclusive

// Define all the structs ahead of time.
struct __lmk_Chunk;
struct __lmk_TypeInfo;
struct __lmk_Lifetime;
struct __lmk_Arena;

/**
 * @since 0.0.1
 *
 * The data type used to represent destructor functions in Landmark.
 */
typedef void (*lmk_destructor)(void*);

/**
 * @since 0.0.1
 *
 * The data type of functions that allow us to allocate memory inside of a Lifetime. All memory allocated in the content of this lifetime would be handled
 * using this allocator. This would kind of represent any third party allocators that users can define and use themselves.
 */
typedef void* (*lmk_allocator)(struct __lmk_Lifetime* lifetime, size_t size, struct __lmk_TypeInfo* type);

/**
 * @brief This is used in constructors to kind of bind something to the 'self' pointer in the case that the
 * 'self' pointer is not something already defined in a previous constructor.
 */
#define $initInstance(type, code)                             \
    if (is_undefined(self)) {                                 \
        self = lmk_object_alloc(__local, sizeof(type), code); \
    }

typedef struct __lmk_TypeInfo {
    char* name;
    int length;
    size_t id;
    size_t size;
} lmk_Type;

/**
 * @since 0.0.1
 * @brief The runtime representation of all the types inside a Landmark project.
 */
typedef struct __lmk_TypeTable {
    size_t length;
    size_t capacity;
    lmk_Type* types;
} lmk_TypeTable;

/**
 * A Landmark Arena. Basically used for arena allocations to kind of ensure that we are pooling memory into logical blocks, here and there.
 * This should never be used directly because this is neither attached to any lifetimes so it does not get cleaned up automatically ever.
 */
typedef struct __lmk_Arena {
    /**
     * To the next region of memory.
     */
    struct __lmk_Arena* next;

    /**
     * To the last region of memory we have here.
     */
    struct __lmk_Arena* last;

    /**
     * The total amount of memory this arena can hold.
     */
    size_t capacity;

    /**
     * How much memory the arena has allocated.
     */
    size_t size;

    /**
     * The data allocated by this arena.
     */
    uint8_t* data;
} lmk_Arena;

/**
 * One of the more opaque and lower level types in the Landmark runtime. You would only see this when you are working with creating a memory allocator.
 * It is what the implementation agnostic memory allocation function ACTUALLY works with. It is also the foundation behind runtime reflection in Landmark
 * and how we would get (or at leas try to get) a lot of reusability in C.
 */
typedef struct __lmk_Chunk {
    /**
     * First magic byte. This is the first of the bytes used to validate if a given chunk of memory is actually allocated by the Landmark
     * runtime. I mean, if it isn't, we do not want anybody to be able to free it, right?
     */
    uint8_t $magic0;

    /**
     * Second magic byte.
     */
    uint8_t $magic1;

    /**
     * A pointer to the chunk of memory that this Droppable represents. Well... this is supposed to be for easy access. This also means that we
     * can just terminate the program when this is not the expected value too.
     */
    void* $this;

    /**
     * The third and last entry that is used to confirm whether or not memory was allocated by Landmark. Which is fair.
     */
    uint16_t $magic2;

    /**
     * This is how we set the lifetime that this chunk of memory was allocated in.
     */
    struct __lmk_Lifetime* lifetime;

    /**
     * The type code of this object. It would direct to a lmk_TypeTable entry so we would be able to obtain the type information of this chunk of memory even after it
     * has been allocated at runtime.
     */
    size_t $type;

    /**
     * The size of this chunk of memory. Well, this might prove to be useful so I left it in here.
     */
    size_t $size;

    /**
     * The chunk of memory forward of this one in memory.
     */
    struct __lmk_Chunk* next;

    /**
     * The chunk of memory backward of this one in memory.
     */
    struct __lmk_Chunk* previous;

    /**
     * The destructor function that should be called when this gets deallocated. Only used when a class in Landmark overrides the Droppable
     * base. Which has that onDestroy function.
     */
    lmk_destructor deallocator;
} lmk_Chunk;

/**
 * A structure used to internally represent a lifetime. None of the fields get exposed to the Landmark environment so this is fair game. Inside
 * of Landmark, the Lifetime type is very opaque.
 */
typedef struct __lmk_Lifetime {
    /**
     * The first item that was allocated in this lifetime.
     */
    lmk_Chunk* head;

    /**
     * The last item that has been allocated in this lifetime.
     */
    lmk_Chunk* tail;

    /**
     * How many chunks of memory have been allocated so far inside of this lifetime.
     */
    size_t length;

    /**
     * How much memory has been allocated so far inside of this lifetime.
     */
    size_t size;

    /**
     * The arena allocator that handles allocating memory for this lifetime.
     */
    lmk_Arena* arena;

    /**
     * The next lifetime in this list of pointers. This property anr previous ONLY matter in scenarios where lifetimes are grouped together. A kind of
     * "optimization" that must be made when a user creates his or her own lifetime.
     */
    struct __lmk_Lifetime* next;

    /**
     * The last lifetime in the same group with this one.
     */
    struct __lmk_Lifetime* last;

    /**
     * The lifetime that owns the group inside which we find this one.
     */
    struct __lmk_Lifetime* group;
} lmk_Lifetime;

/**
 * The primary event loop that is used throughout the lifetime of this program. It is the event loop that would run on the main thread.
 */
extern uv_loop_t* mainIsolate;

/**
 * @since 0.0.1
 *
 * @brief The list of all types found at compile time and the way the Landmark runtime keeps track of the type
 * of an object at runtime.
 */
extern lmk_TypeTable* $typeTable;

/**
 * The lifetime of the running program. Basically, where global memory goes. As long as the program is running, this lifetime would not and
 * should not ever be deallocated. This would result in undefined behaviour.
 */
extern lmk_Lifetime* __static;

/**
 * The total number of objects that have been allocated since the start of this program. This is particularly useful because sometimes it is a useful debugging metric and
 * can be used to profile an application at different periods. I guess.
 */
extern int $objectCount;

// For managing memory and lifetimes.
lmk_Lifetime* lmk_lifetime_new(uint8_t isArena);
lmk_Arena* lmk_arena_new(size_t capacity);
void lmk_lifetime_group(lmk_Lifetime* lifetime, lmk_Lifetime* other);
void lmk_lifetime_dealloc(lmk_Lifetime* lifetime);
void lmk_lifetime_append(lmk_Lifetime* lifetime, void* address);
void lmk_lifetime_remove(lmk_Lifetime* lifetime, void* address);
void lmk_lifetime_move(lmk_Lifetime* destination, void* address);
lmk_Chunk* lmk_mem_alloc(size_t size, int type);
void lmk_arena_deallocate(lmk_Arena* arena);
lmk_Chunk* lmk_arena_allocChunk(lmk_Arena* arena, size_t size, int type);
void lmk_mem_dealloc(lmk_Chunk* chunk);

// For managing the type table.
void lmk_table_init(size_t capacity);
void lmk_table_set(int position, lmk_Type type);
lmk_Type lmk_table_initType(const char* alias, int length, int code);
lmk_Type lmk_table_typeOf(void* addr);

// For managing memory kind of.
void* lmk_chunk_alloc(lmk_Lifetime* lifetime, size_t size, int type);
void lmk_chunk_dealloc(lmk_Lifetime* lifetime, void* mem);
void lmk_libc_free(unsafe void* chunk);
void* lmk_libc_malloc(unsafe size_t size);
void* lmk_arena_alloc(lmk_Arena* arena, size_t size, int type);
void* lmk_arena_realloc(lmk_Arena* arena, void* mem, size_t size);
void lmk_arena_free(lmk_Arena* arena, void* mem);

// For allocating memory used by the runtime internally.
void* __lmk_chunk_alloc(size_t size);
void* __lmk_chunk_realloc(void* ptr, size_t size);
void* __lmk_chunk_calloc(size_t count, size_t size);
void __lmk_chunk_dealloc(void* address);

// For reading memory.
uint8_t* lmk_getRawOf(void* value);
uint64_t lmk_getReference(void* value);
uint8_t lmk_ptr_getByteAt(void* ptr, int i);
void lmk_ptr_setByteAt(mut void* ptr, int i, uint8_t value);
void* lmk_checkValidPointer(uint64_t address);
void* lmk_ptr_getValueAtOffset(void* ptr, int offset, int size, uint8_t unsafe);
void lmk_ptr_setValueAtOffset(void* ptr, int offset, int size, void* value, uint8_t isUnsafe);
int lmk_ptr_size(void* ptr);

// For retrieving the type of a variable at runtime.
void lmk_runtime_panic(void* eventLoop, uint8_t* content, size_t length);

// For I/O...
void lmk_io_printStdout(void* eventLoop, uint8_t* content, size_t length);
void lmk_io_printStdErr(void* eventLoop, uint8_t* content, size_t length);

/**
 * @since 0.0.1
 *
 * Helper function used to internally validate whether or not a chunk is actually fine and safe to handle with the Landmark runtime. Basically validates if this
 * was allocated using the Landmark pipeline or not. This validates the address it is given as if it were an actual Landmark Chunk of memory.
 */
inline uint8_t lmk_mem_validate(void* address) {
    lmk_Chunk* chunk = (lmk_Chunk*)address;
    return is_not_undefined(chunk) && chunk->$magic0 == LMK_OBJ_MAGIC0 && chunk->$magic1 == LMK_OBJ_MAGIC1 && chunk->$magic2 == LMK_OBJ_MAGIC2;
}

/**
 * @since 0.0.1
 *
 * Helper function used to internally validate whether or not a chunk is actually fine and safe to handle with the Landmark runtime. Basically validates if this
 * was allocated using the Landmark pipeline or not. This validates the address like as if it is memory referenced by a Chunk as metadata. Basically, memory that
 * would contain user defined information.
 */
inline uint8_t lmk_alloc_validate(void* address) {
    //? Break apart at the seams.
    if (is_undefined(address)) {
        return false;
    }

    // Then continue.
    char* __readable = (char*)address;

    // Then validate it as follows.i
    return lmk_mem_validate((void*)(__readable - sizeof(lmk_Chunk)));
}

/**
 * @since 0.0.1
 *
 * Utility function used to return the address where we expect the metadata for any chunk of memory allocated using the landmark
 * runtime to be found. Does not validate it so the caller is in charge of doing that.
 */
inline lmk_Chunk* lmk_alloc_getChunk(void* address) {
    char* __readable = (char*)address;
    return (lmk_Chunk*)(__readable - sizeof(lmk_Chunk));
}

#endif  // __std_lmk_runtime
