#ifndef __std__runtime__lmk__alloc
#define __std__runtime__lmk__alloc

#include <lmk/const.h>

void* lmk_alloc_get(void* addr);
void lmk_alloc_push(void* addr);
uint8_t lmk_alloc_remove(void* addr);

#endif // __std__runtime__lmk__alloc