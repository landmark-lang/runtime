#ifndef __std__runtime__lmk__alloc
#define __std__runtime__lmk__alloc

#include <lmk/const.h>

uintptr_t lmk_alloc_get(uintptr_t addr);
void lmk_alloc_push(uintptr_t addr);
uint8_t lmk_alloc_remove(uintptr_t addr);

#endif // __std__runtime__lmk__alloc