/*
 * examples/udp_echo_server/main.c
 *
 * TUTORIAL: UDP Echo Server with Landmark's high-level landmark_udp API
 * =====================================================================
 *
 * WHAT THIS EXAMPLE SHOWS
 * -----------------------
 * 1) Runtime bootstraps in entry.c, then calls lmk_main(env).
 * 2) We create one UDP handle and bind to 0.0.0.0:9001.
 * 3) A cooperative task loops forever:
 *      - await one datagram (single-shot receive)
 *      - read source IP:port from request metadata
 *      - echo payload back to exactly that source address
 * 4) If payload is "quit", we gracefully close the UDP handle and stop.
 *
 * LANDMARK vs raw libuv
 * ---------------------
 * Raw libuv UDP usually needs:
 *   uv_udp_init + uv_udp_bind + uv_udp_recv_start
 *   alloc callback + recv callback + uv_udp_send callback
 *   manual state plumbing to resume your own scheduler
 *
 * Here, lmk_udp_recv_alloc_async/lmk_udp_send_to_async return lmk_UvRequest*
 * objects that naturally fit Landmark's task model: set task->state to blocked,
 * and the runtime re-enqueues the task when I/O completes.
 *
 * UNIFIED SIGNATURE NOTE
 * ----------------------
 * Landmark-compiled execution frames follow the runtime convention:
 *   void* execution_frame(void* optional_receiver, LandmarkContext parent, ...)
 * This UDP example does not dynamically invoke user methods, but it uses the
 * same parent context/lifetime threading model that makes unified-frame calls
 * safe across async suspension points.
 */

#include <lmk/const.h>
#include <lmk/landmark_console.h>
#include <lmk/landmark_udp.h>
#include <string.h>
#include <stdio.h>

#define SERVER_IP "0.0.0.0"
#define SERVER_PORT 9001
#define BUF_SIZE 4096

typedef enum {
    UDP_LOOP_RECV = 0,
    UDP_LOOP_SEND,
} UdpLoopState;

typedef struct {
    lmk_Environment* env;
    lmk_Lifetime* lifetime;
    lmk_UvUdp* udp;
    lmk_UvRequest* pending;
    lmk_IoBuffer* recvBuffer;
    struct sockaddr_storage lastPeer;
    UdpLoopState state;
} UdpLoopData;

static void udp_echo_task_cb(lmk_Task* task, void* raw) {
    UdpLoopData* d = (UdpLoopData*)raw;

    lmk_Context ctx = {0};
    ctx.staticLifetime = __static;
    ctx.localLifetime = d->lifetime;

    switch (d->state) {
    case UDP_LOOP_RECV:
        /*
         * This call allocates the receive IoBuffer in ctx.localLifetime and
         * starts a one-shot uv_udp_recv_start under the hood.
         */
        d->pending = lmk_udp_recv_alloc_async(
            d->env->thread,
            ctx,
            task,
            d->udp,
            BUF_SIZE,
            0,
            &d->recvBuffer);

        if (is_undefined(d->pending)) {
            lmk_console_eprint(d->env->thread, "Failed to arm UDP receive.\n", 27);
            lmk_task_complete(task);
            return;
        }

        task->state = lmk_TaskBlocked;
        d->state = UDP_LOOP_SEND;
        return;

    case UDP_LOOP_SEND: {
        int status = lmk_uv_request_status(d->pending);
        if (status < 0 || is_undefined(d->recvBuffer) || d->recvBuffer->length == 0) {
            lmk_console_eprint(d->env->thread, "UDP receive error or empty packet.\n", 33);
            d->state = UDP_LOOP_RECV;
            return;
        }

        memcpy(&d->lastPeer, &d->pending->address, sizeof(struct sockaddr_storage));

        char peerIp[INET6_ADDRSTRLEN] = {0};
        int peerPort = 0;
        lmk_udp_request_source_ip(d->pending, peerIp, sizeof(peerIp));
        lmk_udp_request_source_port(d->pending, &peerPort);

        lmk_console_print(d->env->thread, "UDP <- ", 7);
        lmk_console_print(d->env->thread, peerIp, strlen(peerIp));
        lmk_console_print(d->env->thread, ":", 1);
        char portText[16] = {0};
        snprintf(portText, sizeof(portText), "%d", peerPort);
        lmk_console_println(d->env->thread, portText, strlen(portText));

        /* Shutdown command for graceful teardown. */
        if (d->recvBuffer->length == 4 &&
            memcmp(d->recvBuffer->data, "quit", 4) == 0) {
            lmk_console_println(d->env->thread, "Shutting down UDP server.", 25);
            lmk_udp_close(d->udp);
            lmk_task_complete(task);
            return;
        }

        /*
         * Echo to sender: unlike connected UDP, we pass the source sockaddr.
         */
        d->pending = lmk_udp_send_to_async(
            d->lifetime,
            d->env->thread,
            ctx,
            task,
            d->udp,
            d->recvBuffer,
            (const struct sockaddr*)&d->lastPeer);

        if (is_undefined(d->pending)) {
            lmk_console_eprint(d->env->thread, "Failed to queue UDP send.\n", 26);
            d->state = UDP_LOOP_RECV;
            return;
        }

        task->state = lmk_TaskBlocked;
        d->state = UDP_LOOP_RECV;
        return;
    }
    }
}

void lmk_main(lmk_Environment* env) {
    lmk_Lifetime* lifetime = lmk_lifetime_newClass(env->thread, lmk_LifetimeStatic, __static);

    lmk_Context ctx = {0};
    ctx.staticLifetime = __static;
    ctx.localLifetime = lifetime;

    lmk_UvUdp* udp = lmk_udp_new(lifetime, env->thread, ctx);
    int bindStatus = lmk_udp_bind(udp, SERVER_IP, SERVER_PORT, UV_UDP_REUSEADDR);
    if (bindStatus != 0) {
        lmk_console_eprint(env->thread, "UDP bind failed: ", 17);
        const char* err = uv_err_name(bindStatus);
        lmk_console_eprint(env->thread, err, strlen(err));
        lmk_console_eprint(env->thread, "\n", 1);
        return;
    }

    lmk_console_println(env->thread, "=== Landmark UDP Echo Server (port 9001) ===", 44);
    lmk_console_println(env->thread, "Send datagrams; send 'quit' to stop.", 35);

    UdpLoopData* data = (UdpLoopData*)lmk_chunk_alloc(lifetime, sizeof(UdpLoopData), lmk_TypeRunnable);
    memset(data, 0, sizeof(UdpLoopData));
    data->env = env;
    data->lifetime = lifetime;
    data->udp = udp;
    data->state = UDP_LOOP_RECV;

    lmk_task_spawn(env->thread->runtime, udp_echo_task_cb, data, lifetime, null);
}
