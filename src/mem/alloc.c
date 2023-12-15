#include <lmk/const.h>
#include <stdlib.h>

#include "alloc.h"

void* lmk_chunk_alloc(int size) {
	if(is_undefined($__allocTracker)) {
		$__allocTracker = lmk_alloc_new();
	}

	// First, allocate this entire chunk of memory.
	lmk_Droppable* chunk = calloc(1, size + sizeof(lmk_Droppable));
	chunk->$size = size;
	chunk->$id = $objectCount++;
	chunk->$refs = 0;
	chunk->$magic = LMK_OBJ_MAGIC;
	chunk->$reserved0 = LMK_OBJ_RESV1;
	chunk->$reserved1 = LMK_OBJ_RESV2; 

	// Calculate offset
	void* offset = ((void*) ((uintptr_t)chunk + sizeof(lmk_Droppable)));

	// We add this offset to the alloc tracker.
	lmk_alloc_push((uintptr_t)offset);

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
				lmk_runtime_panic("Attempted to deallocate a chunk of memory before it was completely dereferenced");
				return; 
			}

			((lmk_Droppable*)chunk)->$dropFn(chunk);
		}

		//? Deallocate this.
		free(full); // Deallocate the entire reference.
	}
}

uint8_t lmk_ptr_getByteAt(void* ptr, int i) {
	
}

void lmk_ptr_setByteAt(mut void* ptr, int i, uint8_t value) {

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
