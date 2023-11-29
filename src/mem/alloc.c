#include <lmk/const.h>
#include <stdlib.h>

#include "alloc.h"

LmkAllocMeta* $__allocTracker = null;

void* lmk_chunk_alloc(int size) {
	if(is_undefined($__allocTracker)) {
		$__allocTracker = lmk_alloc_new();
	}

	// First, allocate this entire chunk of memory.
	lmk_Droppable* chunk = calloc(1, size + sizeof(lmk_Droppable));
	chunk->$size = size;
	chunk->$id = objectCount++;

	// Calculate offset
	void* offset = ((void*) ((uintptr_t)chunk + sizeof(lmk_Droppable)));

	// We add this offset to the alloc tracker.
	lmk_alloc_push((uintptr_t)offset);

	// Return what comes after that one.
	return offset;
}

void lmk_chunk_dealloc(void* chunk) {
	// TFirst, remove this from the pool of saved memory. 
	uint8_t removed = lmk_alloc_remove((uintptr_t)chunk);

	//? Second, if this was removed...
	if(removed) {
		void* full = (chunk - sizeof(lmk_Droppable));
		free(full);
	}
}

uint8_t lmk_ptr_getByteAt(uint8_t* ptr, int i) {
	
}

void lmk_ptr_setByteAt(mut uint8_t* ptr, int i, uint8_t value) {

}

// We just do this.
int lmk_ptr_size(uint8_t* ptr) {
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
	
	if(!lmk_alloc_get(address)) {
		return 0;
	}

	return (uint64_t)address;
}

void* lmk_checkValidPointer(uint64_t address) {
	if(lmk_alloc_get(address)) {
		return (void*)address;
	}

	return null;
}
