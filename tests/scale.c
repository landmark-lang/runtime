/* Isolate ledger updates, graph construction and live stack reservations.
 * Run each configuration in a fresh process. RSS includes scheduler records,
 * arena backing blocks and touched stack pages, unlike virtual stack bytes. */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <lmk/values.h>
#include <stdio.h>
#include <stdlib.h>

static double milliseconds(uint64_t start) {
    return (double)(uv_hrtime() - start) / 1000000.0;
}

static void ledger(void) {
    const size_t count = 32768;
    void **items = calloc(count, sizeof(*items));
    assert(items);
    lmk_Lifetime *owner = lm_region_new();
    uint64_t start = uv_hrtime();
    for (size_t i = 0; i < count; i++) items[i] = lmk_chunk_alloc(owner, 24, 0);
    double insert = milliseconds(start);
    start = uv_hrtime();
    for (size_t i = 0; i < count; i++)
        assert(lmk_alloc_resolve_storage((char *)items[i] + 23)->lifetime == owner);
    double lookup = milliseconds(start);
    start = uv_hrtime();
    for (size_t i = 0; i < count; i++) lmk_chunk_dealloc(owner, items[(i * 7919) % count]);
    printf("chunks=%zu insert_ms=%.3f lookup_ms=%.3f delete_ms=%.3f\n",
           count, insert, lookup, milliseconds(start));
    assert(!owner->length && !owner->size);
    lm_region_release(owner);
    free(items);
}

/* Exercise unrelated live regions, retiring them out of address order. */
static void churn(void) {
    const size_t count = 8192;
    lmk_Lifetime **owners = calloc(count, sizeof(*owners));
    assert(owners);
    uint64_t start = uv_hrtime();
    for (size_t i = 0; i < count; i++) {
        owners[i] = lm_region_new();
        lmk_chunk_alloc(owners[i], 1, 0);
    }
    double create = milliseconds(start);
    start = uv_hrtime();
    for (size_t i = 0; i < count; i++) lm_region_release(owners[(i * 7919) % count]);
    printf("segments=%zu create_ms=%.3f retire_ms=%.3f\n", count, create, milliseconds(start));
    free(owners);
}

/* A dependency pins the full capacity of its target. Compare a broad
 * fan-out with a reverse chain where each new owner retains the old head. */
static void graph(bool chain) {
    const size_t count = 8192;
    lmk_Lifetime *root = lm_region_new();
    uint64_t start = uv_hrtime();
    for (size_t i = 0; i < count; i++) {
        lmk_Lifetime *next = lm_region_new();
        if (chain) {
            lm_region_depend(next, root);
            lm_region_release(root);
            root = next;
        } else {
            lm_region_depend(root, next);
            lm_region_release(next);
        }
    }
    double build = milliseconds(start);
    int64_t held = lm_region_total();
    start = uv_hrtime();
    lm_region_release(root);
    printf("graph=%s edges=%zu build_ms=%.3f release_ms=%.3f reserved=%lld\n",
           chain ? "chain" : "fanout", count, build, milliseconds(start), (long long)held);
    assert(!lm_region_count() && !lm_region_total());
}

static size_t parked, mapped;
static void wait_for_gate(void *capture, void *result) {
    mapped += lmk_task_current()->stackMappingSize;
    parked++;
    assert(lm_await_into(capture, result, sizeof(int)) == LM_AWAIT_READY);
}

static void stacks(void) {
    const size_t count = 4096;
    size_t before, after;
    assert(!uv_resident_set_memory(&before));
    lm_Task **jobs = calloc(count, sizeof(*jobs));
    assert(jobs);
    lm_Task *gate = lm_task_pending(sizeof(int));
    for (size_t i = 0; i < count; i++) jobs[i] = lm_spawn(wait_for_gate, gate, sizeof(int));
    while (parked < count) lm_yield();
    assert(!uv_resident_set_memory(&after));
    printf("parked=%zu mapped_bytes=%zu rss_delta=%lld\n",
           parked, mapped, (long long)after - (long long)before);
    int value = 1;
    assert(lm_task_resolve(gate, &value, sizeof(value)));
    for (size_t i = 0; i < count; i++)
        assert(*(const int *)lm_await(jobs[i], sizeof(int)) == value);
    free(jobs);
}

void lmk_main(lmk_Environment *env) {
    (void)env;
    stacks();
    ledger();
    churn();
    graph(false);
    graph(true);
}
