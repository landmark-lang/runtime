#include <lmk/values.h>
#include <stdlib.h>
#include <string.h>

/* A shared region is sealed at construction. Its only allocation is a
 * pointer-free snapshot, so the last releasing thread can free the region
 * without visiting another loop's allocation ledger or running user code.
 * Local aliases share one arena lease. Only new leases and publication
 * slots change the count, never ordinary Landmark assignments. */
typedef struct {
  atomic_size_t owners;
  size_t size;
  unsigned char bytes[];
} Snapshot;

struct lm_Shared {
  Snapshot *snapshot;
};

/* The mutex covers both pointer selection and acquisition of a lease.
 * A bare atomic pointer load followed by retain could race the last drop.
 * No allocation, suspension or user callback runs under this mutex. */
struct lm_AtomicRef {
  uv_mutex_t mutex;
  Snapshot *current;
};

static Snapshot *snapshot(lm_Shared *handle) {
  if (!handle)
    lm_fail("Unassigned SharedRef");
  return handle->snapshot;
}

static void retain(Snapshot *s) {
  if (atomic_fetch_add_explicit(&s->owners, 1, memory_order_relaxed) == SIZE_MAX)
    abort();
}

static void release(Snapshot *s) {
  if (s && atomic_fetch_sub_explicit(&s->owners, 1, memory_order_acq_rel) == 1)
    free(s);
}

static void drop_lease(void *ptr) { release(((lm_Shared *)ptr)->snapshot); }

/* Adopt an existing count in the current destination lifetime. */
static lm_Shared *lease(Snapshot *s) {
  lm_Shared *handle = lm_new_block(sizeof(*handle));
  handle->snapshot = s;
  lmk_alloc_getChunk(handle)->deallocator = drop_lease;
  return handle;
}

lm_Shared *lm_shared_new(const void *data, size_t count, size_t width) {
  if (!width || count > (SIZE_MAX - sizeof(Snapshot)) / width ||
      (count && !data))
    lm_fail("Invalid shared snapshot");
  size_t size = count * width;
  Snapshot *s = malloc(sizeof(*s) + size);
  if (!s)
    lm_fail("Cannot allocate shared snapshot");
  atomic_init(&s->owners, 1);
  s->size = size;
  if (size)
    memcpy(s->bytes, data, size);
  return lease(s);
}

void lm_shared_read(lm_Shared *handle, void *out, size_t size) {
  Snapshot *s = snapshot(handle);
  if (s->size != size)
    lm_fail("Shared snapshot size mismatch");
  memcpy(out, s->bytes, size);
}

/* Mutable descriptors always receive loop-local backing storage. */
lmk_String lm_shared_text(lm_Shared *handle) {
  Snapshot *s = snapshot(handle);
  return lm_text((const char *)s->bytes, s->size);
}

lmk_Array lm_shared_array(lm_Shared *handle, size_t width) {
  Snapshot *s = snapshot(handle);
  if (!width || s->size % width)
    lm_fail("Shared array width mismatch");
  return lm_array(s->bytes, s->size / width, width);
}

bool lm_shared_same(lm_Shared *const *self, lm_Shared *other) {
  return snapshot(*self) == snapshot(other);
}

static void drop_slot(void *ptr) {
  lm_AtomicRef *slot = ptr;
  release(slot->current);
  uv_mutex_destroy(&slot->mutex);
}

lm_AtomicRef *lm_atomic_ref_empty(void) {
  lm_AtomicRef *slot = lm_new_block(sizeof(*slot));
  slot->current = NULL;
  if (uv_mutex_init(&slot->mutex))
    lm_fail("Cannot initialize atomic reference");
  lmk_alloc_getChunk(slot)->deallocator = drop_slot;
  return slot;
}

lm_AtomicRef *lm_atomic_ref_new(lm_Shared *initial) {
  Snapshot *s = snapshot(initial);
  lm_AtomicRef *slot = lm_atomic_ref_empty();
  retain(s);
  slot->current = s;
  return slot;
}

static lm_AtomicRef *acquire(lm_AtomicRef *const *self) {
  if (!*self)
    lm_fail("Unassigned AtomicRef");
  uv_mutex_lock(&(*self)->mutex);
  return *self;
}

bool lm_atomic_ref_ready(lm_AtomicRef *const *self) {
  lm_AtomicRef *slot = acquire(self);
  bool ready = slot->current != NULL;
  uv_mutex_unlock(&slot->mutex);
  return ready;
}

/* A fixed-size read needs no new lease. The slot owns the snapshot
 * throughout the copy, including when called on an isolated pool worker. */
void lm_atomic_ref_read(lm_AtomicRef *handle, void *out, size_t size) {
  lm_AtomicRef *slot = acquire(&handle);
  Snapshot *s = slot->current;
  if (!s || s->size != size) {
    uv_mutex_unlock(&slot->mutex);
    lm_fail("Invalid atomic reference read");
  }
  memcpy(out, s->bytes, size);
  uv_mutex_unlock(&slot->mutex);
}

lm_Shared *lm_atomic_ref_load(lm_AtomicRef *const *self) {
  lm_AtomicRef *slot = acquire(self);
  Snapshot *s = slot->current;
  if (s)
    retain(s);
  uv_mutex_unlock(&slot->mutex);
  if (!s)
    lm_fail("Empty atomic reference");
  return lease(s);
}

/* Transfer the outgoing slot count to the caller, who drops or adopts it. */
static Snapshot *replace(lm_AtomicRef *const *self, lm_Shared *value) {
  Snapshot *s = snapshot(value);
  lm_AtomicRef *slot = acquire(self);
  Snapshot *old = slot->current;
  retain(s);
  slot->current = s;
  uv_mutex_unlock(&slot->mutex);
  return old;
}

void lm_atomic_ref_store(lm_AtomicRef *const *self, lm_Shared *value) {
  release(replace(self, value));
}

lm_Shared *lm_atomic_ref_swap(lm_AtomicRef *const *self, lm_Shared *value) {
  Snapshot *old = replace(self, value);
  if (!old)
    lm_fail("Empty atomic reference");
  return lease(old);
}

bool lm_atomic_ref_compare(lm_AtomicRef *const *self, lm_Shared *expected,
                           lm_Shared *value) {
  Snapshot *before = snapshot(expected);
  Snapshot *after = snapshot(value);
  lm_AtomicRef *slot = acquire(self);
  bool same = slot->current == before;
  if (same) {
    retain(after);
    slot->current = after;
  }
  uv_mutex_unlock(&slot->mutex);
  if (same)
    release(before);
  return same;
}
