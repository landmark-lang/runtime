#ifndef LMK_REGION_H
#define LMK_REGION_H
#include <lmk/const.h>

/* A frame is on a resumable C stack. The task points to its own frame,
 * never to a process-wide "current arena" that another coroutine could
 * overwrite during await. Empty frames don't allocate a local arena. */
typedef struct lm_Frame {
  struct lm_Frame *parent;
  lmk_Task *task;
  lmk_Lifetime *local, *object, *destination;
  // A by-value object can be on a caller's stack. Nested calls on the
  // receiver or an embedded field must inherit its original owner.
  const void *receiver;
  size_t extent;
} lm_Frame;

/* A ledger is private to its creating thread, even when native code passes
 * an opaque handle to a worker. Inspect identity before mutable metadata. */
void lm_wrong_lifetime_owner(void);
static inline void lm_require_owner(const lmk_Lifetime *l) {
  uv_thread_t caller = uv_thread_self();
  if (!uv_thread_equal(&caller, &l->ledgerOwner)) lm_wrong_lifetime_owner();
}

/* A traced function already knows its task. Reuse it without another
 * thread-local lookup. Both entry paths start with a zeroed frame. */
static inline void lm_frame_enter_on(lm_Frame *f, lmk_Task *task,
                                     const void *receiver, lmk_Lifetime *dest) {
  f->task = task;
  if (!task) return;
  f->parent = task->regionFrame;
  f->receiver = receiver;
  f->object = NULL;
  f->destination = dest;
  task->regionFrame = f;
}

void lm_stack_probe(void);
void lm_frame_enter(lm_Frame *, const void *receiver,
                    lmk_Lifetime *destination);
void lm_frame_exit(lm_Frame *);
lmk_Lifetime *lm_local(void);
lmk_Lifetime *lm_context(lmk_Lifetime *);
lmk_Lifetime *lm_object(void);
lmk_Lifetime *lm_destination(void);
lmk_Lifetime *lm_caller(void);
lmk_Lifetime *lm_region_of(const void *);
/* Graph operations belong to the creating thread. Pair lm_region_new with
 * lm_region_release. Raw lmk_lifetime_new objects support read-only size
 * queries and report zero graph references. Use native pin/retire for them. */
lmk_Lifetime *lm_region_new(void);
lmk_Lifetime *lm_named_region(void);
void lm_return_hold(const void *);
void lm_return_context(lmk_Lifetime *);
void lm_region_leave(lmk_Lifetime **);
void lm_region_retain(lmk_Lifetime *);
void lm_region_release(lmk_Lifetime *);
void lm_region_depend(lmk_Lifetime *owner, lmk_Lifetime *target);
void lm_region_hold(lmk_Lifetime *owner, const void *ptr);
/* Register a backing segment on the owner loop before publishing its first chunk. */
void lm_index_arena(lmk_Lifetime *, lmk_Arena *);
/* Recycle raw backing storage only after lifetime teardown. */
void *lm_take_segment(size_t capacity);
void lm_return_segment(lmk_Arena *arena);
void lm_region_grew(lmk_Lifetime *, size_t);
void lm_region_shutdown(void);
void lm_region_start(void);
int64_t lm_region_bytes(lmk_Lifetime *const *);
int64_t lm_region_capacity(lmk_Lifetime *const *);
int64_t lm_region_objects(lmk_Lifetime *const *);
int64_t lm_region_refs(lmk_Lifetime *const *);
/* Monotonic per-loop counter, including lifetimes already retired. */
int64_t lm_region_created(void);
int64_t lm_region_peak(void);
int64_t lm_region_dependencies(void);
int64_t lm_region_group_capacity(lmk_Lifetime *const *);
int64_t lm_region_count(void);
int64_t lm_region_total(void);
bool lm_region_owns(lmk_Lifetime *const *, void *);

#define LM_FRAME(receiver, dest)                                               \
  lm_Frame lm_frame __attribute__((cleanup(lm_frame_exit))) = {0};             \
  lm_frame_enter(&lm_frame, receiver, dest)
#define LM_FRAME_ON(task, receiver, dest)                                      \
  lm_Frame lm_frame __attribute__((cleanup(lm_frame_exit))) = {0};             \
  lm_frame_enter_on(&lm_frame, task, receiver, dest)
#define LM_LIFETIME(name)                                                      \
  lmk_Lifetime *name __attribute__((cleanup(lm_region_leave))) =               \
      lm_named_region()
static inline void *lm_new_block(size_t size) {
  return lmk_chunk_alloc(lm_destination(), size, 0);
}
#endif
