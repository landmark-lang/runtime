#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

std_lmk_Array* lmk_array_init(lmk_ObjectLifetime* lifetime, std_lmk_int64 type, std_lmk_int64 size) {
	if(size < 0) {
		lmk_runtime_panic(new_String(""));
	}

	// This is fair.
	std_lmk_Array* array = new_Object(std_lmk_Array);

	// First, we push the reflection values to the top of this one.
	array->$lifetime = lifetime;
	array->$dropFn = null;
	array->$id = objectCount++;
	array->$type = type;

	// Next, we push the specialized values to this one.
	array->size = 0;
	array->data = calloc(1, size);

	//* Append this object to the lifetime and its memory to the lifetime.
	lmk_object_push(lifetime, array);
	lmk_object_push(lifetime, array->data);

	// Return the list.
	return array;
}