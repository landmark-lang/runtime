#include <assert.h>
#include <lmk/values.h>

static void suspended(void *arg, void *result) {
  lm_yield();
  *(int64_t *)result = *(int64_t *)arg + 1;
}

/* No per-object retain is needed for a cycle within the same arena.
 * A field borrow and a task can each keep its containing arena alive. */
void lmk_main(lmk_Environment *env) {
  (void)env;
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
