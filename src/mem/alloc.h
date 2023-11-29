#ifndef __std__runtime__lmk__alloc
#define __std__runtime__lmk__alloc

#include <lmk/const.h>

extern LmkAllocMeta* $__allocTracker;

typedef struct __LMK_ALLOC_TABLE {
	lmk_destructor $dropFn; 
	int64_t $type;
	LmkLifetime* $lifetime;
	int64_t $id;
	int64_t $size;

	// Now for the allocation meta data.
	uintptr_t* values;
	uint64_t capacity;
	uint64_t length;
}	LmkAllocMeta;

LmkAllocMeta* lmk_alloc_new();
uintptr_t lmk_alloc_get(uintptr_t addr);
void lmk_alloc_push(uintptr_t addr);
uint8_t lmk_alloc_remove(uintptr_t addr);

#endif // __std__runtime__lmk__alloc