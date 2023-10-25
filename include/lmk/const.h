#ifndef Lmk_Runtime_Constants
#define Lmk_Runtime_Constants

// We could JUST have done this.
#pragma once

#include <stdint.h>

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
#define ObjectOf(T)	std_lmk_Object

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
 * @brief A boolean object in Landmark.
 */
typedef uint8_t		boolean;

/**
 * @brief A single byte of information.
 */
typedef uint8_t 		byte;

/**
 * @brief A 128-bit integer in Landmark.
 */
typedef __int128_t  LmkLong;

/**
 * @brief A 128-bit floating point number in Landmark.
 */
typedef __float128 LmkVeryPrecise;

// AoT declaration so nothing gets broken.
struct _lmk_Object;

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

typedef enum {
	RuntimeValue_Any = 1024,
	RuntimeValue_Int,
	RuntimeValue_Byte,
	RuntimeValue_Boolean,
	RuntimeValue_Float,
	RuntimeValue_Long,
	RuntimeValue_VeryLong,
	RuntimeValue_VeryPrecise,
	RuntimeValue_Pointer,
	RuntimeValue_String,
	RuntimeValue_List,
	RuntimeValue_Runnable,
	RuntimeValue_Stream,
	RuntimeValue_Function,
	RuntimeValue_Void,
}	LmkValueType;

/**
 * @since 0.0.1
 * @brief The runtime representation of a List in Landmark. The base kind of a list which is internally the 
 * representation of all arrays.
 */
typedef struct _lmk_List {
	uint64_t length;
	uint64_t capacity;
	struct _lmk_Object** data;
}	std_lmk_List;

/**
 * @since 0.0.1
 * @brief The runtime representation of a Pointer in Landmark. This is used to keep track of what exactly
 * we are pointing to is, its size, address, and additional information. I guess.
 */
typedef struct _lmk_Pointer {
	uint64_t size;
	uintptr_t address;
	void* data;
}	std_lmk_Pointer;

/**
 * @since 0.0.1
 * @brief The runtime representation of a string in Landmark. This exists because at the fundamental level, 
 * we require this type during runtime.
 */
typedef struct {
	uint64_t length;
	uint64_t capacity;
	char* data;
}	std_lmk_String;

/**
 * @since 0.0.1
 * @brief The runtime representation of an object in Landmark. This exists because every function and value,
 * in the Landmark runtime is kind of an instance of this type. Even when it returns void, we still use this
 * type. The reason for that is accountability and logical implementation of all the high-level concepts
 * Landmark features.
 */
typedef struct _lmk_Object {
	/**
	 * @brief The typeCode of this object. This is typically used to understand what exactly this object is.
	 */
	uint64_t type;

	/**
	 * @brief The ID of this object. This is useful for equality out of the box equality checking as it is the
	 * only way we know how to.
	 */
	uint64_t id;

	/**
	 * @brief The ID of the type of this object. Used for basic runtime reflection.
	 */
	std_lmk_String* typename;

	/**
	 * @brief The flags of this object.
	 */
	LmkFlag flags;

	/**
	 * @brief The type of this object's value. Used for unwrapping.
	 */
	LmkValueType valueType;

	/**
	 * @brief The value of this object at runtime. This is used as a useful way of knowing what exactly the
	 * object is during runtime in order to better understand the specifics of each object.
	 */
	union lmk_object_ObjectValue {
		void* asAny;
		int64_t asInt;
		byte asByte;
		boolean asBoolean;
		double asFloat;
		LmkLong asLong;
		LmkVeryPrecise asDouble;
		std_lmk_Pointer* asPointer;
		std_lmk_String* asString;
		std_lmk_List* asList;
	}	value;
}	std_lmk_Object;

typedef struct __lmk_TypeTable {
	uint64_t length;
	uint64_t capacity;
	std_lmk_String** types;
}	lmk_TypeTable;

/**
 * @since 0.0.1
 * @brief The list of all types found at compile time and the way the Landmark runtime keeps track of the type
 * of an object at runtime.
 */
extern lmk_TypeTable* typeTable;

// For lists.
std_lmk_List* lmk_list_init(int64_t capacity);
boolean lmk_list_equals(std_lmk_List* first, std_lmk_List* other);

// For strings.
std_lmk_String* lmk_str_init(char* value, uint32_t capacity);
boolean lmk_str_equals(std_lmk_String* first, std_lmk_String* other);

// For Objects
std_lmk_Object* lmk_obj_init(LmkValueType LmkValueType, int type, LmkFlag flags);
boolean lmk_obj_equals(std_lmk_Object* first, std_lmk_Object* other);

// For the type table.
lmk_TypeTable* lmk_table_init(uint64_t capacity);
void lmk_table_push(lmk_TypeTable* table, std_lmk_String* type);

#endif 