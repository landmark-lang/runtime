#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

// This starts out at 0.
int $objectCount = 0;
LmkLifetime* $__static;
LmkAllocMeta* $__allocTracker = null;

LmkLifetime* lmk_lifetime_init() {
	LmkLifetime* lifetime = (LmkLifetime*) calloc(1, sizeof(LmkLifetime));
	lifetime->start = $__allocTracker->length;
	return lifetime;
}

void lmk_lifetime_deallocate(LmkLifetime* lifetime) {
	if(is_undefined(lifetime)) {
		return;
	}

	for(int i = lifetime->start; i < $__allocTracker->length; i++) {
		uintptr_t address = $__allocTracker->values[i];
		lmk_Droppable* found =  (lmk_Droppable*) $__allocTracker->values[i];

		// If this is not undefined.
		if(address != 0) {
			//? If this does not have the right magic number...
			if(found->$magic0 != LMK_OBJ_MAGIC0 
				&& found->$magic1 != LMK_OBJ_MAGIC1 
				&& found->$magic2 != LMK_OBJ_MAGIC2) {
				//* Remember to remove the tracking information from this one.
				$__allocTracker->values[i] = 0;
				continue;
			}

			//? If this had no more references...
			if(found->$refs > 0) {
				--(found->$refs); // Decrement the reference count.
			}

			//? If this has no more dangling references, now, you can deallocate it.
			else {
				//* First, call the drop method of this type if it has one.
				if(is_not_undefined(found->$dropFn)) {
					found->$dropFn(found);
				}

				//* Afterwards drop it.
				if(found->$persistent) {
					free(found);
				}

				//* Remember to remove the tracking information from this one.
				$__allocTracker->values[i] = 0;
			}
		}
	}

	// After this, drop the entries in the lad.
	free(lifetime); // Then deallocate the lifetime.
}
