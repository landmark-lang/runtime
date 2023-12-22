#include <lmk/const.h>
#include <stdlib.h>

LmkGC $__gc;

void lmk_gc_init(LmkGC* gc, void* bp) {
	gc->allocationMap = lmk_alloc_new();
	gc->paused = false;
	gc->used = 0;
	gc->timeUtilized = 0;
	gc->stackBase = bp;
	gc->start = 0;
}

void lmk_gc_destroy(LmkGC* gc) {
	LmkAllocMeta* alloc = gc->allocationMap;

	//? Let's count through this.
	for(int i = 0; i < alloc->length; i++) {
		lmk_Droppable* item = alloc->values[i];

		//? If there is 
		if(is_not_undefined(item)) {
			if(is_not_undefined(item->$dropFn)) {
				item->$dropFn(item);
			}

			// Deallocate this.
			free(item);
		}
	}
}
