#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

std_lmk_List* lmk_list_init(int64_t capacity) {
	// Just so we know.
	if(capacity < 0) {
		capacity = 32;
	}

	// This is fair.
	std_lmk_List* list = calloc(1, sizeof(std_lmk_List));
	list->length = 0;
	list->capacity = capacity;
	list->data = calloc(capacity, sizeof(void*));

	// Return the list.
	return list;
}

boolean lmk_list_equals(std_lmk_List* first, std_lmk_List* other) {
	if(is_undefined(first)) {
		return false;
	}

	if(is_undefined(other)) {
		return false;
	}

	// Start from here.
	if(first->length != other->length) {
		return false;
	}

	// If this checks out.
	if(first == other) {
		return true;
	}

	for(int i = 0; i < first->length; i++) {
		std_lmk_Object* obj1 = first->data[i];
		std_lmk_Object* obj2 = other->data[i];

		//! If these are equal some how...
		if(obj1 == obj2) {
			return true;
		}

		//? If these are both undefined...
		if(is_undefined(obj1) && is_undefined(obj2)) {
			continue; // Move along.
		}

		if(!lmk_obj_equals(obj1, obj2)) {
			return false;
		}
	}

	//* This is equal at this point then.
	return true;
}