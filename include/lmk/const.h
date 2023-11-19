#ifndef Lmk_Runtime_Constants
#define Lmk_Runtime_Constants

// We could JUST have done this.
#pragma once

#include <stdint.h>

#define LmkReflection lmk_destructor $dropFn;\
	std_lmk_int64 $type;\
	struct _lmk_Lifetime* $lifetime;\
	std_lmk_int64 $id;\

/**
 * @brief A Landmark-style forever loop.
 */
#define forever		while(true)

/**
 * @brief The Landmark null literal
 */
#define null 		NULL

/**
 * @brief The Landmark undefined literal.
 */
#define undefined	((void*)1)

/**
 * @brief This is used to show that an object is a Landmark object.
 */
#define new_Object(T)	lmk_object_init(lifetime, sizeof(T))

/**
 * @brief 
 */
#define new_String(str)	lmk_str_init(lifetime, str, -1)

/**
 * @brief A helper macro used to define a list for convenience.
 */
#define List(T)		std_lmk_List

/**
 * @brief The positive boolean literal.
 */
#define true		(1)

/**
 * @brief The negative boolean literal.
 */
#define false		(0)

/**
 * @brief Check if a given pointer can cause undefined behaviour.
 */
#define is_undefined(x)			(x == undefined || x == null)

/**
 * @brief Checks if a given pointer cannot cause undefined behaviour.
 */
#define is_not_undefined(x)		(x != undefined && x != null)

/**
 * @brief An integer object in Landmark.
 */
typedef int64_t		std_lmk_int64;

/**
 * @brief A boolean object in Landmark.
 */
typedef uint8_t		std_lmk_boolean;

/**
 * @brief A single byte of information.
 */
typedef uint8_t 		std_lmk_byte;

/**
 * @brief The any type in the Landmark runtime.
 */
typedef void* 			std_lmk_any;

/**
 * @brief A 128-bit integer in Landmark.
 */
typedef __int128_t 		std_lmk_long;

/**
 * @brief A 128-bit floating point number in Landmark.
 */
typedef __float128		std_lmk_very_precise;

/**
 * @brief A destructor according to Landmark specifications. This is the function used to drop all the 
 * additional objects and references bound to an object right after it goes out of scope. 
 */
typedef void(*lmk_destructor)(std_lmk_any);

// AoT declaration so nothing gets broken.
struct _lmk_List;
struct _lmk_Lifetime;
struct _lmk_Pointer;
struct _lmk_String;

/**
 * @brief This is used to check if a given flag is set for 
 */
#define lmk_flag_isSet(object, flag)	((object->flags & flag) == flag)

/**
 * @since 0.0.1
 * @brief The list of flags available for a given variable typically used to understand its runtime behavior.
 */
typedef enum {
	/// @brief This flag is set after the value of an object has been deallocated. This is used to avoid
	/// undefined behavior by checking if this is set after any function call to make sure we are on the 
	/// right track. ONLY WHENEVER NEEDED.
	RuntimeFlag_Dropped = (1 << 29),

	/// @brief This flag is used to keep track of when a variable has been locked. Something like this is
	/// typically used to check when a variable has been locked and tucked away.
	RuntimeFlag_Locked = (1 << 28),

	/// @brief This is typically used to check if a flag is nullable or not. We typically use this approach
	/// to understand if a variable can be set to null during runtime or not.
	RuntimeFlag_Nullable = (1 << 27),
}	LmkFlag;

/**
 * @since 0.0.1
 * @brief The runtime representation of a the lifetime of an object in Landmark. This is used to keep track of
 * the objects that live inside of a 
 */
typedef struct _lmk_Lifetime {
	/**
	 * @brief The current number of objects this lifetime CAN take.
	 */
	std_lmk_int64 length;
	/**
	 * @brief The number of slots that have been used by this lifetime.
	 */
	std_lmk_int64 size;

	/**
	 * @brief The object that is referenced by this particular lifetime.
	 */
	std_lmk_any* objects;
}	lmk_ObjectLifetime;

/**
 * @since 0.0.1
 * @brief The runtime representation of a List in Landmark. The base kind of a list which is internally the 
 * representation of all arrays.
 */
typedef struct _lmk_List {
	LmkReflection
	std_lmk_int64 length;
	std_lmk_int64 capacity;
	std_lmk_any* data;
}	std_lmk_List;

/**
 * @brief 
 */
typedef struct _lmk_Array {
	LmkReflection
	void* data;
	std_lmk_int64 size;
}	std_lmk_Array;

/**
 * @since 0.0.1
 * @brief The runtime representation of a Pointer in Landmark. This is used to keep track of what exactly
 * we are pointing to is, its size, address, and additional information. I guess.
 */
typedef struct _lmk_Pointer {
	LmkReflection

	std_lmk_int64 size;
	uintptr_t address;
	std_lmk_any data;
	std_lmk_int64 objectId;
}	std_lmk_Pointer;

/**
 * @since 0.0.1
 * @brief The runtime representation of a string in Landmark. This exists because at the fundamental level, 
 * we require this type during runtime.
 */
typedef struct _lmk_String {
	LmkReflection

	// This is where all of this starts.
	std_lmk_int64 length;
	std_lmk_int64 capacity;
	char* data;
}	std_lmk_string;

/**
 * @since 0.0.1
 * @brief The runtime representation of all the types inside a Landmark project.
 */
typedef struct __lmk_TypeTable {
	uint64_t length;
	uint64_t capacity;
	std_lmk_string** types;
}	lmk_TypeTable;

/**
 * @since 0.0.1
 * @brief The list of all types found at compile time and the way the Landmark runtime keeps track of the type
 * of an object at runtime.
 */
extern lmk_TypeTable* typeTable;
extern int objectCount;

// For errors and error handling.
void lmk_runtime_panic(std_lmk_string* error);

// For objects and lifetimes.
std_lmk_any lmk_object_init(lmk_ObjectLifetime* lifetime, int size);
void lmk_object_move(std_lmk_any object, lmk_ObjectLifetime* first, lmk_ObjectLifetime* second);
void lmk_object_push(lmk_ObjectLifetime* lifetime, std_lmk_any object);
void lmk_object_remove(lmk_ObjectLifetime* lifetime, std_lmk_any object);
void lmk_lifetime_deallocate(lmk_ObjectLifetime* lifetime);
void lmk_object_deallocate(lmk_ObjectLifetime* lifetime, std_lmk_any object);
lmk_ObjectLifetime* lmk_lifetime_init();
std_lmk_string* lmk_typeOf(int id);

// For arrays.
std_lmk_Array* lmk_array_init(lmk_ObjectLifetime* lifetime, std_lmk_int64 type, std_lmk_int64 size);

// For lists.
std_lmk_List* lmk_list_init(lmk_ObjectLifetime* lifetime, std_lmk_int64 type, std_lmk_int64 capacity);
void lmk_list_push(std_lmk_List* list, void* object);
std_lmk_any lmk_list_get(std_lmk_List* list, std_lmk_int64 index);

// For strings.
std_lmk_string* lmk_str_init(lmk_ObjectLifetime* lifetime, char* value, uint32_t capacity);
std_lmk_boolean lmk_str_equals(std_lmk_string* first, std_lmk_string* other);
void lmk_str_push(std_lmk_string* str, uint32_t single);
int lmk_str_get(std_lmk_string* str, std_lmk_int64 index);

// For the type table.
lmk_TypeTable* lmk_table_init(uint64_t capacity);
void lmk_table_set(lmk_TypeTable* table, int position, std_lmk_string* type);
void lmk_table_deallocate(lmk_TypeTable* table);

#endif 