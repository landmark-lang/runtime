#ifndef LMK_LANDMARK_CONSOLE_H
#define LMK_LANDMARK_CONSOLE_H

/*
 * landmark_console.h — High-level console I/O API for the Landmark runtime.
 *
 * This header exposes elegant, safe wrappers around the raw libuv TTY
 * machinery.  The lower-level functions (lmk_io_printStdout, etc.) require
 * callers to manage lmk_String lifetimes; these wrappers handle that
 * automatically by:
 *
 *   - Copying text data into static-lifetime memory for fire-and-forget writes
 *     (lmk_console_print / lmk_console_println / lmk_console_eprint).
 *   - Returning a lmk_UvRequest* for async writes / reads so the caller can
 *     attach a lmk_Completer and "await" the operation using the runtime's
 *     cooperative scheduler.
 *
 * Lifetime rules
 * --------------
 *   fire-and-forget functions: no lifetime required; data is copied
 *     internally and lives until the write callback fires.
 *   _async functions: the caller must supply a `lifetime` that lives at least
 *     as long as the I/O operation.  Pass the local or object lifetime that
 *     encloses the current async frame.  The runtime pins it automatically.
 *
 * Parallel with libuv
 * -------------------
 *   lmk_console_print     ≈ uv_write to stdout with self-managed buffer
 *   lmk_console_read_async ≈ uv_read_start on stdin → task resumption
 */

#include <lmk/const.h>

/* -------------------------------------------------------------------------
 * Fire-and-forget writes (no lifetime / task required)
 * ---------------------------------------------------------------------- */

/**
 * lmk_console_print — write `length` bytes of `text` to stdout.
 *
 * @param thread  The owning thread (provides the stdout handle and runtime).
 * @param text    UTF-8 text to write; must be valid for the duration of this
 *                call (it is copied before returning).
 * @param length  Byte length of `text`.
 *
 * The write is async under the hood: libuv schedules it and the copy is freed
 * once the OS confirms delivery.  The function returns immediately.
 */
void lmk_console_print(lmk_Thread* thread, const char* text, size_t length);

/**
 * lmk_console_println — like lmk_console_print but appends a newline ('\n').
 *
 * Internally issues two sequential uv_write calls: one for the text and one
 * for the newline byte, both backed by copies in static arena memory.
 */
void lmk_console_println(lmk_Thread* thread, const char* text, size_t length);

/**
 * lmk_console_eprint — write `length` bytes of `text` to stderr.
 *
 * Identical to lmk_console_print but targets the thread's stderr TTY handle.
 */
void lmk_console_eprint(lmk_Thread* thread, const char* text, size_t length);

/* -------------------------------------------------------------------------
 * Async writes (arena-safe, Completer-compatible)
 * ---------------------------------------------------------------------- */

/**
 * lmk_console_write_async — async write of an IoBuffer to stdout or stderr.
 *
 * Unlike the fire-and-forget variants, this function integrates with the
 * runtime's cooperative scheduler.  The returned lmk_UvRequest* can be
 * wrapped in a lmk_Completer via lmk_uv_request_completer and then spawned
 * as a task so execution resumes after the write finishes.
 *
 * Parallel with raw libuv
 *   Without this wrapper you would call uv_write directly and manage the
 *   uv_write_t request, callback, and lifetime pinning yourself.  This
 *   function handles all of that through lmk_uv_stream_write.
 *
 * @param lifetime   Arena lifetime that owns the request.  Pinned for the
 *                   duration of the write.
 * @param thread     Owning thread; provides stdout/stderr handle + runtime.
 * @param ctx        Parent execution context for structured stack traces.
 * @param buffer     Pre-filled IoBuffer to write.  Must be allocated in
 *                   `lifetime` (or any longer-lived lifetime) so its data
 *                   remains valid until the write completes.
 * @param use_stderr If non-zero, writes to stderr; otherwise stdout.
 *
 * @return           A pending lmk_UvRequest*.  Check lmk_uv_request_status
 *                   after awaiting for the OS-level error code.
 */
lmk_UvRequest* lmk_console_write_async(lmk_Lifetime* lifetime,
                                         lmk_Thread*   thread,
                                         lmk_Context   ctx,
                                         lmk_IoBuffer* buffer,
                                         int           use_stderr);

/* -------------------------------------------------------------------------
 * Async stdin read (arena-safe, Completer-compatible)
 * ---------------------------------------------------------------------- */

/**
 * lmk_console_read_async — async single-shot read from stdin.
 *
 * Issues a single uv_read_start on the thread's stdin TTY.  When data
 * arrives (up to buffer->capacity bytes), the IoBuffer is filled and the
 * supplied task is re-enqueued on its runtime scheduler so execution
 * continues.
 *
 * Parallel with raw libuv
 *   Raw usage: uv_read_start(stdin, alloc_cb, read_cb) + manual task
 *   resumption inside read_cb.  This function hides the alloc/read callback
 *   setup and the task wake-up behind a clean async interface.
 *
 * @param lifetime   Arena lifetime owning the internal request and base
 *                   handle state.  Must outlive the read operation.
 * @param thread     Owning thread (stdin handle + runtime scheduler).
 * @param ctx        Parent execution context.
 * @param task       Task to resume when data arrives.  Pass the currently
 *                   executing task so it is suspended at this call site and
 *                   woken up exactly once.
 * @param buffer     Pre-allocated IoBuffer (capacity bytes available).
 *                   On completion buffer->length holds the bytes read.
 *
 * @return           A pending lmk_UvRequest*.  status < 0 on read error,
 *                   result == bytes read on success.
 */
lmk_UvRequest* lmk_console_read_async(lmk_Lifetime* lifetime,
                                        lmk_Thread*   thread,
                                        lmk_Context   ctx,
                                        lmk_Task*     task,
                                        lmk_IoBuffer* buffer);

#endif /* LMK_LANDMARK_CONSOLE_H */
