/*
 * landmark_dns.c — High-level DNS wrappers.
 */

#include <lmk/landmark_dns.h>
#include <string.h>

lmk_UvRequest* lmk_dns_resolve(lmk_Lifetime*          lifetime,
                                 lmk_Thread*            thread,
                                 lmk_Context            ctx,
                                 lmk_Task*              task,
                                 const char*            hostname,
                                 const char*            service,
                                 const struct addrinfo* hints) {
    /*
     * lmk_uv_getaddrinfo wraps uv_getaddrinfo: it allocates a uv_getaddrinfo_t
     * in `lifetime`, pins the context lifetimes, registers the callback that
     * fires when the OS thread pool returns results, and re-enqueues `task`.
     *
     * Raw libuv equivalent:
     *   uv_getaddrinfo_t req;
     *   uv_getaddrinfo(loop, &req, my_cb, hostname, service, hints);
     *   // inside my_cb: req.addrinfo contains the result list
     */
    return lmk_uv_getaddrinfo(lifetime, thread->runtime, task, ctx,
                                thread->eventLoop, hostname, service, hints);
}

lmk_UvRequest* lmk_dns_resolve_task(lmk_TaskScope scope,
                                   const char* hostname,
                                   const char* service,
                                   const struct addrinfo* hints) {
    return lmk_dns_resolve(scope.lifetime, scope.thread, scope.context, scope.task, hostname, service, hints);
}

lmk_UvRequest* lmk_dns_reverse(lmk_Lifetime*          lifetime,
                                 lmk_Thread*            thread,
                                 lmk_Context            ctx,
                                 lmk_Task*              task,
                                 const struct sockaddr* address,
                                 int                    flags) {
    return lmk_uv_getnameinfo(lifetime, thread->runtime, task, ctx,
                                thread->eventLoop, address, flags);
}

lmk_UvRequest* lmk_dns_reverse_task(lmk_TaskScope scope,
                                   const struct sockaddr* address,
                                   int flags) {
    return lmk_dns_reverse(scope.lifetime, scope.thread, scope.context, scope.task, address, flags);
}

void lmk_dns_free_result(struct addrinfo* result) {
    lmk_uv_freeaddrinfo(result);
}

int lmk_dns_first_ipv4(const struct addrinfo* result,
                         char*                  out_buf,
                         size_t                 out_len) {
    if (is_undefined(result) || is_undefined(out_buf) || out_len == 0) {
        return UV_EINVAL;
    }
    for (const struct addrinfo* ai = result; ai != null; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET && is_not_undefined(ai->ai_addr)) {
            struct sockaddr_in* sin = (struct sockaddr_in*)ai->ai_addr;
            if (uv_inet_ntop(AF_INET, &sin->sin_addr, out_buf, out_len) == 0) {
                return 0;
            }
        }
    }
    return UV_ENOENT;
}

int lmk_dns_first_ipv6(const struct addrinfo* result,
                         char*                  out_buf,
                         size_t                 out_len) {
    if (is_undefined(result) || is_undefined(out_buf) || out_len == 0) {
        return UV_EINVAL;
    }
    for (const struct addrinfo* ai = result; ai != null; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET6 && is_not_undefined(ai->ai_addr)) {
            struct sockaddr_in6* sin6 = (struct sockaddr_in6*)ai->ai_addr;
            if (uv_inet_ntop(AF_INET6, &sin6->sin6_addr, out_buf, out_len) == 0) {
                return 0;
            }
        }
    }
    return UV_ENOENT;
}

int lmk_dns_first_address(const struct addrinfo* result,
                          char* out_buf,
                          size_t out_len,
                          int preferred_family) {
    if (preferred_family == AF_INET6) {
        int status = lmk_dns_first_ipv6(result, out_buf, out_len);
        return status == 0 ? 0 : lmk_dns_first_ipv4(result, out_buf, out_len);
    }

    int status = lmk_dns_first_ipv4(result, out_buf, out_len);
    if (status == 0) {
        return 0;
    }

    if (preferred_family == AF_INET || preferred_family == AF_UNSPEC) {
        return lmk_dns_first_ipv6(result, out_buf, out_len);
    }

    return UV_EAFNOSUPPORT;
}
