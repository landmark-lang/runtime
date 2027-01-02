# Landmark Runtime

## Table of Contents
- [Overview](#overview)
- [Architecture Relationship](#architecture-relationship)
- [Scheduling Rules](#scheduling-rules)
- [Async Concurrency Model — Non-Blocking Timers](#async-concurrency-model--non-blocking-timers)
- [Task coordination and child processes](#task-coordination-and-child-processes)
- [Lifetime Guardrails](#lifetime-guardrails)
- [Hierarchical Memory Safety & Runtime Reflection](#hierarchical-memory-safety--runtime-reflection)
- [SIMD and ASCII scanning](#simd-and-ascii-scanning)
- [Core Runtime APIs](#core-runtime-apis)
- [I/O Wrapper APIs](#io-wrapper-apis)
- [High-Level API Reference](#high-level-api-reference)
- [Examples](#examples)

## Overview
The runtime now combines:
- per-thread local task queues
- a shared global queue for standard workers
- work-stealing across standard worker threads
- opt-in pinned threads that stay isolated from stealing
- arena-backed libuv request/handle wrappers that can resume Landmark tasks or drive `lmk_Completer` polling
- lifecycle hooks (`lmk$onPanic`, `lmk$onExit`) for graceful teardown dispatch

## Architecture Relationship
The execution chain is:

`Landmark Thread -> libuv Event Loop -> Lifetime -> LandmarkContext -> Task`

- **Landmark Thread** owns a `uv_loop_t`, a cooperative scheduler, and thread-local task queue state.
- **libuv Event Loop** drives I/O readiness, timers, DNS, filesystem work, and async wakeups back into the scheduler.
- **Lifetime** owns arena-backed buffers, wrapper objects, and request state. Active handles and pending requests pin their lifetime trees.
- **LandmarkContext** carries the parent stack link plus `Static`, `Local`, and `Object` lifetime references that must survive async gaps.
- **Task** is the schedulable continuation. When libuv completes a request, the runtime re-enqueues the sleeping task on the owning scheduler.

## Scheduling Rules
### Dedicated Landmark threads

`Thread::start` returns a joining task on the calling loop. Its [runtime adapter](src/task/dedicated.c) creates an OS thread with a private scheduler and libuv loop. It initializes thread-local globals in a private static arena and excludes the loop from work stealing. Other loops cannot inspect that arena's allocation ledger. The joining task holds the input arenas until all child tasks and cleanup have drained. The child copies its result or error and signals the parent with `uv_async_send`. The parent reaps the OS thread and publishes the task outcome after the wake handle closes.

Cancellation signals the child through a separate async handle. A mutex serializes cancellation with startup and shutdown. A task on the child loop cancels its live producers using their ordinary cancellation hooks. Native code and cleanup must cooperate before the join can complete.

`IntChannel` uses a bounded ring with a mutex and FIFO queues of waiting senders and receivers. Buffered transfers and immediate attempts use no per-message allocation. A suspended operation registers an async handle on its own loop. Transfer, close and cancellation compete for a single waiter registration under the channel lock. Only the owner loop resumes the parked task, after the handle's close callback.

The shared libuv pool defaults to `clamp(available CPUs - 1, 4, 64)`. Startup preserves an explicitly supplied `UV_THREADPOOL_SIZE`. Pool jobs execute isolated calculations, while dedicated Landmark threads execute ordinary resumable functions and can submit pool jobs.

### Standard threads

Each standard worker dispatches its local FIFO queue first, then the shared queue for fresh native work, then eligible work from another standard worker's tail. The source queue updates its count while holding its own lock. A ready task supplies its own queue links, so enqueueing and dispatching require no node allocation. A task with a stack, saved continuation or lifetime pins stays on its loop. Dedicated Landmark loops never take or offer work through the shared queues.

### Cooperative CPU-loop yielding

A scheduler turn normally ends after 256 dispatches or approximately one millisecond, whichever comes first. The loop checks elapsed time after each dispatch. Generated loops call `lm_task_poll` on every iteration, including `continue` paths. They check cancellation and spend the task's iteration budget each time. Every sixteenth poll also checks the current turn's elapsed time. When the budget expires, the task rejoins the tail and the scheduler returns to libuv so timers and ready descriptors can run.

This is a cooperative latency target. A long iteration, synchronous callback or foreign call can exceed it. Native code doing extended work must explicitly cooperate or offload work. `lm_yield()` yields immediately. `lmk_task_park()` requires an existing wakeup source. A native state machine that returns blocked starts again with its saved data. A parked Landmark continuation resumes on its original stack. AddressSanitizer builds register both sides of each stack switch.

### Native context switching

On 64-bit ARM and System V x86-64, the hosted runtime switches guarded stacks at ordinary C call boundaries. The switch preserves the stack pointer, return address, ABI-preserved registers and floating-point control state. Fresh and recycled stacks start with the dispatcher's rounding mode. Each suspended task resumes on its original thread. Task cancellation, lexical cleanup and I/O wakeups still go through the cooperative scheduler.

The native backend shares the thread's signal mask. Foreign functions that change it must restore it before returning or yielding. Set `LMK_USE_UCONTEXT=1` when running `lmc build` to use system context switching for code that needs independent signal masks. For a Meson build, pass `-Dc_args=-DLMK_USE_UCONTEXT=1` at setup. The compiler fingerprints the backend choice. Unsupported architectures and guarded ABIs such as arm64e select the system implementation automatically where available. Compile native clients and the runtime with matching headers and flags.

### Task stack reservations

Each resumable task acquires its stack on first dispatch. The default usable size is 256 KiB. Set `LMK_TASK_STACK_KB` before starting a loop to select 64 through 8192 KiB. Invalid values use the default. The runtime rounds up to a page boundary, adds a guard page at both ends, and keeps the size fixed for that loop. A smaller stack reduces room for recursion, locals, native calls and cleanup. Stacks never move or grow. The idle cache limits apply only to completed tasks. Use admission control to bound live stacks.

`EventLoop::mappedStackBytes()` includes guard pages and cached mappings. Physical memory use depends on the platform. `parkedTasks()` counts suspended frames until they resume. `runnableTasks()` counts locally queued work plus eligible global work. A woken frame can appear in both counts. `cachedStacks()` counts idle continuations. `elapsedTurns()` counts turns that reached the elapsed-time budget.

### Measuring runtime costs

Build the runtime in release mode and run `meson test -C buildDir --benchmark --verbose` from this directory. The `bench_scale` executable measures 4,096 tasks parked on a shared result, allocation and deletion across growing segments, out-of-order retirement, and two shapes of dependency graph. The benchmark can require over 1 GiB of resident memory with the default stack size. Compare fresh processes under equivalent loads and vary `LMK_TASK_STACK_KB` to measure the effect of the stack setting.

The unsanitized `bench_context` executable times checked round trips between two stacks without dispatch or I/O. `bench_lookup` compares repeated, sequential and scattered interior-pointer lookups. Use the regular task tests for sanitizer coverage of stack switches.

The `test_fairness` executable runs a CPU loop alongside a one-shot timer and a ready pipe. It prints checkpoint counts and observed delays. Its progress assertion uses the number of completed iterations so host descheduling alone cannot fail the test.

### Awaitable results

The public declarations are in `include/lmk/values.h`. A generated adapter calls `lm_spawn(work, capture, width)` from a resumable task. Its callback writes one result into aligned storage. The capture must survive until the callback runs. Generated closures satisfy this by copying their descriptors into application storage.

The result handle is separate from the scheduler's pooled `lmk_Task`. A pending `lm_await(handle, width)` suspends only the current task and links it to the producer. Completion publishes the value through the completer and enqueues the waiting continuations in registration order. A later wait can read the same result after the producer's scheduler slot has been reused. Handles and results remain live until application teardown. Only the owning loop may operate on them.

The implementation is in `src/task/result.c`. The test in `tests/tasks.c` exercises multiple waiters, a timer, cooperative yield and task pool reuse.

### Cancellable I/O objects

Task-returning I/O bindings use `lm_spawn` for each operation and `lm_wait_request` to suspend only when submission succeeds asynchronously. Submit with a null task when using this helper. Immediate errors return directly. The completion callback owns the single wakeup after a task parks. Native state-machine callers that pass a task during submission already have their own wakeup path.

The owner loop tracks open files and handles. Socket and pipe copies share close state. Listeners hold a loop reference while accepting. Files serialize access to the descriptor, including close. For these tasks, native read and write buffers belong to a temporary lifetime. Results are copied out before that lifetime is released.

`lm_task_cancel` detaches a waiter, stops a subscription or requests cancellation from libuv. When a worker or write cannot stop immediately, its original callback still owns the request. The producer publishes cancellation only after returning through cleanup. Generated code uses `lm_await_into` for typed waits and `lm_task_observe` for outcome views. A recoverable I/O failure retains its libuv name and message.

### Exclusive TCP sessions

The HTTP accept loop calls `acceptSession` after acquiring a permit. If libuv already holds a connection, the loop claims it directly. Otherwise the loop waits on the native accept request. Both paths allocate the socket in the session lifetime. Cancelling an unfinished accept withdraws its candidate and leaves the listener available to its owner.

A plain HTTP session processes one exchange at a time. Its `TimedStream` methods can park the session itself because no other operation owns the buffer. After checking cancellation and the deadline, a read can fill the unused suffix of the connection buffer with one nonblocking `recv` on platforms with `MSG_DONTWAIT`. If no data is ready, libuv waits for readability under the same deadline. An outstanding read retains exclusive access to the next bytes. A write tries `uv_try_write` first and queues only the remaining bytes.

After the final reply, `finishSession` signals EOF and closes the socket. On POSIX systems with an empty write queue, it issues `shutdown(SHUT_WR)` and hands the socket to `uv_close` in the same turn. If writes are still queued, libuv drains them under the remaining deadline. Ordinary TCP half-close still goes through libuv so the connection can continue receiving data. TLS sessions use their record reader, encrypted writer and close notification.

Each pending plain TCP operation borrows one loop-local timer. The reader supplies the same absolute monotonic deadline on every refill. A completed request wins over a late timer callback. On timeout or cancellation, a read detaches its subscription. A queued write or shutdown on an exclusive session closes the socket to force completion. The real callback still owns the wakeup, so the waiting frame keeps its buffers live through cleanup. The loop caches up to 64 inactive deadline timers and closes them at shutdown.

### Reusable timers and event subscriptions

`lmk_uv_timer_start(timer, delay, repeat)` arms a loop-owned handle in milliseconds. A zero repeat fires once. `lmk_uv_timer_next(scope, timer)` attaches a single request or returns the latest unread tick immediately. The callback counts delivered libuv events, so the sequence measures actual callbacks rather than elapsed wall time. An outstanding request references the loop. Cancelling it detaches the waiter and unreferences the timer. Tick delivery does the same before waking the producer.

Stopping or replacing the schedule advances its generation. Queued waits check their captured generation, and parked waits receive `UV_ECANCELED`. Closing invalidates every alias and retains native storage through the close callback. A fresh wait after close reports `UV_EBADF`. The separate `landmark_task_sleep` path closes its one-shot handle after delivery or cancellation.

`events.c` implements one-shot idle, prepare, check and descriptor readiness tasks. Each subscription keeps the producer parked through `uv_close`. The close callback enqueues the producer once. The check phase sends an asynchronous wake so a quiet poll can complete. Entropy requests stay parked until the worker callback, even when the worker cannot be cancelled.

The runtime owns loop execution, allocator configuration, scheduling handles and shutdown. The public loop API exposes snapshots and observations. A borrowed provider descriptor is for an external host to observe only. Polling a descriptor owned by another active watcher is unsafe.

### Native resources and host snapshots

`objects.c` serializes file and directory operations through the active task on each object. Transfers claim both files together. Directory names, temporary paths and filesystem statistics are copied before request cleanup. Queued IPC transfers hold a private duplicate through the write callback. The synchronous `tryPass` path borrows the handle for one call.

`options.c` validates stream, socket and terminal controls on the owner loop. `system.c` copies environment, CPU, network, account and process snapshots into the destination arena. Optional system queries can return `UV_ENOSYS` on older providers. `library.c` ties native library cleanup to the handle's arena. Explicit close invalidates borrowed symbols immediately.

### Queue wakeups

The owner starts a referenced `uv_idle_t` when work becomes runnable. This keeps the loop alive across the gap between closing one I/O handle and submitting another. The scheduler stops the idle handle when its queues drain. A local enqueue during a running turn needs no additional wakeup.

A foreign thread publishes work under the queue lock and calls `uv_async_send`. Only the owner activates the scheduler. The wake handle is unreferenced so idle loops can exit. Native integrations must keep a destination loop alive until queued notifications are observed. They must register exactly one wakeup per suspension and keep borrowed storage alive until completion.

## Async Concurrency Model — Non-Blocking Timers

The Landmark runtime implements a **cooperative, single-threaded concurrency model** built on top of libuv's event loop.  Tasks never block the thread; instead, they *yield* control back to the event loop whenever they wait for I/O, a timer, or any other external event.

### How yielding works

1. A task callback calls `landmark_task_sleep(lifetime, thread, task, ctx, 300)`.
2. Under the hood, this arms a `uv_timer_t` via `uv_timer_start` and returns a `lmk_UvRequest*`.
3. The task sets `task->state = lmk_TaskBlocked` and returns — the scheduler puts the task aside.
4. libuv's `uv_run` blocks in the kernel (epoll/kqueue/IOCP), monitoring all active handles.
5. When the timer expires, libuv calls `__lmk_uv_on_timer`, which calls `__lmk_uv_request_finish` to re-enqueue the task and resumes it on the next scheduler tick.
6. The task callback runs again, sees the request is complete, does its work, and calls `lmk_task_complete`.

### Out-of-order proof

The example at `examples/non_blocking_timers/` spawns three tasks with different sleep durations:

| Task | Sleep | Expected completion |
|------|-------|---------------------|
| A    | 300ms | 2nd                 |
| B    | 100ms | **1st**             |
| C    | 500ms | 3rd                 |

Because none of the tasks block the event loop, all three timers are armed nearly simultaneously.  libuv tracks them in its internal min-heap and fires them in expiry order.  The output order **B → A → C** proves that all three code paths execute concurrently on a single thread without any mutual interference:

```
[T…ms] Task A — sleeping.
[T…ms] Task B — sleeping.
[T…ms] Task C — sleeping.
[T…ms] Task B — DONE (slept 100ms)
[T…ms] Task A — DONE (slept 300ms)
[T…ms] Task C — DONE (slept 500ms)
```

### Contrast with threaded concurrency

In a traditional threaded model, `sleep(3)` blocks the OS thread.  Three threads sleeping concurrently consume three kernel threads even while they do no useful work.  In the Landmark/libuv model, three sleeping tasks consume **zero CPU** — the event loop polls the kernel's timerfd, and the OS wakes the single thread only when a timer expires.

### The `landmark_task_sleep` API

```c
lmk_UvRequest* landmark_task_sleep(
    lmk_Lifetime* lifetime,   // arena lifetime for timer + request
    lmk_Thread*   thread,     // thread driving the event loop
    lmk_Task*     task,       // task to wake when timer expires
    lmk_Context   ctx,        // execution context (static + local lifetimes)
    uint64_t      ms          // timeout in milliseconds (one-shot)
);
```

This convenience wrapper combines `lmk_uv_timer_new` and `lmk_uv_timer_wait` into a single call.  The exact same pattern applies to any async I/O (console, TCP, UDP, DNS, filesystem) — every high-level operation follows the **arm → yield → resume → complete** lifecycle.

### Ergonomic task-scope wrappers

To reduce repeated `lifetime + thread + context + task` arguments, high-level APIs now accept `lmk_TaskScope` wrappers:

```c
lmk_TaskScope scope = lmk_task_scope(localLifetime, thread, ctx, task);

// Timer
landmark_task_sleep_scope(scope, 300);

// TCP / UDP
lmk_tcp_connect(scope, tcp, "127.0.0.1", 8080);
lmk_udp_send(scope, udp, buffer, "127.0.0.1", 9999);

// Filesystem / DNS
lmk_fs_open_task(scope, "/tmp/app.log", O_RDONLY, 0);
lmk_dns_resolve_task(scope, "example.com", "80", null);
```

Reflection also provides null-terminated string helpers (`lmk_reflect_get_property_str`, `lmk_reflect_get_method_str`, `lmk_reflect_invoke_method_str`) so callers no longer need to manually pass `strlen(...)` for common lookups.

## Task coordination and child processes

The owner loop in [coordination.c](src/task/coordination.c) uses one intrusive waiter list implementation for mutexes and conditions. Cancelling a parked task detaches it before enqueueing it. A broadcast advances the generation and detaches all current waiters. An older observed generation makes a subsequent wait return immediately. Orphaned waits count as unfinished work even in the entry task and global finalizers.

[Process capture](src/task/process.c) runs on the owner loop with a libuv child handle and three pipes. The command stores a snapshot of the argument vector and keeps the input arena alive for the write. A temporary arena holds the native handles and separate, bounded output blocks. Only the final close callback schedules the producer to publish its result and retire this arena. Cancellation closes all local pipe ends, asks the operating system to terminate the direct child and waits for the exit callback. It does not kill a process group.

Streaming children expose three ordinary tracked I/O objects. Each pipe owns a separate native lifetime through its close callback. The exit task pins the child until libuv reaps it and closes the process handle, including when cancellation precedes the producer's first scheduled turn. A successful wait leaves unread bytes available until pipe or owner closure. See [streaming subprocess output](../std/FOUNDATIONS.md#streaming-subprocess-output).

The typed channel reserves independent FIFO turns for senders and receivers. The read-write lock reserves one FIFO turn for each acquisition and releases that turn before running user code. The mutex handoff path handles cancellation both while queued and after ownership has transferred.

On POSIX, hosted startup ignores `SIGPIPE` if its disposition was the default. An early child exit can then produce a write error without terminating Landmark. This affects the entire process. Embedders using their own entry point must arrange their own broken-pipe handling. When using the Darwin system backend, include Landmark runtime headers before system signal headers so every translation unit agrees on the `ucontext_t` layout.

## Lifetime Guardrails

Shared snapshots use a separate immutable region in `src/mem/shared.c`. A local lease is an ordinary arena allocation with a teardown callback. One atomic count covers the leases and publication slots for that region. Landmark assignments share the local lease. An `AtomicRef` mutex protects selecting a snapshot and acquiring its count in the same operation. Swapping transfers the old count to the returned lease. A final release can run on any thread because the sealed bytes have no managed pointers or destructors. Strings and arrays are reconstructed in the reader's destination arena.

A `OnceLock` combines a private atomic slot with a one-token `IntChannel`. Contended tasks park on their own loops. A cancellation arriving after token handoff and before the Landmark defer is installed returns the token in `lm_once_enter`. Initializers run outside the slot mutex.

ABI 7 maps the private `MutexGate` handle to `lm_Mutex *`. The gate only queues tasks and transfers ownership. The standard library stores the protected value in `Mutex[T]` and `RwLock[T]`. Channels and one-time cells use the same gate for FIFO admission. A suspended owner can only release on its own event loop.

ABI 7 allocates generated values in growable linked lifetime arenas. `lm_Frame` belongs to the executing task and restores its parent on every exit. `lm_region_retain` and `lm_region_release` count owners of a whole lifetime. `lm_region_hold` records a typed dependency on storage, including interior addresses. Cyclic dependencies share one count. Only the owning event loop changes this graph.

Native code pairs `lmk_lifetime_new` with `lmk_lifetime_dealloc` or the native retirement protocol. Size, capacity, object count and ownership queries leave this lifetime native. It reports zero graph references. Pair `lm_region_new` with `lm_region_release` for managed storage. Mixing the teardown protocols traps. A managed pin retains its entire group and the last unpin can destroy it immediately. Only the owner thread edits the ledger and graph. Borrowed native handles must obey their separate synchronization contracts.

Each group counts incoming dependencies so a fresh owner can skip cycle detection. Small lists use direct comparisons. Broad lists index singleton targets by address and check merged targets by group identity. Merging a cycle discards stale indexes and removes internal edges. `Context::dependencyCount()` counts remaining links. `groupCapacity()` measures the storage held together by a merged group, excluding separate downstream groups. `Context::peakReservedBytes()` tracks the high-water mark of live managed capacity on the loop.

Each thread caches eight recent segment and ledger-index pairs. The cache checks the current allocation interval on every hit, including after an arena grows, a chunk is removed or a scratch buffer is reset. Retirement clears matching entries before teardown. An address on the current continuation stack goes directly to lexical receiver resolution.

Receiver ownership is resolved lazily when a method uses `__object` or a storage barrier. A nested stack receiver inherits the outer receiver's placement. A simple comparison can run without creating an arena for its caller. `Context::createdLifetimes()` reads the per-thread cumulative counter, including retired lifetimes. Use it alongside `activeLifetimes()` and `reservedBytes()` to distinguish temporary scopes from retained storage.

A task retains the submission arena while queued and running. A separate native scratch arena holds libuv request state until the last callback finishes. Idle I/O objects close when their arena retires. An explicit close remains useful for observing errors and releasing descriptors early.

An empty arena records its capacity and acquires its backing memory on first use. The allocator zeroes each chunk before returning it. After a TCP accept, stream read, write or shutdown completes, the loop can reuse up to 64 unpinned scratch arenas of at most 64 KiB each. Arenas with additional segments or pending destructors take the ordinary retirement path. The scratch pool holds no application lifetimes.

Once a lifetime leaves the address index and its destructors have run, its worker can reuse the raw backing block. Each thread with a static lifetime holds at most 32 blocks of the default 12 KiB size. A new allocation clears the entire chunk, including its header and padding, before publishing it. Retiring the static lifetime releases these blocks. Cached storage has no live lifetime or reference count.

Each loop can cache up to 128 completed resumable tasks with their guarded stacks, up to 32 MiB of usable stack space. A parked task retains its own live call frames. A completed callback returns to a trampoline before the scheduler clears the task's state and caches it. The saved context stays at the same address on the same loop. Shutdown releases the cached tasks, timers and scratch arenas.

Set `LMK_ARENA_SIZE=1024` to exercise growth. Set `LMK_ARENA_STATS=1` to report automatic lifetime counts and reserved capacity after global cleanup. The default first block is 12 KiB.

- Request structs and I/O buffers are allocated through `lmk_chunk_alloc(...)`, so they remain arena-backed.
- `lmk_UvHandleBase` pins its owning lifetime plus the context lifetimes until `lmk_uv_handle_close(...)` finishes.
- `lmk_UvRequest` pins its request lifetime plus the context lifetimes until the libuv callback fires.
- Pending lifetimes cannot be released while async work is still in flight because `lmk_lifetime_dealloc(...)` rejects pinned lifetimes.

## Hierarchical Memory Safety & Runtime Reflection

### Pruned `lmk_Chunk` Shadow Header

Every Landmark allocation carries a compact shadow header (`lmk_Chunk`) that immediately precedes the user-data region in memory.  In version 0.0.2 the previously redundant `$this` pointer field was removed — that address is now computed on demand via the `lmk_chunk_data(chunk)` macro:

```c
#define lmk_chunk_data(chunk) ((void*)((uint8_t*)(chunk) + sizeof(lmk_Chunk)))
```

This saves 8 bytes per allocation on 64-bit targets with no change to any external ABI because user code has always received the data pointer, never the chunk pointer itself.

The three magic-byte fields (`$magic0`, `$magic1`, `$magic2`) remain the first line of defense against wild-pointer corruption; the `lmk_mem_validate` / `lmk_alloc_validate` helpers gate every deallocation and reallocation path.

To keep that pointer math stable across compiler padding rules, the runtime now enforces compile-time chunk-header invariants:

- `lmk_Chunk` is aligned to `max_align_t`
- the `lifetime` pointer remains pointer-aligned inside the header
- `sizeof(lmk_Chunk)` must stay aligned so `lmk_chunk_data(chunk)` always yields a correctly aligned user pointer

Arena traversal uses the same padded allocation span (`lmk_chunk_allocation_span(...)`) that allocation uses, preventing teardown from drifting into the middle of a padded chunk on architectures where the raw header size is not naturally equal to the padded span.

### Per-Lifetime Range Ledger

Each lifetime appends payload intervals to a log in allocation order. Each arena segment records the offset of its first entry. Addresses within a segment increase monotonically, so binary search can locate exact and interior pointers even when later segments have lower base addresses. Removing a chunk leaves an empty interval. The log and the arena space of a removed chunk persist until bulk teardown. Appends take amortized constant time. Removing a validated interval changes a single entry.

Lifetime teardown unregisters the ledger, frees the arena blocks and releases the ledger arrays.

**Chunk validity check** (`lmk_lifetime_contains`):

```c
// Exact chunk-start match (strict):
uint8_t ok = lmk_lifetime_contains(lifetime, ptr, /*allowSubChunk=*/0);

// Interior (sub-chunk) pointer accepted too (e.g. field access):
uint8_t ok = lmk_lifetime_contains(lifetime, ptr, /*allowSubChunk=*/1);
```

### Thread-local address lookup

The owning thread indexes live local segments by base address in an AVL tree. Each segment contains its own node. Insertion, lookup and removal take logarithmic time in the number of segments. For an interior pointer, `lmk_alloc_resolve_storage` finds a candidate segment and checks its slice of the owner's payload ledger. Addresses outside the local index can still belong to the thread's static lifetime, which has its own ledger. A lookup reads a chunk header only after confirming that the address lies in a recorded payload. The index excludes foreign loops and removes every segment before teardown.

### Hierarchical Bottom-Up Validation

To verify a pointer that may have been allocated in any reachable scope, use `lmk_lifetime_validate_ptr`:

```c
uint8_t valid = lmk_lifetime_validate_ptr(ptr,
                                           ctx.localLifetime,
                                           ctx.objectLifetime,
                                           /*allowSubChunk=*/0);
```

The function applies the following traversal strategy:

1. **Local lifetime first** — innermost scope, highest probability of a hit.
2. **Object lifetime next** — instance-level allocations checked before walking further.
3. **Common Ancestor Optimization** — `lmk_lifetime_common_ancestor(local, object)` is called once to find the nearest shared node in the lifetime tree.  The upward walk then resumes from the common ancestor's *parent*, completely eliminating redundant lookups of all nodes that both paths would otherwise revisit.
4. **Walk to Static root** — continues up via `parent` pointers until the `lmk_LifetimeStatic` terminator is reached.

Any scope boundary that returns true short-circuits the search immediately.

**Common ancestor utility**:

```c
lmk_Lifetime* ancestor = lmk_lifetime_common_ancestor(localLifetime, objectLifetime);
```

The function uses a depth-alignment technique (O(depth), typically 2–4 steps) and is safe to call with either argument being NULL.

### Runtime Reflection API

The reflection layer builds directly on the pruned chunk header and the runtime type table.

**`lmk_Annotation`** — a lightweight, statically-allocated annotation descriptor:

```c
typedef struct __lmk_Annotation {
    const char* name;    /* annotation name (not NUL-terminated) */
    size_t      nameLen;
    const char* value;   /* optional value string; NULL if absent */
    size_t      valueLen;
} lmk_Annotation;
```

Annotations are attached to `lmk_Type` entries at type-table initialization time and are **never copied or heap-allocated** by the reflection engine, making annotation lookups free of dynamic allocation on the hot path.

In 0.0.3, `lmk_Type` also carries rich member metadata:

```c
const lmk_ReflectProperty* properties;
size_t propertyCount;
const lmk_ReflectMethod* methods;
size_t methodCount;
```

This enables runtime listing, annotation lookup, and dynamic interaction with concrete C struct instances.

**Core reflection functions**:

| Function                                                                                          | Description                                                                                                             |
|---------------------------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------------------------------------|
| `lmk_reflect_type_of(ptr)`                                                                        | Return the `lmk_Type` descriptor for a managed allocation. Falls back to `lmk_TypeUnsafeAny` for unrecognised pointers. |
| `lmk_reflect_size_of(ptr)`                                                                        | Return the allocation size (bytes) recorded in the chunk header. Returns 0 for unrecognised pointers.                   |
| `lmk_reflect_get_annotation(type, name, nameLen)`                                                 | Linear search over `type->annotations`; returns a const pointer or NULL.                                                |
| `lmk_reflect_get_object_annotation(ptr, name, nameLen)`                                           | Combines `lmk_reflect_type_of` + `lmk_reflect_get_annotation` in one call.                                              |
| `lmk_reflect_get_properties(type, &out)` / `lmk_reflect_get_methods(type, &out)`                  | Enumerate all registered properties and methods for a type.                                                             |
| `lmk_reflect_get_property(type, name, len)`                                                       | Cached property lookup by name (offset metadata included).                                                              |
| `lmk_reflect_get_property_value(instance, ...)` / `lmk_reflect_set_property_value(instance, ...)` | Safe offset-based read/write against real struct memory.                                                                |
| `lmk_reflect_invoke_method(instance, name, len, parent, argc, argv, &status)`                     | Dynamic method dispatch using unified frame signature with auto receiver.                                               |

**Example — attaching annotations at table initialization**:

```c
static const lmk_Annotation myAnnotations[] = {
    { "Nullable",        8, NULL,    0 },
    { "SerializedName", 14, "user", 4 },
};

lmk_Type userType = lmk_table_initType("User", 4, MY_USER_TYPE_CODE, sizeof(MyUser));
userType.annotations      = myAnnotations;
userType.annotationCount  = 2;
lmk_table_set(MY_USER_TYPE_CODE, userType);
```

**Example — querying annotations at runtime**:

```c
void* obj = lmk_chunk_alloc(local, sizeof(MyUser), MY_USER_TYPE_CODE);
const lmk_Annotation* ann = lmk_reflect_get_object_annotation(obj, "Nullable", 8);
if (ann) {
    // obj's type carries the @Nullable annotation
}
```

**Example — dynamic property get/set via offset mapping**:
```c
typedef struct {
    int age;
} User;

User* user = lmk_chunk_alloc(local, sizeof(User), USER_TYPE_ID);
int newAge = 33;
lmk_reflect_set_property_value(user, "age", 3, &newAge, sizeof(newAge));

int currentAge = 0;
lmk_reflect_get_property_value(user, "age", 3, &currentAge, sizeof(currentAge));
```

**Example — dynamic method dispatch (unified signature)**:
```c
void* result = lmk_reflect_invoke_method(
    user,
    "greet", 5,
    parentContext,
    1,
    (void*[]){ "Landmark" },
    &status);
```

`lmk_reflect_invoke_method` always calls methods in the form:
`void* execution_frame(void* optional_receiver, LandmarkContext parent_context, ...)`.
The reflected object instance is automatically supplied as `optional_receiver`.

### Validating an Invalid Reference

The validation ledger is the canonical way to detect dangling or out-of-scope pointers at runtime:

```c
// Returns 0 if ptr was not allocated in any reachable scope — i.e. it is invalid.
if (!lmk_lifetime_validate_ptr(suspectPtr, ctx.localLifetime, ctx.objectLifetime, 0)) {
    lmk_runtime_panic(thread, __lmk_string_new("Detected an invalid or dangling memory reference.", 49, false));
}
```

The check is cheap (O(log N) per lifetime level, typically 1–3 levels deep) and can be inserted at every inter-lifetime boundary crossing in generated code.

### Structured Runtime Errors

Runtime faults are now represented as `lmk_LandmarkError` instead of immediate process-killing panics:

- `code` — machine-friendly error id (for example `ERR_STREAM_BUSY`)
- `reason` — short human summary
- `message` — detailed debugging message

Each field is an `lmk_String` fat-pointer (`length` + `data`).  
When a task faults, the runtime sets the task exception flag and stores the structured error on the task; if a catch handler is attached (`lmk_task_set_catch`) it receives the error.  
If no catch handler exists, the runtime logs the structured error and stops the owning thread loop cleanly.
For faults outside active task execution (scheduler/reactor/thread-level faults), the current thread stores the error in `thread->uncaught_error` and dispatches `lmk$onPanic` before loop shutdown.
Before a thread reaches terminal runtime shutdown, the runtime dispatches `lmk$onExit`.

---

## SIMD and ASCII scanning

The `std:math/simd` module passes each 16-byte value through the existing `uint128` calling convention. Native vector types stay inside `src/types/simd.c`. A load or store checks the array element width and the complete range before copying. Offsets count elements. The first element in memory is lane zero, even when the address lacks vector alignment. No vector operation retains the source array or allocates an arena.

GCC and Clang builds use packed operations when the compilation target includes AArch64 NEON or x86 SSE2. Other targets use scalar operations. The runtime never probes the build machine for additional CPU features. `lm_simd_enabled()` reports the selected implementation. `LMK_NO_SIMD=1 lmc build` selects the scalar implementation for a Landmark package. For a standalone Meson build, pass `-Dc_args=-DLMK_NO_SIMD=1` at setup. The C toolchain may still optimize ordinary scalar loops.

`lm_ascii_text` and `lm_ascii_bytes` scan a checked half-open byte range. They return the number of bytes before the first high bit. The UTF-8 cursor handles non-ASCII decoding, error recovery and replacement characters. The scan has no alignment, padding or terminator requirement.

The `SIMD lanes and ASCII ranges` test checks all byte operand pairs and short ranges at different offsets. The `ASCII prefix scanning` benchmark repeatedly scans a 64 KiB buffer. Running `test_simd --benchmark` from a release build prints the backend, byte count and elapsed time.

## Core Runtime APIs
- Scheduler:
  - `lmk_runtime_enqueue`
  - `lmk_runtime_task_load`
  - `lmk_task_spawn`
  - `lmk_task_spawn_completer`
- Offload bridge:
  - `lmk_runtime_offload(runtime, parentContext, workerUnified, complete, receiver, argCount, ...)`
- Completion bridge:
  - `lmk_uv_request_completer`
  - `lmk_uv_request_poll`

## Thread APIs
- `lmk_thread_initNamed(const char* name)`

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

### TCP and UDP port sharing

`lm_tcp_listen_flags` and `lm_udp_bind_flags` apply port reuse before binding. Existing entry points keep their argument lists and pass false for the added flag. The bridge sets `SO_REUSEPORT_LB` where available or `SO_REUSEPORT` otherwise. Missing support raises `ENOTSUP`. A socket option error reaches the awaiting task. UDP address reuse remains separately selectable.

On Darwin, independent unicast binds can send all traffic to one socket. TCP port sharing and `lm_udp_bind_shared` use a process-local registry of opted-in endpoints keyed by transport, numeric address and actual port. Each loop duplicates a descriptor under the registry lock and opens its own libuv handle. Removal precedes close. The lock covers registration and removal only. Accepts, receives and application traffic run on the owning loop. Shared UDP workers reject peer changes and use explicit destinations. Ordinary UDP binds retain independent socket state.

### TLS over TCP

`std:net/tls` schedules DNS lookups, TCP operations and task cancellation through the existing Landmark APIs. The optional OpenSSL 3 adapter in `src/io/tls.c` consumes and produces encrypted bytes through memory BIOs. It never owns a descriptor or starts another event loop. Meson includes the adapter when the OpenSSL dependency is available.

`lm_tls_profile` loads credentials and trust roots synchronously. Each `lm_tls_session` holds the profile's arena for the lifetime of the ALPN callback and owns a separate pair of queues. The Landmark driver drains pending output after each handshake or record operation, then supplies more TCP input when necessary. An empty provider read needs more input unless `lm_tls_eof` reports an authenticated close. The driver sends the local close alert with `lm_tls_shutdown`. Explicit close and the arena finalizer share the same idempotent `lm_tls_close` function.

### HTTP message and session ownership

`src/io/http.c` parses one bounded HTTP/1 head into an arena-owned copy. A handler can keep request fields after the input buffer is refilled. Each body feed returns the first unread offset and uses the same arena as the head. The Landmark reader retains pipelined bytes and enforces absolute deadlines. Response validation precedes the first write. The HTTP/1 writer builds a single contiguous message and caches the formatted date for one second on the loop.

The HTTP/1 decoder starts with an `HttpMessage` so existing native accessors can read the completed descriptor without a cast to the larger decoder. Chunk state, remaining bytes and framing limits stay private to HTTP/1. HTTP/2 stores stream identity and interim response state on the stream and allocates just the message descriptor in the stream arena. Only an HTTP/1 decoder may be passed to `lm_http_feed`.

At handoff, Landmark captures the method, target, body, protocol, persistence flag and field arrays. Their descriptors reference arena storage, never a reusable network buffer. The parser handle stays out of application callbacks. The request cache belongs to the exchange or stream job, and each successfully materialized index is shared by copies of that request.

`src/io/http2.c` uses libnghttp2 1.64 or later for frame processing, HPACK and flow control. Meson includes the adapter when that dependency is present. The provider has no socket access. Native callbacks populate one region per stream. Dispatch attaches that region to a short-lived handler task. A reset requests cancellation before dropping the provider reference. The handler's region edge protects its input until cleanup completes. A single Landmark writer coalesces small frames and copies provider output before suspending. The next read cannot overwrite input while the session owner is processing a batch.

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
- `lmk_uv_timer_start`
- `lmk_uv_timer_next`
- `lmk_uv_timer_wait`
- `lmk_uv_timer_stop`
- `lmk_uv_signal_new`
- `lmk_uv_signal_wait`
- `lmk_uv_signal_stop`

### DNS
- `lmk_uv_getaddrinfo`
- `lmk_uv_getnameinfo`
- `lmk_uv_freeaddrinfo`
- `lmk_uv_stdin_read`

---

## High-Level API Reference

The high-level APIs (`landmark_console`, `landmark_dns`, `landmark_fs`, `landmark_tcp`, `landmark_udp`) hide libuv
boilerplate and wire lifetime safety in automatically.  Include the corresponding header and link
against `lmk_rt`.

### `landmark_console.h` — Console I/O

When stdout or stderr points to a regular file, the fire-and-forget path copies each buffer and queues `uv_fs_write` on the owner loop. It finishes partial writes before starting the next buffer. This preserves call order across split lines and newlines. The native timer test checks both a pipe and a redirected file.

| Function                                                          | Description                                                                                                                    |
|-------------------------------------------------------------------|--------------------------------------------------------------------------------------------------------------------------------|
| `lmk_console_print(thread, text, len)`                            | Fire-and-forget write to stdout; stream is lazy-opened and closed after the write completes.                                   |
| `lmk_console_println(thread, text, len)`                          | Same as `print` with a trailing newline.                                                                                       |
| `lmk_console_eprint(thread, text, len)`                           | Fire-and-forget write to stderr; stream is lazy-opened and closed after completion.                                            |
| `lmk_console_write_async(lifetime, thread, ctx, buf, use_stderr)` | Async write with ref-counted lazy stdout/stderr reuse and close-on-zero semantics.                                             |
| `lmk_console_read_async(lifetime, thread, ctx, task, buf)`        | Async single-shot stdin read with exclusive access; busy collisions raise `ERR_STREAM_BUSY` and stdin is closed on completion. |

**Fire-and-forget snippet** (from `examples/console_streaming/`):
```c
lmk_console_println(env->thread, "Hello, Landmark!", 16);
```

**Async read snippet**:
```c
lmk_IoBuffer* buf = lmk_io_buffer_new(local, 1024);
lmk_UvRequest* req = lmk_console_read_async(local, env->thread, ctx, task, buf);
task->state = lmk_TaskBlocked;  // suspend until read completes
// ... on next invocation: buf->length holds bytes read
```

---

### `landmark_dns.h` — DNS Resolution

| Function                                                             | Description                                                  |
|----------------------------------------------------------------------|--------------------------------------------------------------|
| `lmk_dns_resolve(lifetime, thread, ctx, task, host, service, hints)` | Async `getaddrinfo`; returns `lmk_UvRequest*`.               |
| `lmk_dns_reverse(lifetime, thread, ctx, task, addr, flags)`          | Async `getnameinfo` (reverse lookup).                        |
| `lmk_dns_free_result(addrinfo*)`                                     | Release the `struct addrinfo` list from a completed resolve. |
| `lmk_dns_first_ipv4(result, buf, len)`                               | Extract the first IPv4 address as a dotted-decimal string.   |
| `lmk_dns_first_ipv6(result, buf, len)`                               | Extract the first IPv6 address.                              |

**Snippet** (from `examples/dns_resolution/`):
```c
lmk_UvRequest* req = lmk_dns_resolve(local, env->thread, ctx, task,
                                       "example.com", "80", &hints);
task->state = lmk_TaskBlocked;
// ... on resume:
struct addrinfo* result = lmk_uv_request_pointer(req);
char ip[INET_ADDRSTRLEN];
lmk_dns_first_ipv4(result, ip, sizeof(ip));
lmk_dns_free_result(result);
```

---

### `landmark_fs.h` — Filesystem

| Function                                                      | Description                                                  |
|---------------------------------------------------------------|--------------------------------------------------------------|
| `lmk_fs_open(lifetime, thread, ctx, task, path, flags, mode)` | Async file open; result fd via `lmk_uv_request_result`.      |
| `lmk_fs_read(lifetime, thread, ctx, task, fd, buf, offset)`   | Async read; `buf->length` set on completion.                 |
| `lmk_fs_write(lifetime, thread, ctx, task, fd, buf, offset)`  | Async write.                                                 |
| `lmk_fs_close(lifetime, thread, ctx, task, fd)`               | Async close.                                                 |
| `lmk_fs_stat(lifetime, thread, ctx, task, path)`              | Async stat; `uv_stat_t*` via `lmk_uv_request_pointer`.       |
| `lmk_fs_scandir(lifetime, thread, ctx, task, path, flags)`    | Async directory scan; iterate with `lmk_uv_fs_scandir_next`. |
| `lmk_fs_watch(lifetime, thread, ctx, task, path, flags)`      | Single-shot filesystem change event.                         |

---

### `landmark_tcp.h` — TCP Networking

| Function                                                                     | Description                                              |
|------------------------------------------------------------------------------|----------------------------------------------------------|
| `lmk_tcp_new(lifetime, thread, ctx)`                                         | Create and init a TCP handle (`uv_tcp_init` equivalent). |
| `lmk_tcp_listen(server, ip, port, backlog)`                                  | Bind + listen in one call. Returns `0` or UV error code. |
| `lmk_tcp_accept_async(lifetime, thread, ctx, task, server, client, backlog)` | Wait for the next incoming connection.                   |
| `lmk_tcp_connect_async(lifetime, thread, ctx, task, tcp, ip, port)`          | Outbound connection with automatic address parsing.      |
| `lmk_tcp_read_async(lifetime, thread, ctx, task, tcp, buf)`                  | Receive data; `buf->length` set on completion.           |
| `lmk_tcp_write_async(lifetime, thread, ctx, task, tcp, buf)`                 | Send data.                                               |
| `lmk_tcp_close(tcp)`                                                         | Cancel pending requests and close the OS socket.         |

**Echo server snippet** (from `examples/tcp_echo_server/`):
```c
lmk_UvTcp* server = lmk_tcp_new(lifetime, env->thread, ctx);
lmk_tcp_listen(server, "0.0.0.0", 9000, 128);

// In accept loop task:
lmk_UvTcp* client = lmk_tcp_new(lifetime, env->thread, ctx);
lmk_UvRequest* req = lmk_tcp_accept_async(lifetime, env->thread, ctx,
                                            task, server, client, 128);
task->state = lmk_TaskBlocked;

// In echo task (on resume):
lmk_UvRequest* readReq = lmk_tcp_read_async(lifetime, env->thread, ctx,
                                              task, client, buffer);
```

---

### `landmark_udp.h` — UDP Networking

| Function                                                                               | Description                                                                |
|----------------------------------------------------------------------------------------|----------------------------------------------------------------------------|
| `lmk_udp_new(lifetime, thread, ctx)`                                                   | Create/init a UDP handle (`uv_udp_init` equivalent).                       |
| `lmk_udp_bind(udp, ip, port, flags)`                                                   | Bind to local address with IPv4/IPv6 parsing.                              |
| `lmk_udp_connect(udp, ip, port)`                                                       | Optional connected-UDP peer binding.                                       |
| `lmk_udp_send_async(...)` / `lmk_udp_send_to_async(...)`                               | Async datagram send with task resumption support.                          |
| `lmk_udp_recv_async(...)`                                                              | Receive into a caller-provided arena IoBuffer.                             |
| `lmk_udp_recv_alloc_async(thread, ctx, task, udp, cap, flags, &buf)`                   | Allocates receive buffer from `ctx.localLifetime` and awaits one datagram. |
| `lmk_udp_request_source_ip(req, out, len)` / `lmk_udp_request_source_port(req, &port)` | Decode source endpoint from completed receive request metadata.            |
| `lmk_udp_close(udp)`                                                                   | Gracefully close underlying socket handle.                                 |

**Echo snippet** (from `examples/udp_echo_server/`):
```c
lmk_IoBuffer* recvBuf = NULL;
lmk_UvRequest* recvReq = lmk_udp_recv_alloc_async(
    env->thread, ctx, task, udp, 4096, 0, &recvBuf);
task->state = lmk_TaskBlocked;

// ... resume after datagram:
lmk_UvRequest* sendReq = lmk_udp_send_to_async(
    lifetime, env->thread, ctx, task, udp, recvBuf,
    (const struct sockaddr*)&recvReq->address);
```

---

## Examples

The `examples/` directory contains complete, compilable projects:

| Directory | Demonstrates |
|---|---|---|
| `examples/console_streaming/` | Fire-and-forget stdout, async stdin read + echo |
| `examples/dns_resolution/` | Async hostname → IPv4/IPv6 resolution |
| `examples/non_blocking_timers/` | **Non-blocking async concurrency: three timers sleeping 300/100/500ms, completing out of order** |
| `examples/tcp_echo_server/` | Multi-client async TCP echo server |
| `examples/udp_echo_server/` | Single-socket async UDP echo server with local-lifetime receive buffers |

Build all examples with the standard Meson commands:
```sh
meson setup build
meson compile -C build
./build/example_console_streaming
./build/example_dns_resolution
./build/example_non_blocking_timers  # out-of-sync timer demo
./build/example_tcp_echo_server      # listens on :9000
./build/example_udp_echo_server      # listens on :9001
```

### Cooperative yield in CPU-bound loops
```c
while (work_remaining) {
  do_some_cpu_work();
  landmark_task_yield();
}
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
