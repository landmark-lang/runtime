# Landmark Runtime (Tokio-in-C on libuv)

## Table of Contents
- [Overview](#overview)
- [Architecture Mapping (Tokio → libuv)](#architecture-mapping-tokio--libuv)
- [Memory Model and Pooling](#memory-model-and-pooling)
- [LandmarkContext and Lifetime Rules](#landmarkcontext-and-lifetime-rules)
- [Task APIs](#task-apis)
  - [Lightweight Spawn](#lightweight-spawn)
  - [Completer API](#completer-api)
- [Worker Offloading (`uv_queue_work` + `uv_async_send`)](#worker-offloading-uv_queue_work--uv_async_send)
- [Core API Reference](#core-api-reference)
- [Examples](#examples)
- [Notes and Guardrails](#notes-and-guardrails)

## Overview
This runtime provides a cooperative async scheduler for Landmark on top of `libuv`, with:
- A single-threaded reactor (`uv_loop_t`) + cooperative task queue
- Worker-thread offloading for blocking work
- Frame/lifetime-aware task pinning to prevent invalid memory access across async gaps
- Fixed-size task pooling for high-frequency task lifecycle operations

## Architecture Mapping (Tokio → libuv)
- Tokio reactor/driver → `uv_loop_t`
- Tokio task queue → runtime ready queue (`lmk_Runtime.readyHead/readyTail`)
- Tokio cooperative budget → per-tick `budget` and `budgetUsed`
- Tokio spawn → `lmk_task_spawn(...)`
- Tokio blocking pool bridge → `lmk_runtime_offload(...)` with `uv_queue_work(...)`
- Tokio wakeup path → `uv_async_send(...)` + async completion drain callback

## Memory Model and Pooling
- `lmk_Lifetime` now tracks class (`Static`, `Local`, `Object`), parent link, alive state, and pin count.
- `lmk_task_pool_*` implements a fixed-size block free-list for `lmk_Task`.
- Task allocation path:
  1. Pop task from free list (grow pool block if needed)
  2. Zero-init and schedule
  3. On completion, unpin lifetimes and return task to free list

## LandmarkContext and Lifetime Rules
`lmk_Context` now carries:
- Source metadata (`filename`, `function`, `line`, `column`)
- Structured stack parent link (`parent`)
- Lifetime references (`staticLifetime`, `localLifetime`, `objectLifetime`)

`lmk_Lifetime` safety rules:
- Static: process-long ownership, typically `__static`
- Local: frame-bounded ownership for synchronous scope and async continuations
- Object: ownership tied to object/task usage

Pinning:
- `lmk_lifetime_pin(...)` increments in-flight references
- `lmk_lifetime_unpin(...)` decrements on completion
- `lmk_lifetime_dealloc(...)` rejects deallocation of pinned lifetimes

## Task APIs

### Lightweight Spawn
`lmk_task_spawn(runtime, callback, data, localLifetime, objectLifetime)`
- Allocates a pooled task
- Pins provided lifetimes
- Enqueues task into the cooperative scheduler

Scheduler behavior:
- Runs from `uv_idle_t` ticks
- Drains up to configured budget to avoid loop starvation

### Completer API
Types:
- `lmk_Completer`
- `lmk_CompleterState`
- `lmk_CompleterPoll`

Flow:
1. Create with `lmk_completer_new(...)`
2. `poll` can call `lmk_completer_yield(...)` to yield
3. Runtime re-enqueues until resolved/completed
4. Completion returns control and releases task pins

## Worker Offloading (`uv_queue_work` + `uv_async_send`)
`lmk_runtime_offload(...)`:
1. Marks task blocked
2. Runs worker payload in libuv pool (`uv_queue_work`)
3. Worker completion pushes request into a mutex-protected completion queue
4. Calls `uv_async_send(...)` to wake loop thread
5. Async callback drains completion queue and re-enqueues dependent tasks

This prevents event-loop blocking while preserving task resumption order.

## Core API Reference
- Runtime/scheduler
  - `lmk_runtime_init`
  - `lmk_runtime_shutdown`
  - `lmk_runtime_enqueue`
  - `lmk_task_spawn`
  - `lmk_task_complete`
- Pooling
  - `lmk_task_pool_init`
  - `lmk_task_pool_deinit`
  - `lmk_task_alloc`
  - `lmk_task_release`
- Offload
  - `lmk_runtime_offload`
- Completer
  - `lmk_completer_new`
  - `lmk_completer_destroy`
  - `lmk_completer_yield`
  - `lmk_completer_resolve`
  - `lmk_completer_poll`
  - `lmk_task_spawn_completer`
- Execution frame helpers
  - `lmk_frame_capture`
  - `lmk_frame_capture_destroy`
  - `lmk_execution_frame_call`
  - `lmk_execution_frame_callv`
- Lifetime helpers
  - `lmk_lifetime_newClass`
  - `lmk_lifetime_pin`
  - `lmk_lifetime_unpin`
  - `lmk_lifetime_canRelease`

## Examples

### Spawn a lightweight task
```c
static void on_task(lmk_Task* task, void* data) {
    // task logic
    lmk_task_complete(task);
}

lmk_task_spawn(&thread->runtime, on_task, payload, local_lt, object_lt);
```

### Offload blocking work
```c
static void* do_work(void* payload) { return payload; }
static void on_done(lmk_Task* task, void* result) { task->data = result; }

lmk_runtime_offload(&thread->runtime, task, do_work, on_done, payload);
```

### Completer polling
```c
static uint8_t poll(lmk_Completer* c, lmk_Task* task) {
    if (ready()) { lmk_completer_resolve(c, value); return true; }
    lmk_completer_yield(c, null);
    return false;
}
```

## Notes and Guardrails
- The runtime uses bounded cooperative scheduling (`budget`) to reduce starvation risk.
- Lifetime pin checks guard against dropping local/object memory while tasks are active.
- Task handles are pooled to reduce allocator churn for high-throughput scheduling.
