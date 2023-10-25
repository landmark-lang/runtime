#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static int objects = 0;

std_lmk_Object* lmk_obj_init(LmkValueType valueType, int type, LmkFlag flags) {
	std_lmk_Object* obj = calloc(1, sizeof(std_lmk_Object));
	obj->flags = flags;
	obj->valueType = valueType;
	obj->id = ++objects;
	obj->type = type;

	// This is fair enough.
	if(type >= typeTable->length) {
		printf("Found a type code greater than the length of our type table. Maximum expected is '%ld' but found '%d'", typeTable->length - 1, type);
		exit(1);
	}

	obj->typename = typeTable->types[type];
	obj->value.asAny = undefined;

	// Return the object because we are done.
	return obj;
}

// This is fair game.
boolean lmk_obj_equals(std_lmk_Object* first, std_lmk_Object* other) {	
	if(is_undefined(first)) {
		return false;
	}

	if(is_undefined(other)) {
		return false;
	}

	// Start from here.
	if(first->type != other->type) {
		return false;
	}

	// If this checks out.
	if(first == other) {
		return true;
	}

	// This is a nice way of knowing.
	switch(first->valueType) {
		case RuntimeValue_Function:
		case RuntimeValue_Runnable:
		case RuntimeValue_Stream:
		case RuntimeValue_Any: {
			return first->value.asAny == other->value.asAny;
		}

		case RuntimeValue_Boolean: {
			return first->value.asBoolean == other->value.asBoolean;
		}

		case RuntimeValue_Byte: {
			return first->value.asByte == other->value.asByte;
		}

		case RuntimeValue_Float: {
			return first->value.asFloat == other->value.asFloat;
		}

		case RuntimeValue_Int: {
			return first->value.asInt == other->value.asInt;
		}

		case RuntimeValue_List: {
			return lmk_list_equals(first->value.asList, other->value.asList);
		}

		case RuntimeValue_Long: {
			return first->value.asLong == other->value.asLong;
		}

		case RuntimeValue_Pointer: {
			return first->value.asPointer->address == other->value.asPointer->address;
		}

		case RuntimeValue_String: {
			return lmk_str_equals(first->value.asString, other->value.asString);
		}

		case RuntimeValue_VeryPrecise: {
			return first->value.asDouble == other->value.asDouble;
		}

		default: {
			return false;
		}
	}

	// Then you are good.
	return true;
}