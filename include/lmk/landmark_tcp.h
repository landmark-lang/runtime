#ifndef LMK_LANDMARK_TCP_H
#define LMK_LANDMARK_TCP_H

/*
 * landmark_tcp.h — High-level TCP networking API for the Landmark runtime.
 *
 * Wraps the raw lmk_uv_tcp_* / lmk_uv_stream_* primitives behind a
 * developer-friendly interface.  Key improvements over raw usage:
 *
 *   1. lmk_tcp_listen combines uv_tcp_bind + uv_listen in one call.
 *   2. Address parsing (IP + port → struct sockaddr) is handled internally.
 *   3. Client allocation and accept are paired automatically.
 *   4. All async operations return lmk_UvRequest* compatible with the
 *      lmk_Completer / task scheduler.
 *
 * Lifetime rules
 * --------------
 *   lmk_UvTcp handles are allocated in the caller-supplied `lifetime`.
 *   IoBuffers for read/write must also live in `lifetime` (or longer).
 *   The runtime pins `lifetime` during each async operation.
 *   Call lmk_tcp_close when done to release the underlying OS socket;
 *   the lmk_UvTcp struct itself is freed at lifetime teardown.
 *
 * Parallel with libuv
 * -------------------
 *   lmk_tcp_new          ≈ uv_tcp_init
 *   lmk_tcp_listen       ≈ uv_tcp_bind + uv_listen
 *   lmk_tcp_accept_async ≈ uv_accept inside the connection callback
 *   lmk_tcp_connect_async≈ uv_tcp_connect
 *   lmk_tcp_read_async   ≈ uv_read_start
 *   lmk_tcp_write_async  ≈ uv_write
 *   lmk_tcp_close        ≈ uv_close
 */

#include <lmk/const.h>

/* -------------------------------------------------------------------------
 * Handle creation
 * ---------------------------------------------------------------------- */

/**
 * lmk_tcp_new — allocate and initialise a TCP handle.
 *
 * Equivalent to uv_tcp_init: registers the handle with the thread's event
 * loop and prepares it for bind/connect/listen operations.
 *
 * @param lifetime  Arena lifetime owning the handle (and all pending requests).
 * @param thread    Owning thread (provides event loop + runtime scheduler).
 * @param ctx       Parent execution context for lifetime tracing.
 *
 * @return  A pointer to a new lmk_UvTcp.  Check
 *          atomic_load(&handle->base.open) for initialisation failures.
 */
lmk_UvTcp* lmk_tcp_new(lmk_Lifetime* lifetime,
                          lmk_Thread*   thread,
                          lmk_Context   ctx);

/**
 * Allocate a server handle and start listening in one call.
 */
int lmk_tcp_open_listen(lmk_Lifetime* lifetime,
                        lmk_Thread* thread,
                        lmk_Context ctx,
                        lmk_UvTcp** out_server,
                        const char* ip,
                        int port,
                        int backlog);

/* -------------------------------------------------------------------------
 * Server-side helpers
 * ---------------------------------------------------------------------- */

/**
 * lmk_tcp_listen — bind an address and start listening for connections.
 *
 * This convenience wrapper combines uv_tcp_bind and uv_listen so a server
 * can be brought up with a single call.  The `accept_async` function is then
 * used to wait for each incoming client.
 *
 * @param server   Initialised server handle (from lmk_tcp_new).
 * @param ip       Null-terminated IPv4 or IPv6 address string
 *                 (e.g. "0.0.0.0" or "::").
 * @param port     Port number (1–65535).
 * @param backlog  Listen queue depth (128 is a common default).
 *
 * @return  0 on success, a negative UV_E* error code on failure.
 */
int lmk_tcp_listen(lmk_UvTcp*  server,
                     const char* ip,
                     int         port,
                     int         backlog);

/**
 * lmk_tcp_accept_async — wait for and accept one incoming connection.
 *
 * Allocates a new lmk_UvTcp for the client in `lifetime`, starts listening
 * (via uv_listen) if not already done, and resumes `task` once a client
 * connects.  On completion the new client handle is stored at *out_client.
 *
 * Parallel with raw libuv
 *   In raw libuv you provide a uv_connection_cb to uv_listen; inside that
 *   callback you call uv_accept.  Here that callback is generated
 *   automatically and the task-wake-up is wired in transparently.
 *
 * @param out_client  Set to the accepted client handle on success; unchanged
 *                    on failure.  The pointed-to lmk_UvTcp* must be a valid
 *                    handle pre-allocated via lmk_tcp_new.
 * @param backlog     Accept queue depth forwarded to uv_listen.
 *
 * @return  Pending lmk_UvRequest*.  lmk_uv_request_status < 0 on error.
 */
lmk_UvRequest* lmk_tcp_accept_async(lmk_Lifetime* lifetime,
                                       lmk_Thread*   thread,
                                       lmk_Context   ctx,
                                       lmk_Task*     task,
                                       lmk_UvTcp*    server,
                                       lmk_UvTcp*    client,
                                       int           backlog);
lmk_UvRequest* lmk_tcp_accept(lmk_TaskScope scope,
                              lmk_UvTcp* server,
                              lmk_UvTcp* client,
                              int backlog);

/* -------------------------------------------------------------------------
 * Client-side helpers
 * ---------------------------------------------------------------------- */

/**
 * lmk_tcp_connect_async — initiate an outbound TCP connection.
 *
 * Parses `ip` and `port` into a sockaddr and calls uv_tcp_connect.  Resumes
 * `task` when the three-way handshake completes (or fails).
 *
 * @param ip    Null-terminated IPv4 or IPv6 address string of the peer.
 * @param port  Destination port.
 *
 * @return  Pending lmk_UvRequest*.
 */
lmk_UvRequest* lmk_tcp_connect_async(lmk_Lifetime* lifetime,
                                        lmk_Thread*   thread,
                                        lmk_Context   ctx,
                                        lmk_Task*     task,
                                        lmk_UvTcp*    tcp,
                                        const char*   ip,
                                        int           port);
lmk_UvRequest* lmk_tcp_connect(lmk_TaskScope scope,
                               lmk_UvTcp* tcp,
                               const char* ip,
                               int port);

/* -------------------------------------------------------------------------
 * Data transfer
 * ---------------------------------------------------------------------- */

/**
 * lmk_tcp_read_async — receive data from a connected TCP stream.
 *
 * Starts uv_read_start on `tcp`.  When data arrives buffer->length is set to
 * the byte count and `task` is resumed.
 *
 * @param buffer  Pre-allocated IoBuffer in `lifetime`; capacity determines
 *                the maximum read size.
 */
lmk_UvRequest* lmk_tcp_read_async(lmk_Lifetime* lifetime,
                                     lmk_Thread*   thread,
                                     lmk_Context   ctx,
                                     lmk_Task*     task,
                                     lmk_UvTcp*    tcp,
                                     lmk_IoBuffer* buffer);
lmk_UvRequest* lmk_tcp_read(lmk_TaskScope scope,
                            lmk_UvTcp* tcp,
                            lmk_IoBuffer* buffer);

/**
 * lmk_tcp_write_async — send data over a connected TCP stream.
 *
 * Issues uv_write with the contents of `buffer` (buffer->length bytes).
 * `task` is resumed once the OS confirms the write (not necessarily delivery
 * to the remote peer).
 */
lmk_UvRequest* lmk_tcp_write_async(lmk_Lifetime* lifetime,
                                      lmk_Thread*   thread,
                                      lmk_Context   ctx,
                                      lmk_Task*     task,
                                      lmk_UvTcp*    tcp,
                                      lmk_IoBuffer* buffer);
lmk_UvRequest* lmk_tcp_write(lmk_TaskScope scope,
                             lmk_UvTcp* tcp,
                             lmk_IoBuffer* buffer);

/* -------------------------------------------------------------------------
 * Teardown
 * ---------------------------------------------------------------------- */

/**
 * lmk_tcp_close — initiate graceful shutdown of a TCP handle.
 *
 * Cancels any pending read/accept/event requests on the handle and calls
 * uv_close.  The OS socket is released once the close callback fires.
 * The lmk_UvTcp struct itself lives until `lifetime` is freed.
 *
 * @return  0 on success, UV_EINVAL if handle is null or already closing.
 */
int lmk_tcp_close(lmk_UvTcp* tcp);

#endif /* LMK_LANDMARK_TCP_H */
