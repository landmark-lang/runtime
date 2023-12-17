#include <lmk/const.h>
#include <stdlib.h>
#include <string.h>

#include "alloc.h"

void* lmk_chunk_alloc(int size) {
	// First, allocate this entire chunk of memory.
	lmk_Droppable* chunk = calloc(1, size + sizeof(lmk_Droppable));
	chunk->$size = size;
	chunk->$id = $objectCount++;
	chunk->$refs = 0;
	chunk->$magic0 = LMK_OBJ_MAGIC0;
	chunk->$magic1 = LMK_OBJ_MAGIC1;
	chunk->$magic2 = LMK_OBJ_MAGIC2;
	chunk->$reserved0 = LMK_OBJ_RESV1;
	chunk->$reserved1 = LMK_OBJ_RESV2; 
	chunk->$persistent = true; // This is persistent.

	// Calculate offset
	void* offset = ((void*) ((uintptr_t)chunk + sizeof(lmk_Droppable)));

	// We add this offset to the alloc tracker.
	lmk_alloc_push((uintptr_t)chunk);

	// Return what comes after that one.
	return offset;
}

void lmk_chunk_dealloc(void* chunk) {
	// First, remove this from the pool of saved memory. 
	uint8_t removed = lmk_alloc_remove((uintptr_t)chunk);

	//? Second, if this was removed...
	if(removed) {
		void* full = (chunk - sizeof(lmk_Droppable));

		//? If this has a drop function...
		if(is_not_undefined(((lmk_Droppable*)chunk)->$dropFn)) {
			//? If this still has more references on the tow...
			if(((lmk_Droppable*)chunk)->$refs > 0) {
				lmk_runtime_panic((uint8_t*)"Attempted to deallocate a chunk of memory before it was completely dereferenced");
				return; 
			}

			((lmk_Droppable*)chunk)->$dropFn(chunk);
		}

		//? Deallocate this.
		free(full); // Deallocate the entire reference.
	}
}

uint8_t lmk_ptr_getByteAt(void* ptr, int i) {
	// This is fine.
	uint8_t* value = (uint8_t*)ptr;

	// Return this and some stop-gap.
	return *(value + i);
}

void lmk_ptr_setByteAt(mut void* ptr, int i, uint8_t value) {
	uint8_t* used = (uint8_t*)ptr;

	// Take this out as is.
	*(used + i) = value;
}

void* lmk_ptr_getValueAtOffset(void* ptr, int offset, int size) {
	// Calculate the address.
	uintptr_t address = (uintptr_t)ptr + (offset * size);

	// Return the address.
	return (void*)address;
}

void lmk_ptr_setValueAtOffset(void* ptr, int offset, int size, void* value) {
	uintptr_t address = (uintptr_t)ptr + (offset * size);

	// Return the address.
	memcpy((void*)address, ptr, size);
}

// We just do this.
int lmk_ptr_size(void* ptr) {
	uintptr_t address = (uintptr_t)ptr;

	if(!lmk_alloc_get(address)) {
		return 0;
	}

	lmk_Droppable* value = (lmk_Droppable*)ptr;
	return value->$size;
}

uint8_t* lmk_getRawOf(void* ptr) {
	uintptr_t address = (uintptr_t)ptr;

	if(!lmk_alloc_get(address)) {
		return 0;
	}

	return (uint8_t*)ptr;
}

uint64_t lmk_getReference(void* value) {
	uintptr_t address = (uintptr_t)value;

	//? If we could not find this reference...
	if(!lmk_alloc_get(address)) {
		return 0;
	}

	// Increase the number of references by 1.
	((lmk_Droppable*)value)->$refs++;

	// Return this address.
	return (uint64_t)address;
}

void* lmk_checkValidPointer(uint64_t address) {
	if(lmk_alloc_get(address)) {
		return (void*)address;
	}

	return null;
}
