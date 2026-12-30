/* Count owners of whole lifetimes. No allocation has a reference count.
 * All graph edits run on the owner loop. Native workers see only copied
 * inputs and synchronized handles held by their submitting task. */
#include <limits.h>
#include <lmk/values.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Edge {
  struct Edge *next, *bucketNext;
  lmk_Lifetime *target;
} Edge;

/* A dependency is recorded once for an entire region. If two regions
 * become mutually dependent, their owners release them as a single group.
 * This is independent of the legacy native lifetime ownership tree. */
typedef struct lm_Region {
  size_t refs;
  lmk_Lifetime *first, *last;
  Edge *edges;
  // Small groups use the linked list alone. A broad fan-out also indexes
  // singleton targets. Incoming edges let fresh owners skip cycle searches.
  Edge **buckets;
  size_t bucketCount, outgoing, incoming;
  struct lm_Region *visited, *parent;
  Edge *cursor;
  bool visiting, reaches, closing;
} Region;

static _Thread_local size_t active, reserved, peak, created, dependencies;
static void account(size_t capacity) {
  if (capacity > SIZE_MAX - reserved)
    abort();
  reserved += capacity;
  if (peak < reserved)
    peak = reserved;
}

/* Native scratch and handle lifetimes have their own pin/retire protocol.
 * Inspecting one must never enrol it in the reference-counted graph. */
void lm_wrong_lifetime_owner(void) {
  // A native thread may have no Landmark entry point or error arena.
  fputs("Lifetime belongs to another thread\n", stderr);
  abort();
}

static void check_owner(lmk_Lifetime *l) {
  if (!l) lm_fail("Unassigned Context");
  lm_require_owner(l);
}

static Region *region(lmk_Lifetime *l) {
  check_owner(l);
  if (!l->region) lm_fail("Native lifetime is not a Landmark Context");
  return l->region;
}

/* Only the loop root and lm_region_new create graph nodes. */
static void attach(lmk_Lifetime *l) {
  check_owner(l);
  if (l->region) abort();
  Region *r = calloc(1, sizeof(*r));
  if (!r) abort();
  r->refs = 1;
  r->first = r->last = l;
  l->region = r;
}

lmk_Lifetime *lm_region_new(void) {
  lmk_Lifetime *l = lmk_lifetime_new(__static->thread);
  attach(l);
  active++;
  created++;
  account(l->arena->capacity);
  return l;
}

void lm_region_grew(lmk_Lifetime *l, size_t extra) {
  if (l->region && l != __static)
    account(extra);
}
int64_t lm_region_created(void) { return (int64_t)created; }
int64_t lm_region_count(void) { return (int64_t)active; }
int64_t lm_region_total(void) { return (int64_t)reserved; }
int64_t lm_region_bytes(lmk_Lifetime *const *l) {
  check_owner(*l);
  return (*l)->size;
}
int64_t lm_region_objects(lmk_Lifetime *const *l) {
  check_owner(*l);
  return (*l)->length;
}
int64_t lm_region_refs(lmk_Lifetime *const *l) {
  check_owner(*l);
  return (*l)->region ? (int64_t)(*l)->region->refs : 0;
}
int64_t lm_region_peak(void) { return (int64_t)peak; }
int64_t lm_region_dependencies(void) { return (int64_t)dependencies; }

/* Report the indivisible group retained by one owner, excluding outgoing
 * edges. A deep graph can share targets, so summing transitive capacities
 * would overstate retention without a full deduplicating traversal. */
int64_t lm_region_group_capacity(lmk_Lifetime *const *l) {
  size_t capacity = 0;
  for (lmk_Lifetime *p = region(*l)->first; p; p = p->regionNext)
    capacity += lm_region_capacity(&p);
  return (int64_t)capacity;
}
int64_t lm_region_capacity(lmk_Lifetime *const *l) {
  check_owner(*l);
  size_t total = 0;
  for (lmk_Arena *p = (*l)->arena; p; p = p->next)
    total += p->capacity;
  return (int64_t)total;
}
bool lm_region_owns(lmk_Lifetime *const *l, void *ptr) {
  check_owner(*l);
  return ptr && lmk_lifetime_resolve_chunk(*l, ptr, true) != NULL;
}

void lm_region_retain(lmk_Lifetime *l) {
  if (!l || l == __static)
    return;
  Region *r = region(l);
  if (r->closing || r->refs == SIZE_MAX)
    lm_fail("Invalid lifetime retain");
  r->refs++;
}

/* Adding owner -> target can only close paths from target back to owner.
 * Memoize only for this insertion. Inspect explicit lifetime edges, never
 * bytes inside objects or the C stack. The graph is acyclic between groups. */
static bool path(Region *target, Region *owner, Region **seen) {
  // Use intrusive traversal state, not the coroutine stack. A long
  // request chain must be just as safe to merge as a two-way cycle.
  Region *r = target;
  while (r) {
    if (!r->visiting) {
      r->visiting = true;
      r->reaches = false;
      r->visited = *seen;
      *seen = r;
      r->cursor = r->edges;
    }
    if (r->cursor) {
      Region *child = r->cursor->target->region;
      r->cursor = r->cursor->next;
      if (child == owner)
        r->reaches = true;
      else if (child->visiting)
        r->reaches |= child->reaches;
      else {
        child->parent = r;
        r = child;
      }
    } else {
      Region *parent = r->parent;
      if (parent)
        parent->reaches |= r->reaches;
      r->parent = NULL;
      r = parent;
    }
  }
  return target->reaches;
}

/* A lifetime address is stable until the edge is released. Only singleton
 * groups can use it as a canonical key. After a cycle merge, compare the
 * current group identities on the list to cover all previous aliases. */
static size_t edge_slot(Region *r, lmk_Lifetime *target) {
  uintptr_t key = (uintptr_t)target >> 6;
  return (key ^ (key >> 13)) & (r->bucketCount - 1);
}

static bool depends_on(Region *r, Region *target) {
  if (r->buckets && target->first == target->last) {
    for (Edge *e = r->buckets[edge_slot(r, target->first)]; e; e = e->bucketNext)
      if (e->target == target->first) return true;
  } else {
    for (Edge *e = r->edges; e; e = e->next)
      if (e->target->region == target) return true;
  }
  return false;
}

static void index_edge(Region *r, Edge *e) {
  size_t slot = edge_slot(r, e->target);
  e->bucketNext = r->buckets[slot];
  r->buckets[slot] = e;
}

/* Build on demand and resize geometrically. Merges invalidate the index
 * once and the next broad insertion rebuilds it from surviving edges. */
static void add_edge(Region *r, Region *target, Edge *edge) {
  edge->next = r->edges;
  r->edges = edge;
  r->outgoing++;
  target->incoming++;
  dependencies++;
  if (r->outgoing >= 16 && r->outgoing > r->bucketCount) {
    size_t size = 32;
    while (size < r->outgoing) {
      if (size > SIZE_MAX / 2) abort();
      size *= 2;
    }
    free(r->buckets);
    r->buckets = calloc(size, sizeof(*r->buckets));
    if (!r->buckets) abort();
    r->bucketCount = size;
    for (Edge *e = r->edges; e; e = e->next) index_edge(r, e);
  } else if (r->buckets) {
    index_edge(r, edge);
  }
}

static void join(Region *owner, Region *other) {
  if (owner->refs > SIZE_MAX - other->refs)
    abort();
  owner->refs += other->refs;
  owner->incoming += other->incoming;
  owner->outgoing += other->outgoing;
  free(owner->buckets);
  owner->buckets = NULL;
  owner->bucketCount = 0;
  free(other->buckets);
  owner->last->regionNext = other->first;
  owner->last = other->last;
  for (lmk_Lifetime *l = other->first; l; l = l->regionNext)
    l->region = owner;
  while (other->edges) {
    Edge *edge = other->edges;
    other->edges = edge->next;
    edge->next = owner->edges;
    owner->edges = edge;
  }
  free(other);
}

void lm_region_depend(lmk_Lifetime *owner, lmk_Lifetime *target) {
  if (!target || owner == target || target == __static)
    return;
  Region *r = region(owner), *t = region(target);
  if (r == t || r->closing)
    return;
  if (t->closing)
    lm_fail("Cannot escape a closing lifetime");
  if (depends_on(r, t)) return;
  Region *seen = NULL;
  bool cycle = r->incoming && t->edges && path(t, r, &seen);
  while (seen) {
    Region *item = seen;
    seen = item->visited;
    item->visited = NULL;
    item->visiting = false;
    if (item->reaches)
      join(r, item);
  }
  if (cycle) {
    Edge **slot = &r->edges;
    while (*slot) {
      Edge *e = *slot;
      if (e->target->region == r) {
        *slot = e->next;
        r->refs--;
        r->incoming--;
        r->outgoing--;
        dependencies--;
        free(e);
      } else
        slot = &e->next;
    }
    return;
  }
  Edge *e = malloc(sizeof(*e));
  if (!e)
    abort();
  if (t->refs == SIZE_MAX) abort();
  t->refs++;
  e->target = target;
  add_edge(r, t, e);
}

void lm_region_hold(lmk_Lifetime *owner, const void *ptr) {
  lmk_Chunk *c = lmk_alloc_resolve_storage(ptr);
  if (c)
    lm_region_depend(owner, c->lifetime);
}

/* Run box destructors in reverse allocation order while every ledger in
 * the group and every outgoing dependency is still valid. Explicit delete
 * clears valueDrop, so the same value cannot be finalized twice. */
static void finish(Region *pending) {
  // The queue is local to this invocation. A resumable destructor can
  // interleave with another task releasing an unrelated region.
  while (pending) {
    Region *r = pending;
    pending = r->visited;
    r->closing = true;
    for (lmk_Lifetime *l = r->first; l; l = l->regionNext) {
      for (lmk_Chunk *c = l->tail; c; c = c->previous) {
        if (!c->valueDrop)
          continue;
        lmk_destructor drop = c->valueDrop;
        c->valueDrop = NULL;
        c->ownedRef = false;
        drop(lmk_chunk_data(c));
      }
    }
    lmk_Lifetime *l = r->first;
    while (l) {
      lmk_Lifetime *next = l->regionNext;
      if (l != __static) {
        reserved -= lm_region_capacity(&l);
        active--;
        l->region = NULL;
        lmk_lifetime_dealloc(l);
      } else
        l->region = NULL;
      l = next;
    }
    while (r->edges) {
      Edge *e = r->edges;
      r->edges = e->next;
      Region *target = e->target->region;
      if (!target || !target->refs)
        abort();
      target->incoming--;
      dependencies--;
      if (--target->refs == 0) {
        target->closing = true;
        target->visited = pending;
        pending = target;
      }
      free(e);
    }
    free(r->buckets);
    free(r);
  }
}

void lm_region_release(lmk_Lifetime *l) {
  if (!l || l == __static)
    return;
  Region *r = region(l);
  if (!r->refs)
    abort();
  if (--r->refs == 0)
    finish(r);
}
void lm_region_leave(lmk_Lifetime **slot) {
  (*slot)->declarationFrame = NULL;
  lm_region_release(*slot);
}
void lm_region_start(void) { attach(__static); }
void lm_region_shutdown(void) {
  if (__static->region)
    finish(__static->region);
  lm_environment_lock();
  bool report = getenv("LMK_ARENA_STATS") != NULL;
  lm_environment_unlock();
  if (report)
    fprintf(stderr,
            "Landmark arenas created=%zu active=%zu reserved=%zu peak=%zu\n",
            created, active, reserved, peak);
}

static lm_Frame *current_frame(void) {
  lmk_Task *task = lmk_task_current();
  return task ? task->regionFrame : NULL;
}
lmk_Lifetime *lm_named_region(void) {
  lmk_Lifetime *l = lm_region_new();
  l->declarationFrame = current_frame();
  return l;
}

/* Returning a value allocated in the caller's own named lifetime just
 * borrows it until that block ends. A subsequent store or further return
 * performs its own barrier. This keeps loop-local request arenas bounded. */
void lm_return_context(lmk_Lifetime *target) {
  if (!target || target == __static)
    return;
  lm_Frame *f = current_frame();
  for (lm_Frame *p = f ? f->parent : NULL; p; p = p->parent)
    if (target->declarationFrame == p || p->local == target)
      return;
  lm_region_depend(lm_caller(), target);
}
void lm_return_hold(const void *ptr) {
  lmk_Chunk *c = lmk_alloc_resolve_storage(ptr);
  if (c)
    lm_return_context(c->lifetime);
}
static lmk_Lifetime *base(void) {
  lmk_Task *task = lmk_task_current();
  return task && task->localLifetime ? task->localLifetime : __static;
}
static lmk_Lifetime *local(lm_Frame *f) {
  if (!f)
    return base();
  if (!f->local)
    f->local = lm_region_new();
  return f->local;
}
static lmk_Lifetime *destination(lm_Frame *f) {
  return f && f->destination ? f->destination : local(f);
}
/* A zero field in an aggregate is not a request for implicit placement. */
lmk_Lifetime *lm_context(lmk_Lifetime *l) {
  if (!l || region(l)->closing)
    lm_fail("Unassigned or closing Context");
  return l;
}
lmk_Lifetime *lm_local(void) { return local(current_frame()); }
lmk_Lifetime *lm_destination(void) { return destination(current_frame()); }
lmk_Lifetime *lm_caller(void) {
  lm_Frame *f = current_frame();
  return f ? destination(f->parent) : base();
}
/* A live continuation's guarded mapping is disjoint from all arena
 * segments. A stack receiver still needs lexical owner resolution. */
static bool on_stack(const lm_Frame *f, const void *ptr) {
  return f && (uintptr_t)ptr - (uintptr_t)f->task->stack < f->task->stackSize;
}

/* Looking up a receiver must not create an arena in its caller merely
 * to compare a number or read a field. Resolve stack ownership only at
 * an actual placement or write barrier. A receiver nested in another
 * receiver inherits that outer object's owner, even across helper calls.
 * Walk the frame chain iteratively so deep call stacks remain bounded. */
static lmk_Lifetime *receiver_owner(lm_Frame *frame) {
  if (frame->object)
    return frame->object;
  if (!on_stack(frame, frame->receiver)) {
    lmk_Chunk *c = lmk_alloc_resolve_storage(frame->receiver);
    if (c)
      return frame->object = c->lifetime;
  }
  lm_Frame *owner = frame;
  for (lm_Frame *p = frame->parent; p; p = p->parent) {
    uintptr_t start = (uintptr_t)p->receiver;
    uintptr_t addr = (uintptr_t)owner->receiver;
    if (p->extent && addr >= start && addr - start < p->extent) {
      if (p->object)
        return frame->object = p->object;
      owner = p;
    }
  }
  return frame->object = destination(owner->parent);
}
lmk_Lifetime *lm_region_of(const void *ptr) {
  lm_Frame *frame = current_frame();
  if (!on_stack(frame, ptr)) {
    lmk_Chunk *c = lmk_alloc_resolve_storage(ptr);
    if (c)
      return c->lifetime;
  }
  uintptr_t address = (uintptr_t)ptr;
  for (lm_Frame *f = frame; f; f = f->parent) {
    uintptr_t start = (uintptr_t)f->receiver;
    if (f->extent && address >= start && address - start < f->extent)
      return receiver_owner(f);
  }
  return destination(frame);
}
lmk_Lifetime *lm_object(void) {
  lm_Frame *f = current_frame();
  if (!f || !f->receiver)
    lm_fail("__object outside a receiver method");
  return receiver_owner(f);
}
void lm_frame_enter(lm_Frame *f, const void *receiver, lmk_Lifetime *dest) {
  lm_frame_enter_on(f, lmk_task_current(), receiver, dest);
}
void lm_frame_exit(lm_Frame *f) {
  if (!f->task)
    return;
  if (f->task->regionFrame != f)
    abort();
  f->task->regionFrame = f->parent;
  if (f->task->awaitError)
    lm_region_hold(lm_destination(), f->task->awaitError);
  lm_region_release(f->local);
}
