/* One-shot subscriptions to loop phases, descriptor readiness and asynchronous
 * entropy. Every producer stays parked until libuv has released its memory. */
#include "../task/result.h"
#include <limits.h>
#include <string.h>

typedef enum { IDLE, PREPARE, CHECK, POLL } Phase;
typedef struct {
    Phase phase;
    int64_t fd, interests;
    uv_handle_t *handle;
    lmk_Task *producer;
    int status, events;
} Subscription;

/* Exactly one close callback wakes the parked producer, even when a task is
 * cancelled after dispatch and before that close callback runs. */
static void closed(uv_handle_t *handle) {
    Subscription *s = handle->data;
    lmk_runtime_enqueue(s->producer->runtime, s->producer);
}

static void unsubscribe(void *capture) {
    Subscription *s = capture;
    if (!uv_is_closing(s->handle))
        uv_close(s->handle, closed);
}

static void idle(uv_idle_t *h) { unsubscribe(h->data); }
static void prepare(uv_prepare_t *h) { unsubscribe(h->data); }
static void check(uv_check_t *h) { unsubscribe(h->data); }
static void ready(uv_poll_t *h, int status, int events) {
    Subscription *s = h->data;
    s->status = status;
    s->events = events;
    unsubscribe(s);
}

static void subscribe(void *capture, void *out) {
    Subscription *s = capture;
    s->producer = lmk_task_current();
    uv_loop_t *loop = s->producer->runtime->loop;
    /* The coroutine stack remains pinned through the final close. */
    union {
        uv_idle_t idle;
        uv_prepare_t prepare;
        uv_check_t check;
        uv_poll_t poll;
    } h;
    int status;
    switch (s->phase) {
    case IDLE:
        status = uv_idle_init(loop, &h.idle);
        break;
    case PREPARE:
        status = uv_prepare_init(loop, &h.prepare);
        break;
    case CHECK:
        status = uv_check_init(loop, &h.check);
        break;
    default:
        if (s->fd < 0 || s->fd > INT_MAX || s->interests <= 0 || s->interests > 15) {
            lm_uv_error(UV_EINVAL);
            return;
        }
        status = uv_poll_init(loop, &h.poll, (int)s->fd);
    }
    if (status) {
        lm_uv_error(status);
        return;
    }
    s->handle = (uv_handle_t *)&h;
    s->handle->data = s;
    switch (s->phase) {
    case IDLE:
        status = uv_idle_start(&h.idle, idle);
        break;
    case PREPARE:
        status = uv_prepare_start(&h.prepare, prepare);
        break;
    case CHECK:
        status = uv_check_start(&h.check, check);
        /* A check handle alone doesn't force a blocking poll to return. */
        if (!status)
            uv_async_send(&s->producer->runtime->wake);
        break;
    default:
        status = uv_poll_start(&h.poll, (int)s->interests, ready);
    }
    if (status)
        unsubscribe(s);
    lm_Task *task = s->producer->landmarkHandle;
    task->cancelWork = unsubscribe;
    lmk_task_park();
    task->cancelWork = NULL;
    if (!lm_task_should_cancel())
        lm_uv_error(status ? status : s->status);
    if (s->phase == POLL)
        *(int64_t *)out = s->events;
    else
        *(uint8_t *)out = 0;
}

static lm_Task *wait_for(Phase phase, int64_t fd, int64_t interests) {
    Subscription *s = lm_new_block(sizeof(*s));
    *s = (Subscription){.phase = phase, .fd = fd, .interests = interests};
    return lm_spawn(subscribe, s, phase == POLL ? sizeof(int64_t) : 1);
}

lm_Task *lm_loop_idle(void) { return wait_for(IDLE, 0, 0); }
lm_Task *lm_loop_prepare(void) { return wait_for(PREPARE, 0, 0); }
lm_Task *lm_loop_check(void) { return wait_for(CHECK, 0, 0); }
lm_Task *lm_loop_poll(int64_t fd, int64_t interests) { return wait_for(POLL, fd, interests); }

typedef struct {
    int64_t count;
    uv_random_t *request;
    lmk_Task *producer;
    int status;
} Entropy;

static void generated(uv_random_t *request, int status, void *bytes, size_t size) {
    (void)bytes;
    (void)size;
    Entropy *e = request->data;
    e->status = status;
    e->request = NULL;
    lmk_runtime_enqueue(e->producer->runtime, e->producer);
}

static void cancel_entropy(void *capture) {
    Entropy *e = capture;
    if (e->request)
        (void)uv_cancel((uv_req_t *)e->request);
}

/* The same size cap as randomBytes. A failed or cancelled request never
 * publishes its buffer. UV_EBUSY still requires the completion callback. */
static void entropy(void *capture, void *out) {
    Entropy *e = capture;
    if (e->count < 0 || e->count > 1048576) {
        lm_uv_error(UV_EINVAL);
        return;
    }
    lmk_Array bytes = lm_array(NULL, (size_t)e->count, 1);
    if (bytes.length) {
        uv_random_t req;
        e->request = &req;
        e->producer = lmk_task_current();
        req.data = e;
        int status = uv_random(e->producer->runtime->loop, &req, bytes.data, bytes.length, 0, generated);
        if (status) {
            lm_uv_error(status);
            return;
        }
        lm_Task *task = e->producer->landmarkHandle;
        task->cancelWork = cancel_entropy;
        lmk_task_park();
        task->cancelWork = NULL;
        if (lm_task_should_cancel())
            return;
        if (e->status) {
            lm_uv_error(e->status);
            return;
        }
    }
    *(lmk_Array *)out = bytes;
}

lm_Task *lm_entropy(int64_t count) {
    Entropy *e = lm_new_block(sizeof(*e));
    *e = (Entropy){.count = count};
    return lm_spawn(entropy, e, sizeof(lmk_Array));
}

uint64_t lm_loop_now(void) {
    uv_loop_t *loop = lmk_task_current()->runtime->loop;
    uv_update_time(loop);
    return uv_now(loop);
}

uint64_t lm_loop_idle_time(void) { return uv_metrics_idle_time(lmk_task_current()->runtime->loop); }

/* These scalar snapshots read only the executing loop. A parked task is
 * counted until its suspended frame resumes, even after its wake is queued. */
int64_t lm_loop_parked(void) { return (int64_t)lmk_task_current()->runtime->schedulerState.parked; }
int64_t lm_loop_runnable(void) { return (int64_t)lmk_runtime_task_load(lmk_task_current()->runtime); }
int64_t lm_loop_stack_bytes(void) { return (int64_t)lmk_task_current()->runtime->schedulerState.stackBytes; }
int64_t lm_loop_cached_stacks(void) { return (int64_t)lmk_task_current()->runtime->idleCoroutineCount; }
uint64_t lm_loop_time_slices(void) { return lmk_task_current()->runtime->schedulerState.timeSlices; }

static void visit(uv_handle_t *h, void *arg) {
    if (!uv_is_closing(h) && uv_is_active(h))
        ++*(int64_t *)arg;
}

int64_t lm_loop_handles(void) {
    int64_t count = 0;
    uv_walk(lmk_task_current()->runtime->loop, visit, &count);
    return count;
}

/* Both walks execute on the owning loop without yielding. A value snapshot
 * lets callers inspect a loop without retaining any native handle pointers. */
static void collect_type(uv_handle_t *handle, void *arg) {
    if (uv_is_closing(handle) || !uv_is_active(handle))
        return;
    lmk_String **next = arg;
    const char *name = uv_handle_type_name(uv_handle_get_type(handle));
    if (!name)
        name = "unknown";
    *(*next)++ = lm_text(name, strlen(name));
}

lmk_Array lm_loop_types(void) {
    lmk_Array types = lm_array(NULL, (size_t)lm_loop_handles(), sizeof(lmk_String));
    lmk_String *next = (lmk_String *)types.data;
    uv_walk(lmk_task_current()->runtime->loop, collect_type, &next);
    return types;
}

int64_t lm_loop_timeout(void) {
    uv_loop_t *loop = lmk_task_current()->runtime->loop;
    uv_update_time(loop);
    return uv_backend_timeout(loop);
}

int64_t lm_loop_descriptor(void) { return uv_backend_fd(lmk_task_current()->runtime->loop); }
