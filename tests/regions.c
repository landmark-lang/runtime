#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <lmk/values.h>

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
    assert(!lmk_alloc_resolve_storage(data + size));
    lmk_lifetime_dealloc(owner);
    assert(!lmk_alloc_resolve_storage((void *)address));
  }
}

/* No per-object retain is needed for a cycle within the same arena.
 * A field borrow and a task can each keep its containing arena alive. */
void lmk_main(lmk_Environment *env) {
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
