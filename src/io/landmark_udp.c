#include <lmk/landmark_udp.h>
#include <string.h>

static lmk_UvRequest* __lmk_udp_send_internal(lmk_Lifetime* lifetime,
                                              lmk_Thread* thread,
                                              lmk_Context ctx,
                                              lmk_Task* task,
                                              lmk_UvUdp* udp,
                                              lmk_IoBuffer* buffer,
                                              const struct sockaddr* address) {
    if (is_undefined(lifetime) || is_undefined(thread) || is_undefined(udp) || is_undefined(buffer)) {
        return null;
    }

    lmk_io_buffer_prepare_uv(buffer);
    return lmk_uv_udp_send(lifetime, thread->runtime, task, ctx, udp, buffer, address);
}

lmk_UvUdp* lmk_udp_new(lmk_Lifetime* lifetime,
                       lmk_Thread* thread,
                       lmk_Context ctx) {
    return lmk_uv_udp_new(lifetime, thread, ctx);
}

int lmk_udp_bind(lmk_UvUdp* udp,
                 const char* ip,
                 int port,
                 unsigned int flags) {
    if (is_undefined(udp)) {
        return UV_EINVAL;
    }

    struct sockaddr_storage address;
    int err = lmk_io_parse_ip_address(ip, port, &address);
    if (err != 0) {
        return err;
    }

    return lmk_uv_udp_bind(udp, (const struct sockaddr*)&address, flags);
}

int lmk_udp_connect(lmk_UvUdp* udp,
                    const char* ip,
                    int port) {
    if (is_undefined(udp)) {
        return UV_EINVAL;
    }

    struct sockaddr_storage address;
    int err = lmk_io_parse_ip_address(ip, port, &address);
    if (err != 0) {
        return err;
    }

    return lmk_uv_udp_connect(udp, (const struct sockaddr*)&address);
}

lmk_UvRequest* lmk_udp_send_to_async(lmk_Lifetime* lifetime,
                                     lmk_Thread* thread,
                                     lmk_Context ctx,
                                     lmk_Task* task,
                                     lmk_UvUdp* udp,
                                     lmk_IoBuffer* buffer,
                                     const struct sockaddr* address) {
    return __lmk_udp_send_internal(lifetime, thread, ctx, task, udp, buffer, address);
}

lmk_UvRequest* lmk_udp_send_to(lmk_TaskScope scope,
                               lmk_UvUdp* udp,
                               lmk_IoBuffer* buffer,
                               const struct sockaddr* address) {
    return lmk_udp_send_to_async(scope.lifetime, scope.thread, scope.context, scope.task, udp, buffer, address);
}

lmk_UvRequest* lmk_udp_send_async(lmk_Lifetime* lifetime,
                                  lmk_Thread* thread,
                                  lmk_Context ctx,
                                  lmk_Task* task,
                                  lmk_UvUdp* udp,
                                  lmk_IoBuffer* buffer,
                                  const char* ip,
                                  int port) {
    if (is_undefined(lifetime) || is_undefined(thread) || is_undefined(udp) || is_undefined(buffer)) {
        return null;
    }

    struct sockaddr_storage address;
    int err = lmk_io_parse_ip_address(ip, port, &address);
    if (err != 0) {
        return null;
    }

    return lmk_udp_send_to_async(lifetime, thread, ctx, task, udp, buffer, (const struct sockaddr*)&address);
}

lmk_UvRequest* lmk_udp_send(lmk_TaskScope scope,
                            lmk_UvUdp* udp,
                            lmk_IoBuffer* buffer,
                            const char* ip,
                            int port) {
    return lmk_udp_send_async(scope.lifetime, scope.thread, scope.context, scope.task, udp, buffer, ip, port);
}

lmk_UvRequest* lmk_udp_recv_async(lmk_Lifetime* lifetime,
                                  lmk_Thread* thread,
                                  lmk_Context ctx,
                                  lmk_Task* task,
                                  lmk_UvUdp* udp,
                                  lmk_IoBuffer* buffer,
                                  unsigned int flags) {
    if (is_undefined(lifetime) || is_undefined(thread) || is_undefined(udp) || is_undefined(buffer)) {
        return null;
    }

    lmk_io_buffer_reset(buffer);
    return lmk_uv_udp_recv(lifetime, thread->runtime, task, ctx, udp, buffer, flags);
}

lmk_UvRequest* lmk_udp_recv(lmk_TaskScope scope,
                            lmk_UvUdp* udp,
                            lmk_IoBuffer* buffer,
                            unsigned int flags) {
    return lmk_udp_recv_async(scope.lifetime, scope.thread, scope.context, scope.task, udp, buffer, flags);
}

lmk_UvRequest* lmk_udp_recv_alloc_async(lmk_Thread* thread,
                                        lmk_Context ctx,
                                        lmk_Task* task,
                                        lmk_UvUdp* udp,
                                        size_t capacity,
                                        unsigned int flags,
                                        lmk_IoBuffer** outBuffer) {
    if (is_not_undefined(outBuffer)) {
        *outBuffer = null;
    }

    if (is_undefined(thread) || is_undefined(udp) || is_undefined(ctx.localLifetime) || capacity == 0) {
        return null;
    }

    lmk_IoBuffer* buffer = lmk_io_buffer_new(ctx.localLifetime, capacity);
    if (is_undefined(buffer)) {
        return null;
    }

    if (is_not_undefined(outBuffer)) {
        *outBuffer = buffer;
    }

    return lmk_udp_recv_async(ctx.localLifetime, thread, ctx, task, udp, buffer, flags);
}

int lmk_udp_request_source_ip(const lmk_UvRequest* request,
                              char* outBuf,
                              size_t outLen) {
    if (is_undefined(request) || is_undefined(outBuf) || outLen == 0) {
        return UV_EINVAL;
    }

    const struct sockaddr* address = (const struct sockaddr*)&request->address;
    if (address->sa_family == AF_INET) {
        const struct sockaddr_in* sin = (const struct sockaddr_in*)address;
        return uv_inet_ntop(AF_INET, &sin->sin_addr, outBuf, outLen);
    }

    if (address->sa_family == AF_INET6) {
        const struct sockaddr_in6* sin6 = (const struct sockaddr_in6*)address;
        return uv_inet_ntop(AF_INET6, &sin6->sin6_addr, outBuf, outLen);
    }

    return UV_EAFNOSUPPORT;
}

int lmk_udp_request_source_port(const lmk_UvRequest* request,
                                int* outPort) {
    if (is_undefined(request) || is_undefined(outPort)) {
        return UV_EINVAL;
    }

    const struct sockaddr* address = (const struct sockaddr*)&request->address;
    if (address->sa_family == AF_INET) {
        const struct sockaddr_in* sin = (const struct sockaddr_in*)address;
        *outPort = ntohs(sin->sin_port);
        return 0;
    }

    if (address->sa_family == AF_INET6) {
        const struct sockaddr_in6* sin6 = (const struct sockaddr_in6*)address;
        *outPort = ntohs(sin6->sin6_port);
        return 0;
    }

    return UV_EAFNOSUPPORT;
}

int lmk_udp_close(lmk_UvUdp* udp) {
    if (is_undefined(udp)) {
        return UV_EINVAL;
    }

    return lmk_uv_handle_close(&udp->base);
}
