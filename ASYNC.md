# Libuv Task Execution Architecture

This document provides a comprehensive breakdown of all tasks processed by `libuv` and the specific thread(s) utilized
for their execution.

`libuv` relies on two primary mechanisms for handling asynchronous tasks: **OS-native asynchronous I/O** (which executes
entirely on the Main Event Loop Thread with zero extra thread overhead) and an **internal Worker Thread Pool** (used to
offload blocking or heavy computations).

---

## Complete Task and Thread Allocation Table

| Task Category        | Specific Operation / Handle                    | Main Event Loop Thread |  Worker Thread Pool   |
|:---------------------|:-----------------------------------------------|:----------------------:|:---------------------:|
| **Network I/O**      | TCP Sockets (`uv_tcp_t`)                       |         **X**          |                       |
|                      | UDP Sockets (`uv_udp_t`)                       |         **X**          |                       |
|                      | HTTP / WebSocket Connections                   |         **X**          |                       |
| **Timers & Signals** | `setTimeout` / `setInterval` (`uv_timer_t`)    |         **X**          |                       |
|                      | OS Signals (`uv_signal_t` e.g., `SIGINT`)      |         **X**          |                       |
| **Inter-Process**    | Child Processes (`uv_process_t`)               |         **X**          |                       |
|                      | Named Pipes / IPC (`uv_pipe_t`)                |         **X**          |                       |
| **Terminal (TTY)**   | TTY Read / Write (UNIX)                        |         **X**          |                       |
|                      | TTY Read / Write (Windows)                     |                        |  **X** *(Emulated)*   |
| **File System**      | File operations (Read, Write, Open, Close)     |                        |         **X**         |
|                      | Native File Watcher (`uv_fs_event_t`)          |         **X**          |                       |
|                      | Poll File Watcher (`uv_fs_poll_t`)             |                        | **X** *(Runs `stat`)* |
| **DNS Resolution**   | `uv_getaddrinfo` / `uv_getnameinfo`            |                        |         **X**         |
|                      | Asynchronous DNS (via `c-ares`)                |         **X**          |                       |
| **CPU / Heavy Math** | Cryptography (e.g., `crypto.pbkdf2`, `scrypt`) |                        |         **X**         |
|                      | Compression / Decompression (e.g., `zlib`)     |                        |         **X**         |
| **User Custom**      | Custom C++ Addon tasks (`uv_queue_work`)       |                        |         **X**         |

---

## Key Execution Mechanics

### 1. Main Event Loop Thread

The core engine of `libuv`. It uses OS-native asynchronous multiplexing interfaces—such as `epoll` (Linux), `kqueue` (
macOS/BSD), or Windows IOCP ports—to monitor handles. When the operating system signals that a socket has incoming data
or a timer fires, the main thread executes the associated JavaScript or C++ callback directly.

### 2. Internal Worker Thread Pool

If a task has no non-blocking native OS equivalent (like standard file system I/O) or requires high CPU processing (like
cryptography), `libuv` pushes the work onto its internal queue.

* **Default Pool Size:** 4 worker threads.
* **Maximum Pool Size:** 1,024 worker threads.
* **Configuration:** Can be changed before application startup using the `Environment.setThreadPoolSize()` function in
  Landmark or the `UV_THREADPOOL_SIZE` environment variable (e.g., `UV_THREADPOOL_SIZE=64 ./my-lmk-app`).

---

## Critical Performance Reminders

* **Event Loop Blocking:** While file operations and DNS queries are offloaded to background threads to keep your
  application responsive, any long-running synchronous calculation written directly in your main program (e.g., a
  massive
  `for` loop or parsing a multi-gigabyte file) will freeze the Main Event Loop Thread, completely stalling
  network throughput and timers.
* **Thread Pool Starvation:** Because the thread pool defaults to 4 threads, performing 5 concurrent file reads or 5
  crypto operations simultaneously means the 5th task must wait in a queue until one of the first 4 finishes. Scale
  `UV_THREADPOOL_SIZE` accordingly for I/O-heavy workloads.

## Landmark coordination and workers

The cooperative scheduler and libuv worker pool have different ownership rules. A generated `await` parks the current resumable task. Foreign producers may submit through the synchronized enqueue API. Only the loop thread drives its libuv handles and mutates result lists, cancellation bindings and roots. The scheduler returns to libuv at cooperative checkpoints after approximately one millisecond or when the dispatch budget runs out. A synchronous foreign call can delay the next checkpoint. A completion listener runs after the producer has finished cleanup. It may request cancellation of another task but cannot suspend.

- `src/task/context.c` saves the calling convention's nonvolatile registers on a switch. ARM64 saves the link register in the context record. System V x86-64 leaves the return address on the suspended stack. The scheduler pairs sanitizer hooks around every switch and initializes a new entry point before reusing a completed stack. Native switches share the loop thread's signal mask.
- `src/task/result.c` separates reserving a result from starting its producer. A queued group child can be cancelled before it has a stack. Only one path publishes its result and releases its pin.
- `src/task/coordination.c` implements bounded groups, cancellation sources, task deadlines and FIFO mutex handoff. A cancelled join still runs its drain. A normal await never gives the waiter ownership of a shared dependency.
- `src/task/worker.c` submits isolated work with `uv_queue_work`. The loop retains the input arena while the worker reads a private copy. Scalar output remains private until the after-work callback. Only the owning loop changes arena dependencies. Workers access shared data through atomic integers and mutex-protected channel buffers.
- If `uv_cancel` finds an already running worker, its next loop checkpoint observes an atomic request. Both successful and cancelled jobs resume through the same after-work callback. The loop releases native buffers after resumption.

The compiler checks isolated bodies in `src/emitter/worker.rs` and the corresponding expression and call lowering paths. The public Landmark interfaces are in the standard library's `async/task.lmk`, `async/group.lmk` and `async/worker.lmk`.
