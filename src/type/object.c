#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

// This starts out at 0.
int objectCount = 0;

typedef struct {
	LmkReflection
	std_lmk_any rest;
}	lmk_Droppable;

std_lmk_any lmk_object_init(lmk_ObjectLifetime* lifetime, int size) {
	std_lmk_any value = calloc(1, size);
	lmk_object_push(lifetime, value);
	return value;
}

void lmk_object_move(std_lmk_any object, lmk_ObjectLifetime* lifetime, lmk_ObjectLifetime* other) {
	lmk_object_remove(lifetime, object);
	lmk_object_push(lifetime, object);
}

void lmk_object_push(lmk_ObjectLifetime* lifetime, std_lmk_any object) {
	// First, check if this is in bounds.
	if(lifetime->length + 1 >= lifetime->size) {
		// Create the new array.
		void** new = calloc(1, (lifetime->size + 32) * sizeof(void*));

		// Copy this much...
		memcpy(new, lifetime->objects, sizeof(std_lmk_any) * (lifetime->length));

		// Deallocate the former body of entries.
		free(lifetime->objects);

		// Then we remap.
		lifetime->objects = new; // The new raw pointer is the new vector we just initialized.
		lifetime->size += 32; // Increase the number of elements therein by 32
	}

	// Next, push it out appropriately.
	lifetime->objects[lifetime->length++] = object;
}

void lmk_object_remove(lmk_ObjectLifetime* lifetime, std_lmk_any object) {
	if(is_undefined(object) || is_undefined(lifetime) || is_undefined(lifetime->objects)) {
		return;
	}

	for(int i = 0; i < lifetime->length; i++) {
		std_lmk_any found = lifetime->objects[i];

		// If this is not undefined.
		if(is_not_undefined(found) && object == found) {
			lifetime->objects[i] = null; // Eliminate this one.
			break;
		}
	}
}

lmk_ObjectLifetime* lmk_lifetime_init() {
	lmk_ObjectLifetime* lifetime = (lmk_ObjectLifetime*) calloc(1, sizeof(lmk_ObjectLifetime));
	lifetime->length = 0;
	lifetime->size = 32;
	lifetime->objects = calloc(32, sizeof(std_lmk_any));
	return lifetime;
}

void lmk_lifetime_deallocate(lmk_ObjectLifetime* lifetime) {
	if(is_undefined(lifetime) || is_undefined(lifetime->objects)) {
		return;
	}

	for(int i = 0; i < lifetime->length; i++) {
		lmk_Droppable* found =  (lmk_Droppable*) lifetime->objects[i];

		// If this is not undefined.
		if(is_not_undefined(found)) {
			//* First, call the drop method of this type if it has one.
			if(is_not_undefined(found->$dropFn)) {
				found->$dropFn(found);
			}

			//* Afterwards drop it.
			free(found);
		}
	}	

	// After this, drop the entries in the lad.
	free(lifetime->objects);
	free(lifetime); // Then deallocate the lifetime.
}

void lmk_object_deallocate(lmk_ObjectLifetime* lifetime, std_lmk_any object) {
	if(is_undefined(object) || is_undefined(lifetime) || is_undefined(lifetime->objects)) {
		return;
	}

	for(int i = 0; i < lifetime->length; i++) {
		std_lmk_any found = lifetime->objects[i];

		// If this is not undefined.
		if(is_not_undefined(found) && object == found) {
			//? If this has a drop function described for it....
			if(is_not_undefined(((lmk_Droppable*)found)->$dropFn)) {
				((lmk_Droppable*)found)->$dropFn(found);
			}

			//? Deallocate the object right now.
			free(found); // Deallocate this object.
			lifetime->objects[i] = null; // Eliminate this one.
			break;
		}
	}
}
