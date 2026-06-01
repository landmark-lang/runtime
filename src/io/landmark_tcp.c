/*
 * landmark_tcp.c — High-level TCP wrappers.
 */

#include <lmk/landmark_tcp.h>
#include <string.h>

lmk_UvTcp *lmk_tcp_new(lmk_Lifetime *lifetime, lmk_Thread *thread, lmk_Context ctx) {
    /*
     * lmk_uv_tcp_new calls uv_tcp_init on the thread's event loop and wraps
     * the resulting uv_tcp_t in a lmk_UvHandleBase that tracks lifetime
     * pinning and pending-request linkage.
     *
     * Raw libuv equivalent:
     *   uv_tcp_t handle;
     *   uv_tcp_init(loop, &handle);
     */
    return lmk_uv_tcp_new(lifetime, thread, ctx);
}

int lmk_tcp_listen(lmk_UvTcp *server,
                   const char *ip,
                   int port,
                   int backlog) {
    if (is_undefined(server) || is_undefined(ip)) {
        return UV_EINVAL;
    }

    /*
     * Parse the IP string into a sockaddr.  We try IPv4 first; if that fails
     * we fall through to IPv6.  This mirrors what Node.js does internally.
     *
     * Raw libuv equivalent:
     *   struct sockaddr_in addr;
     *   uv_ip4_addr(ip, port, &addr);
     *   uv_tcp_bind(&server->handle, (struct sockaddr*)&addr, 0);
     *   uv_listen((uv_stream_t*)&server->handle, backlog, connection_cb);
     */
    struct sockaddr_storage addr;
    int err = lmk_io_parse_ip_address(ip, port, &addr);
    if (err != 0) {
        return err;
    }

    err = lmk_uv_tcp_bind(server, (const struct sockaddr *) &addr, 0);
    if (err != 0) {
        return err;
    }

    /*
     * uv_listen registers a connection callback on the server socket.  Here
     * we pass null because lmk_tcp_accept_async installs the real callback
     * when the user is ready to receive the next connection.
     */
    return uv_listen((uv_stream_t *) &server->handle, backlog, null);
}

int lmk_tcp_open_listen(lmk_Lifetime* lifetime,
                        lmk_Thread* thread,
                        lmk_Context ctx,
                        lmk_UvTcp** out_server,
                        const char* ip,
                        int port,
                        int backlog) {
    if (is_undefined(lifetime) || is_undefined(thread) || is_undefined(out_server)) {
        return UV_EINVAL;
    }

    *out_server = null;
    lmk_UvTcp* server = lmk_tcp_new(lifetime, thread, ctx);
    if (is_undefined(server)) {
        return UV_ENOMEM;
    }

    int status = lmk_tcp_listen(server, ip, port, backlog);
    if (status != 0) {
        return status;
    }

    *out_server = server;
    return 0;
}

lmk_UvRequest *lmk_tcp_accept_async(lmk_Lifetime *lifetime,
                                    lmk_Thread *thread,
                                    lmk_Context ctx,
                                    lmk_Task *task,
                                    lmk_UvTcp *server,
                                    lmk_UvTcp *client,
                                    int backlog) {
    /*
     * lmk_uv_tcp_accept does two things:
     *   1. Calls uv_listen on `server` (if backlog > 0) to enable the OS
     *      accept queue.
     *   2. Sets server->base.pendingAccept so that when a connection arrives
     *      the internal __lmk_uv_on_connection callback calls uv_accept,
     *      fills `client`, and re-enqueues `task`.
     *
     * This mirrors the raw libuv pattern where the connection callback calls
     * uv_accept(server, client), but hides the callback registration.
     */
    return lmk_uv_tcp_accept(lifetime, thread->runtime, task, ctx,
                             server, client, backlog);
}

lmk_UvRequest* lmk_tcp_accept(lmk_TaskScope scope,
                              lmk_UvTcp* server,
                              lmk_UvTcp* client,
                              int backlog) {
    return lmk_tcp_accept_async(scope.lifetime, scope.thread, scope.context, scope.task, server, client, backlog);
}

lmk_UvRequest *lmk_tcp_connect_async(lmk_Lifetime *lifetime,
                                    lmk_Thread *thread,
                                    lmk_Context ctx,
                                    lmk_Task *task,
                                    lmk_UvTcp *tcp,
                                    const char *ip,
                                    int port) {
    struct sockaddr_storage addr;
    memset(&addr, 0, sizeof(addr));
    int err = lmk_io_parse_ip_address(ip, port, &addr);
    if (err != 0) {
        /*
         * Preserve historical behavior: return a failed request object
         * instead of null so callers can still inspect completion status.
         */
        return lmk_uv_tcp_connect(lifetime, thread->runtime, task, ctx,
                                  tcp, (const struct sockaddr *) &addr);
    }

    return lmk_uv_tcp_connect(lifetime, thread->runtime, task, ctx,
                              tcp, (const struct sockaddr *) &addr);
}

lmk_UvRequest* lmk_tcp_connect(lmk_TaskScope scope,
                              lmk_UvTcp* tcp,
                              const char* ip,
                              int port) {
    return lmk_tcp_connect_async(scope.lifetime, scope.thread, scope.context, scope.task, tcp, ip, port);
}

lmk_UvRequest *lmk_tcp_read_async(lmk_Lifetime *lifetime,
                                  lmk_Thread *thread,
                                  lmk_Context ctx,
                                  lmk_Task *task,
                                  lmk_UvTcp *tcp,
                                  lmk_IoBuffer *buffer) {
    /*
     * lmk_uv_stream_read calls uv_read_start on the underlying uv_tcp_t.
     * The alloc callback draws from `buffer->data` (already arena-backed),
     * and the read callback stops reading, sets buffer->length, then wakes
     * the task.
     *
     * Raw libuv equivalent:
     *   uv_read_start((uv_stream_t*)handle, my_alloc_cb, my_read_cb);
     */
    return lmk_uv_stream_read(lifetime, thread->runtime, task, ctx,
                              (uv_stream_t *) &tcp->handle, buffer);
}

lmk_UvRequest* lmk_tcp_read(lmk_TaskScope scope,
                            lmk_UvTcp* tcp,
                            lmk_IoBuffer* buffer) {
    return lmk_tcp_read_async(scope.lifetime, scope.thread, scope.context, scope.task, tcp, buffer);
}

lmk_UvRequest *lmk_tcp_write_async(lmk_Lifetime *lifetime,
                                   lmk_Thread *thread,
                                   lmk_Context ctx,
                                   lmk_Task *task,
                                   lmk_UvTcp *tcp,
                                   lmk_IoBuffer *buffer) {
    return lmk_uv_stream_write(lifetime, thread->runtime, task, ctx,
                               (uv_stream_t *) &tcp->handle, buffer);
}

lmk_UvRequest* lmk_tcp_write(lmk_TaskScope scope,
                             lmk_UvTcp* tcp,
                             lmk_IoBuffer* buffer) {
    return lmk_tcp_write_async(scope.lifetime, scope.thread, scope.context, scope.task, tcp, buffer);
}

int lmk_tcp_close(lmk_UvTcp *tcp) {
    if (is_undefined(tcp)) {
        return UV_EINVAL;
    }
    return lmk_uv_handle_close(&tcp->base);
}
