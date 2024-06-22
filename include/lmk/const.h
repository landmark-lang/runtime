#ifndef __std_lmk_runtime
#define __std_lmk_runtime

#include <stdint.h>
#include <uv.h>

#define LMK_OBJ_MAGIC0 (0xDE)
#define LMK_OBJ_MAGIC1 (0xAD)
#define LMK_OBJ_MAGIC2 (0xFEED)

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

/**
 * The data type used to represent destructor functions in Landmark.
 */
typedef void (*lmk_destructor)(void*);

/**
 * @brief This is used in constructors to kind of bind something to the 'this' pointer in the case that the
 * 'this' pointer is not something predefined.
 */
#define $initInstance(type, code)                             \
    if (is_undefined(this)) {                                 \
        this = lmk_object_alloc(__local, sizeof(type), code); \
    }

typedef struct __lmk_TypeInfo {
    char* name;
    int length;
    size_t id;
} LmkType;

/**
 * @since 0.0.1
 * @brief The runtime representation of all the types inside a Landmark project.
 */
typedef struct __lmk_TypeTable {
    size_t length;
    size_t capacity;
    LmkType* types;
} lmk_TypeTable;

typedef struct {
    uint8_t $magic0;
    uint8_t $magic1;
    void* $this;
    uint16_t $magic2;
    void* $root;  // The pointer that this one offshoots from.
    uintptr_t $type;
    uintptr_t $size;
    lmk_destructor deallocator;
} __attribute__((packed)) lmk_Droppable;

typedef struct __LMK_LIFETIME {
    lmk_Droppable** values;
    size_t capacity;
    size_t length;
    size_t size;
} LmkLifetime;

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
 * The total number of objects that have been allocated
 */
extern int $objectCount;

// For managing memory and lifetimes.
LmkLifetime* lmk_lifetime_new();
void lmk_lifetime_dealloc();

// For managing the type table.
lmk_TypeTable* lmk_table_init(uint64_t capacity);
void lmk_table_set(lmk_TypeTable* table, int position, LmkType* type);
void lmk_table_deallocate(lmk_TypeTable* table);
LmkType* lmk_type_init(const char* alias, int length, int code);

// For managing memory kind of.
void* lmk_chunk_alloc(LmkLifetime* lifetime, int size);
void lmk_chunk_dealloc(LmkLifetime* lifetime, void* chunk);
void* lmk_object_alloc(LmkLifetime* lifetime, int size, int type);
void lmk_object_dealloc(LmkLifetime* lifetime, void* chunk);

// For managing memory without any kind of tracking overhead.
void lmk_libc_free(unsafe void* chunk);
void* lmk_libc_malloc(unsafe uint32_t size);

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
void lmk_runtime_panic(uint8_t* error);
uint8_t lmk_alloc_magicMatch(void* addr);
uintptr_t lmk_typeOf(void* addr);

// For I/O...
void lmk_io_printStdout(uint8_t* content, size_t length);
void lmk_io_printStdErr(uint8_t* content, size_t length);

#endif  // __std_lmk_runtime
