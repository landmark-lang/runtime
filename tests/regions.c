#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <lmk/values.h>
#include <string.h>
#include <stdlib.h>

static void suspended(void *arg, void *result) {
  lm_yield();
  *(int64_t *)result = *(int64_t *)arg + 1;
}

/* The child can validate its own interior addresses but cannot discover
 * pointers from the parent's still-live arena through the thread index. */
static void check_foreign(void *parent) {
  assert(!lmk_alloc_resolve_storage(parent));
  lmk_Lifetime *local = lmk_lifetime_new(NULL);
  char *data = lmk_chunk_alloc(local, 256, 71);
  assert(lmk_alloc_resolve_storage(data + 255)->lifetime == local);
  assert(!lmk_alloc_resolve_storage(data + 256));
  lmk_lifetime_dealloc(local);
}

/* Exercise growth, out-of-order retirement and holes in the payload ledger. */
static void check_index(lmk_Thread *thread) {
  lmk_Lifetime *owners[80];
  char *data[80];
  for (int i = 0; i < 80; i++) {
    owners[i] = lmk_lifetime_new(thread);
    assert(!owners[i]->arena->data);
    char *first = lmk_chunk_alloc(owners[i], 8, 71);
    data[i] = lmk_chunk_alloc(owners[i], owners[i]->arena->capacity + 1, 71);
    lmk_chunk_dealloc(owners[i], first);
    assert(!lmk_alloc_resolve_storage(first));
  }
  uv_thread_t child;
  assert(!uv_thread_create(&child, check_foreign, data[0]));
  assert(!uv_thread_join(&child));
  for (int i = 0; i < 80; i++) {
    int j = (i * 37) % 80;
    assert(lmk_alloc_resolve_storage(data[j] + 7)->lifetime == owners[j]);
    assert(!lmk_alloc_resolve_storage(data[j] - 1));
    lmk_lifetime_dealloc(owners[j]);
  }
}

/* Retired storage must disappear from the index and expose only cleared
 * payloads when the next lifetime publishes a smaller first allocation. */
static void check_retired_blocks(lmk_Thread *thread) {
  for (int i = 0; i < 128; i++) {
    lmk_Lifetime *owner = lmk_lifetime_new(thread);
    size_t size = i % 2 ? 128 : 512;
    unsigned char *data = lmk_chunk_alloc(owner, size, 71);
    uintptr_t address = (uintptr_t)data;
    for (size_t j = 0; j < size; j++) {
      assert(data[j] == 0);
      data[j] = 0xa5;
    }
    assert(lmk_alloc_resolve_storage(data + size - 1)->lifetime == owner);
    assert(!lmk_alloc_resolve_storage(data + size));
    lmk_lifetime_dealloc(owner);
    assert(!lmk_alloc_resolve_storage((void *)address));
  }
}

/* Inspection never upgrades an arena, even after growth or while pinned. */
static void check_native(lmk_Thread *thread) {
  int64_t created = lm_region_created();
  lmk_Lifetime *l = lmk_lifetime_new(thread);
  int64_t capacity = lm_region_capacity(&l);
  void *data = lmk_chunk_alloc(l, capacity + 1, 71);
  lmk_lifetime_pin(l);
  assert(lm_region_bytes(&l) == capacity + 1 && lm_region_objects(&l) == 1);
  assert(lm_region_owns(&l, data) && lm_region_capacity(&l) > capacity);
  assert(!lm_region_refs(&l) && !l->region);
  lmk_lifetime_unpin(l);
  lmk_lifetime_dealloc(l);
  assert(lm_region_created() == created && !lm_region_count() && !lm_region_total());
}

/* A tombstone must reject its exact start and interior without hiding the
 * next allocation. Cross several segment boundaries in both directions. */
static void check_holes(void) {
  lmk_Lifetime *l = lm_region_new();
  char *items[2048];
  for (int i = 0; i < 2048; i++) items[i] = lmk_chunk_alloc(l, 19, 71);
  for (int i = 0; i < 2048; i += 2) lmk_chunk_dealloc(l, items[i]);
  for (int i = 2047; i >= 0; i--) {
    assert(!!lmk_lifetime_contains(l, items[i], false) == (i & 1));
    assert(!!lmk_alloc_resolve_storage(items[i] + 18) == (i & 1));
    assert(!lmk_lifetime_contains(l, items[i] + 1, false));
    assert(!lmk_alloc_resolve_storage(items[i] + 19));
  }
  assert(lm_region_objects(&l) == 1024);
  lm_region_release(l);
}

/* A warm lookup must survive ledger reallocations without making a
 * stale interior address, a different owner, or a deleted payload valid. */
static void check_lookup_cache(void) {
  lmk_Lifetime *l = lm_region_new(), *other = lm_region_new();
  char *p = lmk_chunk_alloc(l, 63, 71);
  assert(lmk_alloc_resolve_storage(p + 62)->lifetime == l);
  assert(!lmk_lifetime_contains(l, p + 62, false));
  assert(!lmk_lifetime_contains(other, p, true));
  for (unsigned i = 0; i < 128; ++i) lmk_chunk_alloc(l, 8, 71);
  assert(lmk_lifetime_contains(l, p + 62, true));
  lmk_chunk_dealloc(l, p);
  assert(!lmk_alloc_resolve_storage(p + 62));
  assert(!lmk_alloc_resolve_storage(p));
  lm_region_release(other);
  lm_region_release(l);
}

/* Exercise indexed edges, merging with an indexed owner and references
 * through aliases of an already merged target. */
static void check_fanout(void) {
  lmk_Lifetime *owner = lm_region_new(), *targets[96];
  for (int i = 0; i < 96; i++) {
    targets[i] = lm_region_new();
    lm_region_depend(owner, targets[i]);
  }
  for (int i = 95; i >= 0; i--) lm_region_depend(owner, targets[i]);
  assert(lm_region_dependencies() == 96);
  lm_region_depend(targets[0], targets[1]);
  lm_region_depend(targets[1], targets[0]);
  lm_region_depend(owner, targets[1]);
  assert(lm_region_dependencies() == 96);
  assert(lm_region_group_capacity(&targets[0]) == 2 * lm_region_capacity(&targets[0]));
  lm_region_depend(targets[1], owner);
  assert(lm_region_dependencies() == 94);
  lm_region_depend(owner, targets[50]);
  assert(lm_region_dependencies() == 94);
  for (int i = 0; i < 96; i++) lm_region_release(targets[i]);
  assert(lm_region_refs(&owner) == 1 && lm_region_peak() >= lm_region_total());
  lm_region_release(owner);
  assert(!lm_region_dependencies() && !lm_region_count() && !lm_region_total());
}

/* No per-object retain is needed for a cycle within the same arena.
 * A field borrow and a task can each keep its containing arena alive. */
/* Retiring either local arena must not invalidate remaining snapshot owners.
 * No cross-loop dependency is added to the ordinary arena graph. */
static void check_shared_leases(void) {
  lmk_Lifetime *publisher = lm_region_new(), *holder = lm_region_new();
  lmk_Lifetime *reader = lm_region_new();
  lm_Shared *original, *loaded;
  lm_AtomicRef *slot;
  int64_t number = 41;
  {
    LM_FRAME(NULL, publisher);
    original = lm_shared_new(&number, 1, sizeof(number));
  }
  {
    LM_FRAME(NULL, holder);
    slot = lm_atomic_ref_new(original);
  }
  lm_region_release(publisher);
  assert(lm_region_count() == 2);
  {
    LM_FRAME(NULL, reader);
    loaded = lm_atomic_ref_load(&slot);
    assert(lm_atomic_ref_compare(&slot, loaded, loaded));
  }
  lm_region_release(holder);
  assert(lm_region_count() == 1);
  number = 0;
  lm_shared_read(loaded, &number, sizeof(number));
  assert(number == 41);
  lm_region_release(reader);
  assert(!lm_region_count() && !lm_region_total());
}

void lmk_main(lmk_Environment *env) {
  // The subprocess harness verifies that both wrong teardown paths trap.
  if (env->argc == 2) {
    if (!strcmp(env->argv[1], "release-native")) lm_region_release(lmk_lifetime_new(env->thread));
    if (!strcmp(env->argv[1], "retain-native")) lm_region_retain(lmk_lifetime_new(env->thread));
    if (!strcmp(env->argv[1], "free-managed")) lmk_lifetime_dealloc(lm_region_new());
    if (!strcmp(env->argv[1], "retire-managed")) lmk_lifetime_retire(lm_region_new());
    abort();
  }
  check_shared_leases();
  check_native(env->thread);
  check_holes();
  check_lookup_cache();
  check_fanout();
  check_index(env->thread);
  check_retired_blocks(env->thread);
  lmk_Lifetime *a = lm_region_new(), *b = lm_region_new();
  int64_t *pair = lmk_chunk_alloc(b, 2 * sizeof(*pair), 71);
  pair[1] = 41;
  lm_region_hold(a, &pair[1]);
  lm_region_hold(a, pair);
  assert(lm_region_refs(&b) == 2);
  lm_region_release(b);
  assert(lm_valid(pair, sizeof(*pair)) && pair[1] == 41);
  lm_region_depend(b, a);
  assert(lm_region_refs(&a) == 1);
  size_t cap = lm_region_capacity(&a);
  lmk_chunk_alloc(a, cap + 1, 72);
  assert(lm_region_capacity(&a) > (int64_t)cap && pair[1] == 41);
  lm_region_release(a);
  assert(!lm_region_count() && !lm_region_total());
  {
    LM_FRAME(NULL, NULL);
    int64_t *value = lm_new_block(sizeof(*value));
    *value = 41;
    lm_Task *task = lm_spawn(suspended, value, sizeof(*value));
    assert(*(const int64_t *)lm_await(task, sizeof(*value)) == 42);
    assert(lm_region_count() == 1);
  }
  assert(lm_region_count() == 0);
  // Thousands of edges must fit even on a small coroutine stack. Walk
  // the full path for a back edge, then repeat with cascading releases.
  for (int cycle = 0; cycle < 2; cycle++) {
    lmk_Lifetime *root = lm_region_new(), *tail = root;
    for (int i = 0; i < 2048; i++) {
      lmk_Lifetime *next = lm_region_new();
      lm_region_depend(tail, next);
      lm_region_release(next);
      tail = next;
    }
    if (cycle)
      lm_region_depend(tail, root);
    lm_region_release(root);
    assert(!lm_region_count() && !lm_region_total());
  }
}
