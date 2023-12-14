#include <lmk/const.h>
#include <string.h>
#include <stdlib.h>

// This starts out at 0.
int objectCount = 0;
LmkLifetime* $__static;
LmkAllocMeta* $__allocTracker = null;

// The functions for lifetimes first.

LmkLifetime* lmk_lifetime_init() {
	//? If the alloctracker has not yet been instantiated... spawn it.
	if(is_undefined($__allocTracker)) {
		$__allocTracker = lmk_alloc_new();
	}

	LmkLifetime* lifetime = (LmkLifetime*) calloc(1, sizeof(LmkLifetime));
	lifetime->start = $__allocTracker->length;
	return lifetime;
}

void lmk_lifetime_deallocate(LmkLifetime* lifetime) {
	if(is_undefined(lifetime)) {
		return;
	}

	for(int i = lifetime->start; i < $__allocTracker->length; i++) {
		lmk_Droppable* found =  (lmk_Droppable*) $__allocTracker->values[i];

		// If this is not undefined.
		if(is_not_undefined(found)) {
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
				free(found);
			}
		}
	}

	// After this, drop the entries in the lad.
	free(lifetime); // Then deallocate the lifetime.
}
