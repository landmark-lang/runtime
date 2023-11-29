#ifndef __std_lmk_runtime
#define __std_lmk_runtime

#include <stdint.h>

#define null                ((void*)0)

#define undefined           null

#define is_undefined(p)     (p == null)

#define is_not_undefined(p) (p != null)

#define true                (1)

#define false               (0)

#define mut

#define Nullable

#define final

/**
 * The data type used to represent destructor functions in Landmark.
 */
typedef void(*lmk_destructor)(void*);

/**
 * A macro thrown into every class in Landmark so that there would be proper execution at runtime.
 */
#define $LmkReflection      lmk_destructor $dropFn; \
                            std_lmk_int64 $type;\
                            LmkLifetime* $lifetime;\
                            std_lmk_int64 $id;\
							std_lmk_int64 $size;

/**
 * @brief Shorthand macro used to create a new lifetime for all reference types within a function body. This is 
 * particularly useful because I do not want to have to emit that code by hand every time.
 */
#define $new_Lifetime       LmkLifetime* $lifetime = lmk_lifetime_init()

/**
 * @brief This is used in constructors to kind of bind objects to the 'eternal' static lifetime. This is done because
 * we cannot create any new objects without a lifetime.
 */
#define $initInstance_Lifetime	if(is_undefined($lifetime)) $lifetime = $__static

/**
 * Shorthand macro used to deallocate the lifetime in this specific scope. This is usually used to clean up all memory
 * used inside of a function after the function has been finished.
 */
#define $destroy_Lifetime   lmk_lifetime_deallocate($lifetime)

/**
 * Shorthad macro used to deallocate the lifetime in thi
 */
#define $delete(object)     lmk_object_remove($lifetime)

typedef struct __lmk_TypeInfo {
	char* name;
	int length;
	uint64_t id;
}	LmkType;

typedef struct lmk_ObjectLifetime {
    int64_t size;
    int64_t capacity;
    void** data;
}	LmkLifetime;

/**
 * @since 0.0.1
 * @brief The runtime representation of all the types inside a Landmark project.
 */
typedef struct __lmk_TypeTable {
	uint64_t length;
	uint64_t capacity;
	LmkType* types;
}	lmk_TypeTable;

typedef struct {
	lmk_destructor $dropFn; 
	int64_t $type;
	LmkLifetime* $lifetime;
	int64_t $id;
	int64_t $size;
}	lmk_Droppable;

/**
 * @since 0.0.1
 * @brief The list of all types found at compile time and the way the Landmark runtime keeps track of the type
 * of an object at runtime.
 */
extern lmk_TypeTable* typeTable;
extern int objectCount;

// For errors and error handling.
extern void lmk_runtime_panic(char* error);

/**
 * @brief The static lifetime that generally means that this lives forever.
 */
extern LmkLifetime* $__static;

// For managing lifetimes.
LmkLifetime* lmk_lifetime_init();
void lmk_lifetime_deallocate(LmkLifetime* lifetime);

// For managing memory allocation and things like that.
void* lmk_object_init(LmkLifetime* lifetime, int size);
void lmk_object_push(LmkLifetime* lifetime, void* object);
void lmk_object_remove(LmkLifetime* lifetime, void* object);
void lmk_object_delete(void* object);

// For managing the type table.
lmk_TypeTable* lmk_table_init(uint64_t capacity);
void lmk_table_set(lmk_TypeTable* table, int position, LmkType type);
void lmk_table_deallocate(lmk_TypeTable* table);

// For managing memory kind of.
void* lmk_chunk_alloc(int size);
void lmk_chunk_dealloc(void* chunk);
uint8_t lmk_ptr_getByteAt(void* ptr, int i);
void lmk_ptr_setByteAt(mut void* ptr, int i, uint8_t value);
int lmk_ptr_size(void* ptr);

void lmk_libc_free(void* chunk);
void* lmk_libc_malloc(uint32_t size);

uint8_t* lmk_getRawOf(void* value);
uint64_t lmk_getReference(void* value);
void* lmk_checkValidPointer(uint64_t address);


// For retrieving the type of a variable at runtime.
char* lmk_typeOf(uint64_t id);
void lmk_runtime_panic(char* error);

#endif // __std_lmk_runtime
