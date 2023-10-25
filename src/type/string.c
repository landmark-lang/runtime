#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

std_lmk_String* lmk_str_init(char* value, uint32_t capacity) {
	std_lmk_String* str = calloc(1, sizeof(std_lmk_String));

	// If this has a value...
	if(is_not_undefined(value)) {
		size_t length = 0;

		// Get the length of this string literal.
		while(value[length++]);

		str->capacity = str->length + 32;
		str->data = calloc(str->capacity, sizeof(char));
		str->length = length;

		// Copy the contents.
		memcpy(str->data, value, length);
	}

	else {
		str->capacity = capacity;
		str->length = 0;
		str->data = calloc(capacity, sizeof(char));
	}

	// Return the end result.
	return str;
}

boolean lmk_str_equals(std_lmk_String* first, std_lmk_String* other) {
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

	// Move along.
	if(first == other) {
		return true;
	}

	// Since nothing checks out so far... move along.
	for(int i = 0; i < first->length; i++) {
		if(first->data[i] != other->data[i]) {
			return false;
		}
	}

	return true;
}