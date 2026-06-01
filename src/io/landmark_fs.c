/*
 * landmark_fs.c — High-level filesystem wrappers.
 */

#include <lmk/landmark_fs.h>

lmk_UvRequest* lmk_fs_open(lmk_Lifetime* lifetime,
                              lmk_Thread*   thread,
                              lmk_Context   ctx,
                              lmk_Task*     task,
                              const char*   path,
                              int           flags,
                              int           mode) {
    /*
     * lmk_uv_fs_open allocates a uv_fs_t inside `lifetime`, starts an async
     * open on the thread pool, and re-enqueues `task` when the OS returns the
     * file descriptor.
     *
     * Raw libuv equivalent:
     *   uv_fs_t req;
     *   uv_fs_open(loop, &req, path, flags, mode, cb);
     *   uv_fs_req_cleanup(&req); // in cb
     */
    return lmk_uv_fs_open(lifetime, thread->runtime, task, ctx,
                            thread->eventLoop, path, flags, mode);
}

lmk_UvRequest* lmk_fs_open_task(lmk_TaskScope scope,
                                const char* path,
                                int flags,
                                int mode) {
    return lmk_fs_open(scope.lifetime, scope.thread, scope.context, scope.task, path, flags, mode);
}

lmk_UvRequest* lmk_fs_close(lmk_Lifetime* lifetime,
                               lmk_Thread*   thread,
                               lmk_Context   ctx,
                               lmk_Task*     task,
                               uv_file       fd) {
    return lmk_uv_fs_close(lifetime, thread->runtime, task, ctx,
                             thread->eventLoop, fd);
}

lmk_UvRequest* lmk_fs_close_task(lmk_TaskScope scope, uv_file fd) {
    return lmk_fs_close(scope.lifetime, scope.thread, scope.context, scope.task, fd);
}

lmk_UvRequest* lmk_fs_read(lmk_Lifetime* lifetime,
                              lmk_Thread*   thread,
                              lmk_Context   ctx,
                              lmk_Task*     task,
                              uv_file       fd,
                              lmk_IoBuffer* buffer,
                              int64_t       offset) {
    return lmk_uv_fs_read(lifetime, thread->runtime, task, ctx,
                            thread->eventLoop, fd, buffer, offset);
}

lmk_UvRequest* lmk_fs_read_task(lmk_TaskScope scope,
                                uv_file fd,
                                lmk_IoBuffer* buffer,
                                int64_t offset) {
    return lmk_fs_read(scope.lifetime, scope.thread, scope.context, scope.task, fd, buffer, offset);
}

lmk_UvRequest* lmk_fs_write(lmk_Lifetime* lifetime,
                               lmk_Thread*   thread,
                               lmk_Context   ctx,
                               lmk_Task*     task,
                               uv_file       fd,
                               lmk_IoBuffer* buffer,
                               int64_t       offset) {
    return lmk_uv_fs_write(lifetime, thread->runtime, task, ctx,
                             thread->eventLoop, fd, buffer, offset);
}

lmk_UvRequest* lmk_fs_write_task(lmk_TaskScope scope,
                                uv_file fd,
                                lmk_IoBuffer* buffer,
                                int64_t offset) {
    return lmk_fs_write(scope.lifetime, scope.thread, scope.context, scope.task, fd, buffer, offset);
}

lmk_UvRequest* lmk_fs_stat(lmk_Lifetime* lifetime,
                              lmk_Thread*   thread,
                              lmk_Context   ctx,
                              lmk_Task*     task,
                              const char*   path) {
    return lmk_uv_fs_stat(lifetime, thread->runtime, task, ctx,
                            thread->eventLoop, path);
}

lmk_UvRequest* lmk_fs_stat_task(lmk_TaskScope scope, const char* path) {
    return lmk_fs_stat(scope.lifetime, scope.thread, scope.context, scope.task, path);
}

lmk_UvRequest* lmk_fs_scandir(lmk_Lifetime* lifetime,
                                 lmk_Thread*   thread,
                                 lmk_Context   ctx,
                                 lmk_Task*     task,
                                 const char*   path,
                                 int           flags) {
    return lmk_uv_fs_scandir(lifetime, thread->runtime, task, ctx,
                               thread->eventLoop, path, flags);
}

lmk_UvRequest* lmk_fs_scandir_task(lmk_TaskScope scope,
                                   const char* path,
                                   int flags) {
    return lmk_fs_scandir(scope.lifetime, scope.thread, scope.context, scope.task, path, flags);
}

lmk_UvRequest* lmk_fs_watch(lmk_Lifetime* lifetime,
                               lmk_Thread*   thread,
                               lmk_Context   ctx,
                               lmk_Task*     task,
                               const char*   path,
                               unsigned int  flags) {
    /*
     * lmk_uv_fs_event_new allocates a uv_fs_event_t wrapper inside `lifetime`.
     * lmk_uv_fs_event_wait starts the watch and binds it to the task.
     *
     * Raw libuv equivalent:
     *   uv_fs_event_t handle;
     *   uv_fs_event_init(loop, &handle);
     *   uv_fs_event_start(&handle, my_cb, path, flags);
     *   // inside my_cb: check filename and events, then stop
     */
    lmk_UvFsEvent* watcher =
        lmk_uv_fs_event_new(lifetime, thread, ctx);
    return lmk_uv_fs_event_wait(lifetime, thread->runtime, task, ctx,
                                  watcher, path, flags);
}

lmk_UvRequest* lmk_fs_watch_task(lmk_TaskScope scope,
                                 const char* path,
                                 unsigned int flags) {
    return lmk_fs_watch(scope.lifetime, scope.thread, scope.context, scope.task, path, flags);
}
