#include <lmk/const.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "alloc.h"

static inline void lmk_dumpDroppable(lmk_Droppable* found) {
	printf("Reference: %p\n", found);
	printf("Signature: %X%X%X\n", found->$magic0, found->$magic1, found->$magic2);
	printf("r0: %d\nDrop Function: %p\n", found->$reserved0, found->$dropFn);
	printf("Type: %lu\nr1: %d\n", found->$type, found->$reserved1);
	printf("References: %d\nID: %lu\n", found->$refs, found->$id);
	printf("Heap: %s\nSize: %lu\n", found->$persistent ? "true" : "false", found->$size);
}

uint8_t lmk_alloc_magicMatch(void* addr) {
	lmk_Droppable* found = (lmk_Droppable*) addr;
	return found->$magic0 == LMK_OBJ_MAGIC0 
		&& found->$magic1 == LMK_OBJ_MAGIC1 
		&& found->$magic2 == LMK_OBJ_MAGIC2;
}

void* lmk_chunk_alloc(int size) {
	// First, allocate this entire chunk of memory.
	lmk_Droppable* chunk = calloc(size + sizeof(lmk_Droppable), 1);
	chunk->$size = size;
	chunk->$id = $objectCount++;
	chunk->$refs = 0;
	chunk->$dropFn = null;
	chunk->$magic0 = LMK_OBJ_MAGIC0;
	chunk->$magic1 = LMK_OBJ_MAGIC1;
	chunk->$magic2 = LMK_OBJ_MAGIC2;
	chunk->$reserved0 = LMK_OBJ_RESV1;
	chunk->$reserved1 = LMK_OBJ_RESV2; 
	chunk->$persistent = true; // This is persistent.

	// Calculate offset
	void* offset = (void*)((uintptr_t)chunk + sizeof(lmk_Droppable));

	// We add this offset to the alloc tracker.
	lmk_alloc_push(chunk);

	// Return what comes after that one.
	return offset;
}

void lmk_chunk_dealloc(void* chunk) {
	// First, remove this from the pool of saved memory. 
	uint8_t removed = lmk_alloc_remove(chunk - sizeof(lmk_Droppable));

	//? Second, if this was removed...
	if(removed) {
		// Get the full reference.
		lmk_Droppable* full = chunk - sizeof(lmk_Droppable);

		//? If this still has more references on the tow...
		if(full->$refs > 0) {
			lmk_runtime_panic((uint8_t*)"Attempted to deallocate a chunk of memory before it was completely dereferenced");
			return; 
		}

		//? If this has a drop function...
		if(is_not_undefined(full->$dropFn)) {
			full->$dropFn(chunk);
		}

		//? Deallocate this.
		free(full); // Deallocate the entire reference.
	}
}

void* lmk_object_alloc(int size, int type) {
	lmk_Droppable* chunk = calloc(1, size);
	chunk->$size = size;
	chunk->$id = $objectCount++;
	chunk->$refs = 0;
	chunk->$type = type;
	chunk->$dropFn = null;
	chunk->$magic0 = LMK_OBJ_MAGIC0;
	chunk->$magic1 = LMK_OBJ_MAGIC1;
	chunk->$magic2 = LMK_OBJ_MAGIC2;
	chunk->$reserved0 = LMK_OBJ_RESV1;
	chunk->$reserved1 = LMK_OBJ_RESV2; 
	chunk->$persistent = true; // This is persistent.

	// We add this offset to the alloc tracker.
	lmk_alloc_push(chunk);

	// Return what comes after that one.
	return (void*)chunk;
}

void lmk_object_dealloc(void* object) {
	// First, remove this from the pool of saved memory. 
	uint8_t removed = lmk_alloc_remove(object);

	//? Second, if this was removed...
	if(removed) {
		// Get the full reference.
		lmk_Droppable* full = (lmk_Droppable*)object;

		//? If this still has more references on the tow...
		if(full->$refs > 0) {
			lmk_runtime_panic((uint8_t*)"Attempted to deallocate a chunk of memory before it was completely dereferenced");
			return; 
		}

		//? If this has a drop function...
		if(is_not_undefined(full->$dropFn)) {
			full->$dropFn(object);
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

void* lmk_ptr_getValueAtOffset(void* ptr, int offset, int size, uint8_t unsafe) {
	lmk_Droppable* found = (void*)((uintptr_t)ptr - sizeof(lmk_Droppable));

	// If this is unsafe...
	if(unsafe) {} // We might want to keep watch or something.

	//? If this was not allocated by the Landmark runtime...
	else if(!lmk_alloc_magicMatch(found)) {
		// First, we look for the right offset.
		char buffer[512];
		lmk_dumpDroppable(found);		
		snprintf(buffer, 512, "Cause: %p\nAttempted to read from a pointer that was not allocated with the Landmark runtime. Unable to get any vaue from this offset.", ptr);
		lmk_runtime_panic((uint8_t*)buffer);
	}

	//? If this goes nowhere...
	if(offset == 0) {
		return ptr;
	}

	// Calculate the address.
	void* address = ptr + (offset * size);

	// Return the address.
	return address;
}

void lmk_ptr_setValueAtOffset(void* ptr, int offset, int size, void* value, uint8_t unsafe) {
	// First, we look for the right offset.
	lmk_Droppable* found = ptr - sizeof(lmk_Droppable);

	//? we should probably do something here.
	if(unsafe) {}

	//? If this was not allocated by the Landmark runtime...
	else if(!lmk_alloc_magicMatch(found)) {
		char buffer[512];
		lmk_dumpDroppable(found);		
		snprintf(buffer, 512, "Cause: %p\nAttempted to write to a pointer that was not allocated with the Landmark runtime. Cannot set value at offset.", ptr);
		lmk_runtime_panic((uint8_t*)buffer);
	}

	// This is fair.
	void* address = ptr + (offset * size);

	// Copy into the address
	memcpy(address, value, size);
}

void* lmk_ptr_readPointer(void* ptr, int offset) {
	// Get it as a pointer to a pointer.
	void** value = ptr;

	// Get and return this.
	return value[offset];
}

void lmk_ptr_writePointer(void* ptr, int offset, void* new) {
	// Get it as a pointer to a pointer.
	void** value = ptr;

	// Get and return this.
	value[offset] = new;
}

// We just do this.
int lmk_ptr_size(void* ptr) {
	// First, we look for the right offset.
	lmk_Droppable* found = ptr - sizeof(lmk_Droppable);

	//? If this was not allocated by the Landmark runtime...
	if(!lmk_alloc_magicMatch(found)) {
		char buffer[512];
		lmk_dumpDroppable(found);		
		snprintf(buffer, 512, "Cause: %p\nAttempted to calculate the size of a pointer that was not allocated with the Landmark runtime.", ptr);
		lmk_runtime_panic((uint8_t*)buffer);
	}

	lmk_Droppable* value = (lmk_Droppable*)ptr;
	return value->$size;
}

uint8_t* lmk_getRawOf(void* ptr) {
	if(is_undefined(lmk_alloc_get(ptr))) {
		return 0;
	}

	return (uint8_t*)ptr;
}

uint64_t lmk_getReference(void* value) {
	//? If we could not find this reference...
	if(is_undefined(lmk_alloc_get(value))) {
		return 0;
	}

	// Increase the number of references by 1.
	((lmk_Droppable*)value)->$refs++;

	// Return this address.
	return (uint64_t)value;
}

void* lmk_checkValidPointer(uint64_t address) {
	if(lmk_alloc_get((void*)address)) {
		return (void*)address;
	}

	return null;
}

void lmk_upRefs(uintptr_t ptr) {
	lmk_Droppable* found = (lmk_Droppable*) (ptr - sizeof(lmk_Droppable));

	//? If this does not have the right magic number...
	if(!lmk_alloc_magicMatch(found)) {
		lmk_runtime_panic((uint8_t*) "Attempted to up the count of references for a chunk of memory outside of the Landmark runtime.");
	}

	//? If this had no more references...
	found->$refs++; // Increase the number of references.
}

void lmk_downRefs(uintptr_t ptr) {
	lmk_Droppable* found = (lmk_Droppable*) (ptr - sizeof(lmk_Droppable));

	//? If this does not have the right magic number...
	if(!lmk_alloc_magicMatch(found)) {
		lmk_runtime_panic((uint8_t*) "Attempted to down the count of references for a chunk of memory outside of the Landmark runtime.");
	}

	//? If this had no more references...
	found->$refs--; // Increase the number of references.
}

int lmk_ptrlen(uint8_t* ptr) {
	return strlen((char*) ptr);
}
