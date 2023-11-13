#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

static void std_lmk_List_drop(std_lmk_List* string) {
	// In the drop function, this is all you do.
	free(string->data);
}

std_lmk_List* lmk_list_init(lmk_ObjectLifetime* lifetime, std_lmk_int64 type, std_lmk_int64 capacity) {
	// Just so we know.
	if(capacity < 0) {
		capacity = 32;
	}

	// This is fair.
	std_lmk_List* list = new_Object(std_lmk_List);

	// First, we push the reflection values to the top of this one.
	list->$lifetime = lifetime;
	list->$dropFn = (lmk_destructor) &std_lmk_List_drop;
	list->$id = objectCount++;
	list->$type = type;

	// Next, we push the specialized values to this one.
	list->length = 0;
	list->capacity = capacity;
	list->data = calloc(capacity, sizeof(void*));

	//* Append this object to the lifetime and its memory to the lifetime.
	lmk_object_push(lifetime, list);
	lmk_object_push(lifetime, list->data);

	// Return the list.
	return list;
}

void lmk_list_push(std_lmk_List* list, void* object) {
	if(list->length + 1 >= list->capacity) {
		// Create the new array.
		void** new = calloc(1, (list->capacity + 32) * sizeof(void*));

		// Copy this much...
		memcpy(new, list->data, sizeof(void*) * (list->length));

		// Deallocate the former body of entries.
		lmk_object_remove(list->$lifetime, list->data);
		free(list->data);

		// Then we remap.
		list->data = new; // The new raw pointer is the new vector we just initialized.
		list->capacity += 32; // Increase the number of elements therein by 32

		// Push this onto the lifetime now.
		lmk_object_remove(list->$lifetime, list->data);
	}

	// Sha just push this there.
	list->data[list->length++] = object;
}

std_lmk_any lmk_list_get(std_lmk_List* list, std_lmk_int64 index) {
	if(index >= list->length) {
		// TODO: We should probably panic about some out of bounds thing.
		return 0;
	}

	// This is fair.
	return list->data[index];
}
