#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "alloc.h"

LmkAllocMeta* lmk_alloc_new() {
	LmkAllocMeta* meta = calloc(1, sizeof(LmkAllocMeta));
	meta->capacity = 32;
	meta->length = 0;
	meta->values = calloc(32, sizeof(lmk_Droppable*));
	return meta;
}

void* lmk_alloc_get(void* addr) {
	if(!addr) {
		return 0;
	}

	//? If this was not allocated by the Landmark runtime or has been corrupted...
	if(!lmk_alloc_magicMatch(addr)) {
		return 0; // We cannot remote it.
	}

	// Get the allocation tracker.
	LmkAllocMeta* $__allocTracker = $__gc.allocationMap;

	//? We check each address and try to match it with anything we have found.
	for(int i = 0; i < $__allocTracker->length; i++) {
		void* value = $__allocTracker->values[i];

		if(value == addr) {
			return value;
		}
	}

	return 0;
}

void lmk_alloc_push(void* addr) {	
	//? If this was not allocated by the Landmark runtime.
	if(!lmk_alloc_magicMatch(addr)) {
		char buffer[512];
		snprintf(buffer, 512, "Cause: %p\nAttempted to push a block of memory that was not allocated by the Landmark runtime to the Landmark runtime.", (void*)addr);
		lmk_runtime_panic((uint8_t*)buffer);
	}

	// Get the allocation tracker.
	LmkAllocMeta* $__allocTracker = $__gc.allocationMap;

	// This is fair enough.
	if($__allocTracker->length >= $__allocTracker->capacity) {
		// Create the new array.
		$__allocTracker->capacity += 32; // Increase the number of elements therein by 32
		lmk_Droppable** new = calloc($__allocTracker->capacity, sizeof(lmk_Droppable*));

		// Copy this much...
		memcpy(new, $__allocTracker->values, sizeof(lmk_Droppable*) * $__allocTracker->length);

		// Then we remap.
		$__allocTracker->values = new; // The new raw pointer is the new vector we just initialized.
	}

	// Set this right.
	$__allocTracker->values[$__allocTracker->length++] = addr;
}

uint8_t lmk_alloc_remove(void* addr) {
	if(is_undefined(addr)) {
		return false;
	}

	//? If this was not allocated by the Landmark runtime or has been corrupted...
	if(!lmk_alloc_magicMatch(addr)) {
		return false; // We cannot remote it.
	}

	// Get the allocation tracker.
	LmkAllocMeta* $__allocTracker = $__gc.allocationMap;

	//? We check each address that we have saved.
	for(int i = 0; i < $__allocTracker->length; i++) {
		lmk_Droppable* value = $__allocTracker->values[i];

		if(value == addr) {
			// Use pointer arithmetic to clear this out.
			$__allocTracker->values[i] = null;
			return true;
		}
	}

	// This failed anyways.
	return false;
}
