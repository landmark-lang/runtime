#ifndef LMK_LANDMARK_FS_H
#define LMK_LANDMARK_FS_H

/*
 * landmark_fs.h — High-level filesystem API for the Landmark runtime.
 *
 * Wraps the raw lmk_uv_fs_* primitives (which themselves wrap libuv's
 * uv_fs_* family) behind a simplified interface with per-thread event-loop
 * injection and consistent `lmk_Thread*` + `lmk_Context` propagation.
 *
 * Every async operation returns a lmk_UvRequest* compatible with
 * lmk_uv_request_completer so it can be awaited through the cooperative
 * scheduler without blocking the event loop.
 *
 * Lifetime rules
 * --------------
 *   Pass the local or object arena lifetime that frames the current async
 *   function.  The runtime pins that lifetime until the OS callback fires.
 *   IoBuffers passed to read/write must be allocated in `lifetime` (or any
 *   longer-lived arena) so their data pointer survives the async gap.
 *
 * Parallel with libuv
 * -------------------
 *   lmk_fs_open  ≈ uv_fs_open  + uv_fs_req_cleanup
 *   lmk_fs_read  ≈ uv_fs_read  + uv_fs_req_cleanup
 *   lmk_fs_write ≈ uv_fs_write + uv_fs_req_cleanup
 *   lmk_fs_close ≈ uv_fs_close + uv_fs_req_cleanup
 *   lmk_fs_stat  ≈ uv_fs_stat  + uv_fs_req_cleanup
 *   lmk_fs_watch ≈ uv_fs_event_start / uv_fs_event_stop
 */

#include <lmk/const.h>
#include <fcntl.h>

/* -------------------------------------------------------------------------
 * Open / close
 * ---------------------------------------------------------------------- */

/**
 * lmk_fs_open — async file open.
 *
 * @param lifetime  Arena lifetime owning the request.
 * @param thread    Owning thread (event loop + runtime).
 * @param ctx       Parent execution context.
 * @param task      Task to resume on completion; may be null.
 * @param path      Null-terminated file path.
 * @param flags     Open flags (O_RDONLY, O_WRONLY|O_CREAT, …).
 * @param mode      Creation mode bits (e.g. 0644); ignored when flags does
 *                  not include O_CREAT.
 *
 * @return  Pending lmk_UvRequest*.  On success lmk_uv_request_result
 *          returns the file descriptor (uv_file / int).
 */
lmk_UvRequest* lmk_fs_open(lmk_Lifetime* lifetime,
                              lmk_Thread*   thread,
                              lmk_Context   ctx,
                              lmk_Task*     task,
                              const char*   path,
                              int           flags,
                              int           mode);
lmk_UvRequest* lmk_fs_open_task(lmk_TaskScope scope,
                               const char* path,
                               int flags,
                               int mode);

/**
 * lmk_fs_close — async file close.
 *
 * @param fd  File descriptor returned by a completed lmk_fs_open.
 *
 * After this request completes the file descriptor is invalid.
 */
lmk_UvRequest* lmk_fs_close(lmk_Lifetime* lifetime,
                               lmk_Thread*   thread,
                               lmk_Context   ctx,
                               lmk_Task*     task,
                               uv_file       fd);
lmk_UvRequest* lmk_fs_close_task(lmk_TaskScope scope, uv_file fd);

/* -------------------------------------------------------------------------
 * Read / write
 * ---------------------------------------------------------------------- */

/**
 * lmk_fs_read — async file read.
 *
 * Reads up to buffer->capacity bytes from `fd` starting at `offset` (-1 for
 * the current file position).  On completion buffer->length holds the actual
 * bytes read (0 on EOF, negative on error via lmk_uv_request_status).
 *
 * @param buffer  Pre-allocated IoBuffer; must be in `lifetime` or a
 *                longer-lived arena.
 * @param offset  File offset, or -1 to use the current position.
 */
lmk_UvRequest* lmk_fs_read(lmk_Lifetime* lifetime,
                              lmk_Thread*   thread,
                              lmk_Context   ctx,
                              lmk_Task*     task,
                              uv_file       fd,
                              lmk_IoBuffer* buffer,
                              int64_t       offset);
lmk_UvRequest* lmk_fs_read_task(lmk_TaskScope scope,
                               uv_file fd,
                               lmk_IoBuffer* buffer,
                               int64_t offset);

/**
 * lmk_fs_write — async file write.
 *
 * Writes buffer->length bytes from buffer->data to `fd` at `offset`.
 * On completion lmk_uv_request_result holds the bytes actually written.
 */
lmk_UvRequest* lmk_fs_write(lmk_Lifetime* lifetime,
                               lmk_Thread*   thread,
                               lmk_Context   ctx,
                               lmk_Task*     task,
                               uv_file       fd,
                               lmk_IoBuffer* buffer,
                               int64_t       offset);
lmk_UvRequest* lmk_fs_write_task(lmk_TaskScope scope,
                                uv_file fd,
                                lmk_IoBuffer* buffer,
                                int64_t offset);

/* -------------------------------------------------------------------------
 * Metadata
 * ---------------------------------------------------------------------- */

/**
 * lmk_fs_stat — async file stat.
 *
 * On completion lmk_uv_request_pointer returns a const uv_stat_t* with the
 * file metadata.  The pointed-to struct lives inside the request which is
 * arena-backed, so it remains valid as long as `lifetime` is alive.
 */
lmk_UvRequest* lmk_fs_stat(lmk_Lifetime* lifetime,
                              lmk_Thread*   thread,
                              lmk_Context   ctx,
                              lmk_Task*     task,
                              const char*   path);
lmk_UvRequest* lmk_fs_stat_task(lmk_TaskScope scope, const char* path);

/* -------------------------------------------------------------------------
 * Directory listing
 * ---------------------------------------------------------------------- */

/**
 * lmk_fs_scandir — async directory scan.
 *
 * On completion the request holds a scandir context.  Iterate entries with
 * repeated calls to lmk_uv_fs_scandir_next (returns UV_EOF when exhausted).
 *
 * @param flags  0 for default behaviour; UV_FS_SCANDIR_* flags optionally.
 */
lmk_UvRequest* lmk_fs_scandir(lmk_Lifetime* lifetime,
                                 lmk_Thread*   thread,
                                 lmk_Context   ctx,
                                 lmk_Task*     task,
                                 const char*   path,
                                 int           flags);
lmk_UvRequest* lmk_fs_scandir_task(lmk_TaskScope scope,
                                  const char* path,
                                  int flags);

/* -------------------------------------------------------------------------
 * Filesystem event watching
 * ---------------------------------------------------------------------- */

/**
 * lmk_fs_watch — watch a path for filesystem changes (single-shot).
 *
 * Creates a uv_fs_event_t handle, registers it in `lifetime`, and waits for
 * the first change event on `path`.  On completion:
 *   lmk_uv_request_result   → event mask (UV_RENAME | UV_CHANGE)
 *   request->primaryText     → changed filename (arena copy; may be null)
 *
 * To watch continuously, call lmk_fs_watch again after each completion.
 *
 * Parallel with raw libuv
 *   uv_fs_event_init + uv_fs_event_start + callback.
 *   Here the handle is auto-managed inside `lifetime` and the task wake-up
 *   is wired in automatically.
 *
 * @param flags  UV_FS_EVENT_* flags (0 for defaults).
 */
lmk_UvRequest* lmk_fs_watch(lmk_Lifetime* lifetime,
                               lmk_Thread*   thread,
                               lmk_Context   ctx,
                               lmk_Task*     task,
                               const char*   path,
                               unsigned int  flags);
lmk_UvRequest* lmk_fs_watch_task(lmk_TaskScope scope,
                                const char* path,
                                unsigned int flags);

#endif /* LMK_LANDMARK_FS_H */
