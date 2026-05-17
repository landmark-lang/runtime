# Landmark Runtime

## Table of Contents
- [Overview](#overview)
- [Architecture Relationship](#architecture-relationship)
- [Scheduling Rules](#scheduling-rules)
- [Lifetime Guardrails](#lifetime-guardrails)
- [Core Runtime APIs](#core-runtime-apis)
- [Pinned Thread APIs](#pinned-thread-apis)
- [I/O Wrapper APIs](#io-wrapper-apis)
- [Examples](#examples)

## Overview
The runtime now combines:
- per-thread local task queues
- a shared global queue for standard workers
- work-stealing across standard worker threads
- opt-in pinned threads that stay isolated from stealing
- arena-backed libuv request/handle wrappers that can resume Landmark tasks or drive `lmk_Completer` polling

## Architecture Relationship
The execution chain is:

`Landmark Thread -> libuv Event Loop -> Lifetime -> LandmarkContext -> Task`

- **Landmark Thread** owns a `uv_loop_t`, a cooperative scheduler, and thread-local task queue state.
- **libuv Event Loop** drives I/O readiness, timers, DNS, filesystem work, and async wakeups back into the scheduler.
- **Lifetime** owns arena-backed buffers, wrapper objects, and request state. Active handles and pending requests pin their lifetime trees.
- **LandmarkContext** carries the parent stack link plus `Static`, `Local`, and `Object` lifetime references that must survive async gaps.
- **Task** is the schedulable continuation. When libuv completes a request, the runtime re-enqueues the sleeping task on the owning scheduler.

## Scheduling Rules
### Standard threads
- Each standard worker keeps a **local queue** for same-thread scheduling.
- Standard workers also consume a **shared global queue** for cross-thread scheduling.
- When a standard worker becomes idle, it tries:
  1. local queue
  2. global queue
  3. stealing from the tail of another standard worker's local queue

### Pinned threads
- Pinned threads are created explicitly with `lmk_thread_initPinned()`.
- No pinned threads are created by default.
- Pinned threads never push work into the global queue and never participate in work-stealing.
- Tasks dispatched onto a pinned thread stay on that thread's event loop until completion.
- The total pinned-thread count is capped by `lmk_thread_setPinnedLimit(...)` or `LMK_PINNED_THREAD_LIMIT`.

## Lifetime Guardrails
- Request structs and I/O buffers are allocated through `lmk_chunk_alloc(...)`, so they remain arena-backed.
- `lmk_UvHandleBase` pins its owning lifetime plus the context lifetimes until `lmk_uv_handle_close(...)` finishes.
- `lmk_UvRequest` pins its request lifetime plus the context lifetimes until the libuv callback fires.
- Pending lifetimes cannot be released while async work is still in flight because `lmk_lifetime_dealloc(...)` rejects pinned lifetimes.

## Core Runtime APIs
- Scheduler:
  - `lmk_runtime_enqueue`
  - `lmk_runtime_task_load`
  - `lmk_task_spawn`
  - `lmk_task_spawn_completer`
- Offload bridge:
  - `lmk_runtime_offload`
- Completion bridge:
  - `lmk_uv_request_completer`
  - `lmk_uv_request_poll`

## Pinned Thread APIs
- `lmk_thread_initPinned()`
- `lmk_thread_setPinnedLimit(size_t limit)`
- `lmk_thread_getPinnedLimit()`
- `lmk_thread_get_all_pinned(...)`
- `lmk_thread_get_most_free_pinned()`
- `get_all_pinned_threads(...)`
- `get_most_free_pinned_thread()`

## I/O Wrapper APIs
### Shared helpers
- `lmk_io_buffer_new`
- `lmk_io_buffer_reset`
- `lmk_uv_handle_close`
- `lmk_uv_request_status`
- `lmk_uv_request_result`
- `lmk_uv_request_pointer`

### Streams
- TCP: `lmk_uv_tcp_new`, `lmk_uv_tcp_bind`, `lmk_uv_tcp_connect`, `lmk_uv_tcp_accept`
- Pipe: `lmk_uv_pipe_new`, `lmk_uv_pipe_bind`, `lmk_uv_pipe_open`, `lmk_uv_pipe_connect`, `lmk_uv_pipe_accept`
- TTY: `lmk_uv_tty_new`, `lmk_uv_tty_set_mode`, `lmk_uv_tty_reset_mode`
- Shared stream ops: `lmk_uv_stream_read`, `lmk_uv_stream_write`, `lmk_uv_stream_shutdown`

### Datagram/network
- UDP: `lmk_uv_udp_new`, `lmk_uv_udp_bind`, `lmk_uv_udp_connect`, `lmk_uv_udp_send`, `lmk_uv_udp_recv`

### Filesystem
- `lmk_uv_fs_open`
- `lmk_uv_fs_read`
- `lmk_uv_fs_write`
- `lmk_uv_fs_close`
- `lmk_uv_fs_stat`
- `lmk_uv_fs_scandir`
- `lmk_uv_fs_scandir_next`
- `lmk_uv_fs_event_new`
- `lmk_uv_fs_event_wait`
- `lmk_uv_fs_event_stop`
- `lmk_uv_fs_poll_new`
- `lmk_uv_fs_poll_wait`
- `lmk_uv_fs_poll_stop`

### Timers and signals
- `lmk_uv_timer_new`
- `lmk_uv_timer_wait`
- `lmk_uv_timer_stop`
- `lmk_uv_signal_new`
- `lmk_uv_signal_wait`
- `lmk_uv_signal_stop`

### DNS
- `lmk_uv_getaddrinfo`
- `lmk_uv_getnameinfo`
- `lmk_uv_freeaddrinfo`

## Examples
### Pick the least busy pinned thread
```c
lmk_thread_setPinnedLimit(4);
lmk_Thread* pinned = lmk_thread_initPinned();
lmk_thread_start(pinned, entrypoint);

lmk_Thread* target = get_most_free_pinned_thread();
```

### Await a timer through the Completer API
```c
lmk_UvTimer* timer = lmk_uv_timer_new(__local, env->thread, parent);
lmk_UvRequest* req = lmk_uv_timer_wait(__local, env->thread->runtime, null, parent, timer, 100, 0);
lmk_Completer* completer = lmk_uv_request_completer(__local, req);
lmk_task_spawn_completer(env->thread->runtime, completer, null, parent.localLifetime, parent.objectLifetime);
```

### Read from a TCP stream into arena-backed memory
```c
lmk_IoBuffer* buffer = lmk_io_buffer_new(__local, 4096);
lmk_UvRequest* readReq = lmk_uv_stream_read(__local, task->runtime, task, parent, (uv_stream_t*)&tcp->handle, buffer);
```
