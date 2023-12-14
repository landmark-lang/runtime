#include <stdlib.h>
#include <string.h>

#include "alloc.h"

LmkAllocMeta* lmk_alloc_new() {
	LmkAllocMeta* meta = calloc(1, sizeof(LmkAllocMeta));
	meta->capacity = 1024;
	meta->length = 0;
	meta->values = calloc(1024, sizeof(uintptr_t));
	return meta;
}

uintptr_t lmk_alloc_get(uintptr_t addr) {
	if(!addr) {
		return 0;
	}

	//? If this was not allocated by the Landmark runtime or has been corrupted...
	if(((lmk_Droppable*)addr)->$magic != LMK_OBJ_MAGIC) {
		return 0; // We cannot remote it.
	}

	//? We check each address and try to match it with anything we have found.
	for(int i = 0; i < $__allocTracker->length; i++) {
		uintptr_t value = *($__allocTracker->values + (i * sizeof(uintptr_t)));

		if(value == addr) {
			return value;
		}
	}

	return 0;
}

void lmk_alloc_push(uintptr_t addr) {
	if($__allocTracker->length + 1 >= $__allocTracker->capacity) {
		// Create the new array.
		uintptr_t* new = calloc($__allocTracker->capacity + 32,  sizeof(char));

		// Copy this much...
		memcpy(new, $__allocTracker->values, sizeof(char) * $__allocTracker->length);

		// Then we remap.
		$__allocTracker->values = new; // The new raw pointer is the new vector we just initialized.
		$__allocTracker->capacity += 32; // Increase the number of elements therein by 32
	}

	// Set this right.
	*($__allocTracker->values + ($__allocTracker->length++ * sizeof(uintptr_t))) = addr;
}

uint8_t lmk_alloc_remove(uintptr_t addr) {
	if(!addr) {
		return false;
	}

	//? If this was not allocated by the Landmark runtime or has been corrupted...
	if(((lmk_Droppable*)addr)->$magic != LMK_OBJ_MAGIC) {
		return false; // We cannot remote it.
	}

	//? We check each address that we have saved.
	for(int i = 0; i < $__allocTracker->length; i++) {
		uintptr_t value = *($__allocTracker->values + (i * sizeof(uintptr_t)));

		if(value == addr) {
			// Use pointer arithmetic to clear this out.
			*($__allocTracker->values + (i * sizeof(uintptr_t))) = 0;
			return true;
		}
	}

	// This failed anyways.
	return false;
}
