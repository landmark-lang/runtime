#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

static void std_lmk_string_drop(std_lmk_string* string) {
	// In the drop function, this is all you do.
	free(string->data);
}

static void lmk_str_push_char(std_lmk_string* str, char c) {
	if(str->length + 1 >= str->capacity) {
		// Create the new array.
		char* new = calloc(1, (str->capacity + 32) * sizeof(char));

		// Copy this much...
		memcpy(new, str->data, sizeof(char) * (str->length));

		// Deallocate the former body of entries.
		lmk_object_remove(str->$lifetime, str->data);
		free(str->data);

		// Then we remap.
		str->data = new; // The new raw pointer is the new vector we just initialized.
		str->capacity += 32; // Increase the number of elements therein by 32

		// Push this onto the lifetime now.
		lmk_object_remove(str->$lifetime, str->data);
	}

	// This is a fair way to do things.
	str->data[str->length++] = c;
}

static void lmk_str_push_utf8_2(std_lmk_string* this, uint32_t item) {
	// Get the lower 6 bits of item.
	uint8_t lead = (uint8_t)((item >> 6) | 0xc0);
	uint8_t trail = (uint8_t)((item & 0x3f) | 0x80);

	lmk_str_push_char(this, lead);
	lmk_str_push_char(this, trail);
}

static void lmk_str_push_utf8_3(std_lmk_string* this, uint32_t item) {
	uint8_t lead 	= (item >> 12) | 0xe0;
	uint8_t trail1 	= ((item >> 6) & 0x3f) | 0x80;
	uint8_t trail2 	= (item & 0x3f) | 0x80;

	lmk_str_push_char(this, lead);
	lmk_str_push_char(this, trail1);
	lmk_str_push_char(this, trail2);
}

static void lmk_str_push_utf8_4(std_lmk_string* this, uint32_t item) {
	uint8_t lead 	= (item  >> 18) | 0xf0;
	uint8_t trail1 	= ((item >> 12) & 0x3f) | 0x80;
	uint8_t trail2 	= ((item >> 6) & 0x3f) | 0x80;
	uint8_t trail3 	= (item & 0x3f) | 0x80;

	lmk_str_push_char(this, lead);
	lmk_str_push_char(this, trail1);
	lmk_str_push_char(this, trail2);
	lmk_str_push_char(this, trail3);
}

std_lmk_string* lmk_str_init(lmk_ObjectLifetime* lifetime, std_lmk_int64 type, char* value, uint32_t capacity) {
	std_lmk_string* str = new_Object(std_lmk_string);

	// First, we push the reflection values to the top of this one.
	str->$lifetime = lifetime;
	str->$id = objectCount++;
	str->$type = type;
	str->$dropFn = (lmk_destructor)&std_lmk_string_drop;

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
		str->capacity = capacity < 1 ? 32 : capacity;
		str->length = 0;
		str->data = calloc(capacity, sizeof(char));
	}

	// Return the end result.
	return str;
}

std_lmk_boolean lmk_str_equals(std_lmk_string* first, std_lmk_string* other) {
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

void lmk_str_push(std_lmk_string* str, uint32_t single) {
	// Sha just push this there.
	// If this is a 4 byte case.
	if(single > 65535 && single < 1114112) {
		lmk_str_push_utf8_4(str, single);
	}

	else if(single > 2047 && single < 65536) {
		lmk_str_push_utf8_3(str, single);
	}

	else if(single > 127) {
		lmk_str_push_utf8_2(str, single);
	}

	// Just push this as a normal character
	else {
		lmk_str_push_char(str, (char)single);
	}
}

int lmk_str_get(std_lmk_string* str, std_lmk_int64 index) {
	if(index >= str->length) {
		// TODO: We should probably panic about some out of bounds thing.
		return 0;
	}

	// This is fair.
	return str->data[index];
}