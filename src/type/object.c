#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

// This starts out at 0.
int objectCount = 0;

typedef struct {
	lmk_destructor $dropFn; 
	int64_t $type;
	LmkLifetime* $lifetime;
	int64_t $id;
	void* rest;
}	lmk_Droppable;

// The functions for lifetimes first.

LmkLifetime* lmk_lifetime_init() {
	LmkLifetime* lifetime = (LmkLifetime*) calloc(1, sizeof(LmkLifetime));
	lifetime->size = 0;
	lifetime->capacity = 32;
	lifetime->data = calloc(32, sizeof(void*));
	return lifetime;
}

void lmk_lifetime_deallocate(LmkLifetime* lifetime) {
	if(is_undefined(lifetime) || is_undefined(lifetime->data)) {
		return;
	}

	for(int i = 0; i < lifetime->size; i++) {
		lmk_Droppable* found =  (lmk_Droppable*) lifetime->data[i];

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
	free(lifetime->data);
	free(lifetime); // Then deallocate the lifetime.
}


// The functions for objects next.

void* lmk_object_init(LmkLifetime* lifetime, int size) {
	void* value = calloc(1, size);
	lmk_object_push(lifetime, value);
	return value;
}

void lmk_object_push(LmkLifetime* lifetime, void* object) {
	// First, check if this is in bounds.
	if(lifetime->size + 1 >= lifetime->capacity) {
		// Create the new array.
		void** new = calloc(1, (lifetime->capacity + 32) * sizeof(void*));

		// Copy this much...
		memcpy(new, lifetime->data, sizeof(void*) * (lifetime->size));

		// Deallocate the former body of entries.
		free(lifetime->data);

		// Then we remap.
		lifetime->data = new; // The new raw pointer is the new vector we just initialized.
		lifetime->capacity += 32; // Increase the number of elements therein by 32
	}

	// This is the new lifetime of this object.
	((lmk_Droppable*)object)->$lifetime = lifetime;

	// Next, push it out appropriately.
	lifetime->data[lifetime->size++] = object;
}

void lmk_object_remove(LmkLifetime* lifetime, void* object) {
	if(is_undefined(object) || is_undefined(lifetime) || is_undefined(lifetime->data)) {
		return;
	}

	for(int i = 0; i < lifetime->size; i++) {
		void* found = lifetime->data[i];

		// If this is not undefined.
		if(is_not_undefined(found) && object == found) {
			lifetime->data[i] = null; // Eliminate this one.
			((lmk_Droppable*)found)->$lifetime = null;
			break;
		}
	}
}

void lmk_object_delete(void* value) {
	lmk_Droppable* object = (lmk_Droppable*)value;
	LmkLifetime* lifetime = object->$lifetime;

	if(is_undefined(object) || is_undefined(lifetime) || is_undefined(lifetime->data)) {
		return;
	}

	for(int i = 0; i < lifetime->data; i++) {
		void* found = lifetime->data[i];

		// If this is not undefined.
		if(is_not_undefined(found) && object == found) {
			//? If this has a drop function described for it....
			if(is_not_undefined(((lmk_Droppable*)found)->$dropFn)) {
				((lmk_Droppable*)found)->$dropFn(found);
			}

			//? Deallocate the object right now.
			free(found); // Deallocate this object.
			lifetime->data[i] = null; // Eliminate this one.
			break;
		}
	}	
}
