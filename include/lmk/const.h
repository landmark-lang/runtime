#ifndef __std_lmk_runtime
#define __std_lmk_runtime

#include <stdint.h>

#define LMK_OBJ_MAGIC0		(0xDE)
#define LMK_OBJ_MAGIC1 		(0xAD)
#define LMK_OBJ_MAGIC2 		(0xFEED)

#define LMK_OBJ_RESV1		(0xBABA)

#define LMK_OBJ_RESV2		(0xFFFF)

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
#define $LmkReflection      uint8_t $magic0;\
							uint8_t $magic1;\
							uint16_t $magic2;\
							uint16_t $reserved0;\
							lmk_destructor $dropFn;\
							uintptr_t $type;\
							uint16_t $reserved1;\
							uint16_t $refs;\
							uintptr_t $id;\
							uint8_t $persistent;\
							uintptr_t $size;

/**
 * @brief Shorthand macro used to create a new lifetime for all reference types within a function body. This is 
 * particularly useful because I do not want to have to emit that code by hand every time.
 */
#define $new_Lifetime       LmkLifetime* $lifetime = lmk_lifetime_init()

/**
 * @brief This is used in constructors to kind of bind something to the 'this' pointer in the case that the 
 * 'this' pointer is not something predefined.
 */
#define $initInstance(type, code)	if(is_undefined(this)) {\
										type $instance = (type){0};\
										$instance.$type = code;\
										$instance.$id = $objectCount++;\
										$instance.$magic0 = LMK_OBJ_MAGIC0;\
										$instance.$magic1 = LMK_OBJ_MAGIC1;\
										$instance.$magic2 = LMK_OBJ_MAGIC2;\
										$instance.$reserved0 = LMK_OBJ_RESV1;\
										$instance.$dropFn = null;\
										$instance.$reserved1 = LMK_OBJ_RESV2;\
										$instance.$persistent = false;\
										this = &$instance;\
									}

/**
 * Shorthand macro used to deallocate the lifetime in this specific scope. This is usually used to clean up all memory
 * used inside of a function after the function has been finished.
 */
#define $destroy_Lifetime   lmk_lifetime_deallocate($lifetime)

/**
 * Shorthand macro used to d
 */
#define $delete(object)     lmk_object_remove($lifetime);

typedef struct __lmk_TypeInfo {
	char* name;
	int length;
	uint64_t id;
}	LmkType;

typedef struct lmk_ObjectLifetime {
	/// @brief The base of our allocation tracker where this particular lifetime starts in the allocation tracker.
    int64_t start;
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
	uint8_t $magic0;
	uint8_t $magic1;
	uint16_t $magic2;
	uint16_t $reserved0;
	lmk_destructor $dropFn;
	uintptr_t $type;
	uint16_t $reserved1;
	uint16_t $refs;
	uintptr_t $id;
	uint8_t $persistent;
	uintptr_t $size;
} __attribute__((packed)) lmk_Droppable;

typedef struct __LMK_ALLOC_TABLE {
	lmk_Droppable** values;
	uint64_t capacity;
	uint64_t length;
}	LmkAllocMeta;

/**
 * @since 0.0.1
 * @brief The list of all types found at compile time and the way the Landmark runtime keeps track of the type
 * of an object at runtime.
 */
extern lmk_TypeTable* $typeTable;
extern int $objectCount;
extern LmkAllocMeta* $__allocTracker;

/**
 * @brief The static lifetime that generally means that this lives forever.
 */
extern LmkLifetime* $__static;

// For managing lifetimes.
LmkLifetime* lmk_lifetime_init();
void lmk_lifetime_deallocate(LmkLifetime* lifetime);
LmkAllocMeta* lmk_alloc_new();

// For managing the type table.
lmk_TypeTable* lmk_table_init(uint64_t capacity);
void lmk_table_set(lmk_TypeTable* table, int position, LmkType* type);
void lmk_table_deallocate(lmk_TypeTable* table);
LmkType* lmk_type_init(const char* alias, int length, int code);

// For managing memory kind of.
void* lmk_chunk_alloc(int size);
void lmk_chunk_dealloc(void* chunk);
void* lmk_object_alloc(int size, int type);
void lmk_object_dealloc(void* chunk);
uint8_t lmk_ptr_getByteAt(void* ptr, int i);
void lmk_ptr_setByteAt(mut void* ptr, int i, uint8_t value);
void* lmk_ptr_getValueAtOffset(void* ptr, int offset, int size, uint8_t unsafe);
void lmk_ptr_setValueAtOffset(void* ptr, int offset, int size, void* value, uint8_t unsafe);
int lmk_ptr_size(void* ptr);

void lmk_libc_free(void* chunk);
void* lmk_libc_malloc(uint32_t size);

uint8_t* lmk_getRawOf(void* value);
uint64_t lmk_getReference(void* value);
void* lmk_checkValidPointer(uint64_t address);


// For retrieving the type of a variable at runtime.
void lmk_runtime_panic(uint8_t* error);
uint8_t lmk_alloc_magicMatch(void* addr);

#endif // __std_lmk_runtime
