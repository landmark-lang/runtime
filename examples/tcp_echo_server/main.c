/*
 * examples/tcp_echo_server/main.c
 *
 * TUTORIAL: TCP Echo Server with the Landmark Runtime
 * ====================================================
 *
 * This example builds a fully async TCP echo server on port 9000.  For each
 * connecting client we:
 *
 *   1. Accept the connection into a new lmk_UvTcp handle.
 *   2. Read data from the client into an arena-backed IoBuffer.
 *   3. Write the same data back (echo).
 *   4. Loop until the client disconnects (EOF / read error).
 *   5. Close the client handle and clean up the per-client lifetime.
 *
 * LANDMARK vs RAW LIBUV
 * ---------------------
 * In raw libuv a minimal echo server requires:
 *   - uv_tcp_init + uv_tcp_bind + uv_listen
 *   - A connection_cb that calls uv_accept and starts uv_read_start
 *   - An alloc_cb that provides buffers
 *   - A read_cb that calls uv_write
 *   - A write_cb that optionally calls uv_close
 *   - Manual memory management for every write_t
 *
 * With the lmk_tcp_* API the scaffolding collapses to per-task logic.
 * lmk_tcp_accept_async, lmk_tcp_read_async, and lmk_tcp_write_async each
 * return a lmk_UvRequest* so the task can "block" on one at a time and
 * resume naturally when the OS delivers results.
 *
 * EXECUTION FLOW
 * --------------
 *   lmk_main
 *     └── spawn accept_loop_task_cb
 *           ├── [blocked] lmk_tcp_accept_async
 *           ├── [resumed] spawn echo_task_cb for new client
 *           └── loop back to accept next
 *
 *   echo_task_cb (one per connected client)
 *     ├── [blocked] lmk_tcp_read_async
 *     ├── [resumed] if data: lmk_tcp_write_async → loop
 *     └── [resumed] if EOF / error: close client, complete
 */

#include <lmk/const.h>
#include <lmk/landmark_console.h>
#include <lmk/landmark_tcp.h>
#include <string.h>

#define SERVER_IP   "0.0.0.0"
#define SERVER_PORT 9000
#define BACKLOG     128
#define BUF_SIZE    4096

/* -------------------------------------------------------------------------
 * Per-client echo task
 * ---------------------------------------------------------------------- */

typedef enum {
    ECHO_STATE_READ = 0,
    ECHO_STATE_WRITE,
} EchoState;

typedef struct {
    lmk_Environment *env;
    lmk_Lifetime *clientLifetime; /* arena lifetime for this connection */
    lmk_UvTcp *client;
    lmk_IoBuffer *buffer;
    lmk_UvRequest *pendingReq;
    EchoState state;
} EchoClientData;

static void echo_task_cb(lmk_Task *task, void *raw) {
    EchoClientData *d = (EchoClientData *) raw;
    lmk_Context ctx = {0};
    ctx.staticLifetime = __static;
    ctx.localLifetime = d->clientLifetime;

    switch (d->state) {
        case ECHO_STATE_READ:
            /* ----------------------------------------------------------------
             * Issue an async read on the client socket.
             *
             * lmk_tcp_read_async calls uv_read_start.  The alloc callback draws
             * from buffer->data (arena-backed), and the read callback stops
             * reading, sets buffer->length, then re-enqueues this task.
             *
             * The equivalent raw libuv call would be:
             *   uv_read_start((uv_stream_t*)client_handle, alloc_cb, read_cb);
             * ---------------------------------------------------------------- */
            lmk_io_buffer_reset(d->buffer);
            d->pendingReq = lmk_tcp_read_async(
                d->clientLifetime, d->env->thread, ctx, task,
                d->client, d->buffer);
            task->state = lmk_TaskBlocked;
            d->state = ECHO_STATE_WRITE;
            return;

        case ECHO_STATE_WRITE: {
            int status = lmk_uv_request_status(d->pendingReq);

            /* UV_EOF or any error → close the connection. */
            if (status < 0 || d->buffer->length == 0) {
                lmk_console_println(d->env->thread,
                                    "Client disconnected.", 20);
                lmk_tcp_close(d->client);
                /*
                 * The client lifetime can now be released.  All arena memory
                 * allocated in `clientLifetime` (buffer data, request structs,
                 * the lmk_UvTcp wrapper) is freed in bulk here.  There is no
                 * individual free required per allocation — this is the arena
                 * advantage.
                 */
                lmk_lifetime_dealloc(d->clientLifetime);
                lmk_task_complete(task);
                return;
            }

            /* ----------------------------------------------------------------
             * Echo: write the received bytes back.
             *
             * lmk_tcp_write_async calls uv_write.  The IoBuffer data pointer
             * is arena-backed in `clientLifetime` which is pinned by the
             * request, so it cannot be freed until the write callback fires.
             *
             * Raw libuv equivalent:
             *   uv_write_t req;
             *   uv_write(&req, stream, &buf, 1, write_cb);
             *   // buffer must outlive write_cb
             * ---------------------------------------------------------------- */
            d->buffer->uv = uv_buf_init(d->buffer->data,
                                        (unsigned int) d->buffer->length);
            d->pendingReq = lmk_tcp_write_async(
                d->clientLifetime, d->env->thread, ctx, task,
                d->client, d->buffer);
            task->state = lmk_TaskBlocked;
            d->state = ECHO_STATE_READ; /* next resume: read again */
            return;
        }
    } /* switch */
}

/* -------------------------------------------------------------------------
 * Accept loop task — runs on the main thread accepting new connections
 * ---------------------------------------------------------------------- */

typedef struct {
    lmk_Environment *env;
    lmk_Lifetime *serverLifetime;
    lmk_UvTcp *server;
    lmk_UvTcp *pendingClient;
    lmk_Lifetime *pendingClientLifetime; /* lifetime for pendingClient */

    lmk_UvRequest *acceptReq;
} AcceptLoopData;

static void accept_loop_task_cb(lmk_Task *task, void *raw) {
    AcceptLoopData *d = (AcceptLoopData *) raw;
    lmk_Context ctx = {0};
    ctx.staticLifetime = __static;
    ctx.localLifetime = d->serverLifetime;

    /* ----------------------------------------------------------------
     * If the accept request completed, handle the new client.
     * ---------------------------------------------------------------- */
    if (is_not_undefined(d->acceptReq) &&
        lmk_uv_request_is_complete(d->acceptReq)) {
        int status = lmk_uv_request_status(d->acceptReq);
        if (status < 0) {
            lmk_console_eprint(d->env->thread, "Accept error: ", 14);
            lmk_console_eprint(d->env->thread,
                               uv_err_name(status), strlen(uv_err_name(status)));
            lmk_console_eprint(d->env->thread, "\n", 1);

            /* Accept failed — free the speculatively-created client lifetime. */
            if (is_not_undefined(d->pendingClientLifetime)) {
                lmk_lifetime_dealloc(d->pendingClientLifetime);
                d->pendingClientLifetime = null;
            }
        } else {
            lmk_console_println(d->env->thread,
                                "New client connected!", 20);

            /*
             * The client handle was already allocated in
             * pendingClientLifetime before to accept.  No
             * lmk_lifetime_move is required — the handle lives
             * in the correct lifetime from birth.
             *
             * pendingClientLifetime owns:
             *   - the lmk_UvTcp client handle    (allocated by lmk_tcp_new)
             *   - the EchoClientData             (allocated below)
             *   - the IoBuffer                   (lmk_io_buffer_new)
             *   - all read/write request structs (allocated by the echo task)
             *
             * All are freed in bulk when echo_task_cb calls
             * lmk_lifetime_dealloc(clientLifetime) at disconnect.
             */
            lmk_Lifetime *clientLifetime = d->pendingClientLifetime;
            d->pendingClientLifetime = null;

            EchoClientData *cd = lmk_chunk_alloc(clientLifetime, sizeof(EchoClientData), lmk_TypeRunnable);
            cd->env = d->env;
            cd->clientLifetime = clientLifetime;
            cd->client = d->pendingClient;
            cd->buffer = lmk_io_buffer_new(clientLifetime, BUF_SIZE);
            cd->pendingReq = null;
            cd->state = ECHO_STATE_READ;

            /* Spawn an independent echo task for this client. */
            lmk_task_spawn(d->env->thread->runtime,
                           echo_task_cb, cd,
                           clientLifetime, null);
        }

        d->acceptReq = null;
    }

    /* ----------------------------------------------------------------
     * Create a new per-client lifetime and allocate the client handle
     * inside it BEFORE they accept.  This ensures the lmk_UvTcp lives
     * directly in the correct lifetime from birth, eliminating any
     * need for lmk_lifetime_move (which is incompatible with the arena
     * allocator — every lmk_Lifetime created by lmk_lifetime_newClass
     * has its own arena and individual chunks cannot be relocated
     * between them).
     *
     * If the accept fails (unlikely on a listening socket that woke
     * the connection callback) the lifetime is freed in the error
     * handler above.
     *
     * lmk_tcp_accept_async internally calls uv_listen on `server` (if
     * not already started) and registers a connection callback.  When a
     * client connects the callback calls uv_accept into `pendingClient`
     * and re-enqueues this task.
     *
     * This is the Landmark equivalent of the raw libuv pattern:
     *   uv_listen(server, BACKLOG, connection_cb);
     *   // inside connection_cb: uv_accept(server, client); start reads.
     * ---------------------------------------------------------------- */
    d->pendingClientLifetime = lmk_lifetime_newClass(d->env->thread,lmk_LifetimeObject, __static);
    d->pendingClient = lmk_tcp_new(d->pendingClientLifetime, d->env->thread, ctx);
    d->acceptReq = lmk_tcp_accept_async(d->serverLifetime, d->env->thread, ctx, task,d->server, d->pendingClient, BACKLOG);
    task->state = lmk_TaskBlocked;
}

/* -------------------------------------------------------------------------
 * lmk_main — program entry point
 * ---------------------------------------------------------------------- */

void lmk_main(lmk_Environment *env) {
    /*
     * The server lifetime lives as long as the server is running.
     * We use lmk_LifetimeStatic here so it is never auto-released by
     * lifetime guardrails — we control teardown explicitly.
     */
    lmk_Lifetime *serverLifetime =
            lmk_lifetime_newClass(env->thread, lmk_LifetimeStatic, __static);

    lmk_Context ctx = {0};
    ctx.staticLifetime = __static;
    ctx.localLifetime = serverLifetime;

    /* ----------------------------------------------------------------
     * STEP 1 — create the server TCP handle.
     *
     * lmk_tcp_new wraps uv_tcp_init.  The lmk_UvTcp is arena-allocated
     * inside `serverLifetime` so it persists as long as the server runs.
     * ---------------------------------------------------------------- */
    lmk_UvTcp *server = lmk_tcp_new(serverLifetime, env->thread, ctx);

    /* ----------------------------------------------------------------
     * STEP 2 — bind and listen.
     *
     * lmk_tcp_listen combines:
     *   uv_ip4_addr(SERVER_IP, SERVER_PORT, &addr);
     *   uv_tcp_bind(&server->handle, &addr, 0);
     *   uv_listen(&server->handle, BACKLOG, connection_cb);
     *
     * The connection_cb is registered lazily by lmk_tcp_accept_async.
     * ---------------------------------------------------------------- */
    int err = lmk_tcp_listen(server, SERVER_IP, SERVER_PORT, BACKLOG);
    if (err != 0) {
        lmk_console_eprint(env->thread, "Listen failed: ", 15);
        lmk_console_eprint(env->thread,
                           uv_err_name(err), strlen(uv_err_name(err)));
        lmk_console_eprint(env->thread, "\n", 1);
        return;
    }

    lmk_console_println(env->thread,
                        "=== Landmark TCP Echo Server (port 9000) ===", 44);
    lmk_console_println(env->thread,
                        "Waiting for connections …", 24);

    /* ----------------------------------------------------------------
     * STEP 3 — spawn the accept loop task.
     *
     * The accept loop runs indefinitely, accepting one connection at a
     * time.  Each accepted client is handed off to an independent echo
     * task so the accept loop re-arms immediately.
     * ---------------------------------------------------------------- */
    AcceptLoopData *ald = lmk_chunk_alloc(serverLifetime, sizeof(AcceptLoopData), lmk_TypeRunnable);
    ald->env = env;
    ald->serverLifetime = serverLifetime;
    ald->server = server;
    ald->pendingClient = null;
    ald->pendingClientLifetime = null;
    ald->acceptReq = null;

    lmk_task_spawn(env->thread->runtime,accept_loop_task_cb, ald,serverLifetime, null);

    /*
     * lmk_main returns.  The event loop in entry.c continues running until
     * all handles are closed (which won't happen here — the server runs
     * until the process is killed with SIGINT/SIGTERM).
     */
}
