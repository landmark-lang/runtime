#ifndef LMK_LANDMARK_DNS_H
#define LMK_LANDMARK_DNS_H

/*
 * landmark_dns.h — High-level DNS resolution API for the Landmark runtime.
 *
 * Wraps the raw uv_getaddrinfo / uv_getnameinfo machinery behind a clean,
 * Completer-compatible interface.  Each function returns a lmk_UvRequest*
 * that can be polled via lmk_uv_request_completer and spawned as a task.
 *
 * Lifetime rules
 * --------------
 *   All functions require a `lifetime` that outlives the DNS operation.
 *   The runtime pins it automatically via the request mechanism.
 *   Result data (struct addrinfo*) is owned by libuv and must be freed with
 *   lmk_dns_free_result once the caller is done with it.
 *
 * Parallel with libuv
 * -------------------
 *   lmk_dns_resolve  ≈ uv_getaddrinfo with completion resuming a task
 *   lmk_dns_reverse  ≈ uv_getnameinfo with completion resuming a task
 *   lmk_dns_free_result ≈ uv_freeaddrinfo
 */

#include <lmk/const.h>
#include <netdb.h>
#include <arpa/inet.h>

/* -------------------------------------------------------------------------
 * Forward resolution
 * ---------------------------------------------------------------------- */

/**
 * lmk_dns_resolve — resolve a hostname to one or more socket addresses.
 *
 * Launches an async uv_getaddrinfo request.  When the OS returns results the
 * task is re-enqueued and lmk_uv_request_pointer(request) returns the head
 * of a linked struct addrinfo list (same as getaddrinfo(3)).
 *
 * Parallel with raw libuv
 *   Without this wrapper you call uv_getaddrinfo, provide a uv_getaddrinfo_t,
 *   implement a callback, and manually wake the task.  This function handles
 *   all of that through lmk_uv_getaddrinfo.
 *
 * @param lifetime  Arena lifetime owning the request state.
 * @param thread    Owning thread (event loop + runtime scheduler).
 * @param ctx       Parent execution context.
 * @param task      Task to resume on completion; may be null.
 * @param hostname  Null-terminated host name or IP address string.
 * @param service   Null-terminated service name or port string; may be null.
 * @param hints     Optional addrinfo hints (address family, socket type …).
 *
 * @return  Pending lmk_UvRequest*.  On success lmk_uv_request_pointer
 *          returns a struct addrinfo* that must be freed with
 *          lmk_dns_free_result.
 */
lmk_UvRequest* lmk_dns_resolve(lmk_Lifetime*          lifetime,
                                 lmk_Thread*            thread,
                                 lmk_Context            ctx,
                                 lmk_Task*              task,
                                 const char*            hostname,
                                 const char*            service,
                                 const struct addrinfo* hints);
lmk_UvRequest* lmk_dns_resolve_task(lmk_TaskScope scope,
                                   const char* hostname,
                                   const char* service,
                                   const struct addrinfo* hints);

/* -------------------------------------------------------------------------
 * Reverse resolution
 * ---------------------------------------------------------------------- */

/**
 * lmk_dns_reverse — resolve a socket address to a hostname and service name.
 *
 * Launches an async uv_getnameinfo request.  On completion:
 *   lmk_uv_request_pointer(request)  → const char* hostname (arena copy)
 *   request->secondaryText            → const char* service  (arena copy)
 *
 * @param lifetime  Arena lifetime owning the request state and result copies.
 * @param thread    Owning thread.
 * @param ctx       Parent execution context.
 * @param task      Task to resume on completion; may be null.
 * @param address   Populated sockaddr_in or sockaddr_in6 to look up.
 * @param flags     NI_* flags forwarded to getnameinfo(3) (0 for defaults).
 *
 * @return  Pending lmk_UvRequest*.
 */
lmk_UvRequest* lmk_dns_reverse(lmk_Lifetime*        lifetime,
                                 lmk_Thread*          thread,
                                 lmk_Context          ctx,
                                 lmk_Task*            task,
                                 const struct sockaddr* address,
                                 int                  flags);
lmk_UvRequest* lmk_dns_reverse_task(lmk_TaskScope scope,
                                   const struct sockaddr* address,
                                   int flags);

/* -------------------------------------------------------------------------
 * Result helpers
 * ---------------------------------------------------------------------- */

/**
 * lmk_dns_free_result — release a struct addrinfo list returned by
 * lmk_dns_resolve.
 *
 * Calls uv_freeaddrinfo, which is the libuv equivalent of freeaddrinfo(3).
 * Must be called once per successful lmk_dns_resolve when the caller is done
 * iterating the results.
 *
 * @param result  Pointer previously obtained from lmk_uv_request_pointer on a
 *                completed lmk_dns_resolve request.
 */
void lmk_dns_free_result(struct addrinfo* result);

/**
 * lmk_dns_first_ipv4 — extract the first IPv4 address from a resolved list.
 *
 * Iterates the addrinfo linked list and writes the dotted-decimal string of
 * the first AF_INET entry into `out_buf` (at most `out_len` bytes including
 * the null terminator).
 *
 * @param result   Head of the addrinfo list from lmk_dns_resolve.
 * @param out_buf  Output buffer for the IP string.
 * @param out_len  Size of out_buf in bytes (recommend at least INET_ADDRSTRLEN).
 *
 * @return  0 on success, UV_ENOENT if no AF_INET entry was found,
 *          UV_EINVAL on argument error.
 */
int lmk_dns_first_ipv4(const struct addrinfo* result,
                         char*                  out_buf,
                         size_t                 out_len);

/**
 * lmk_dns_first_ipv6 — extract the first IPv6 address from a resolved list.
 *
 * Same as lmk_dns_first_ipv4 but looks for AF_INET6 and uses
 * INET6_ADDRSTRLEN as the recommended buffer size.
 */
int lmk_dns_first_ipv6(const struct addrinfo* result,
                         char*                  out_buf,
                         size_t                 out_len);

/**
 * Find the first resolved IP address as text, honoring @p preferred_family when possible.
 * If @p preferred_family is AF_UNSPEC, IPv4 is attempted first then IPv6.
 */
int lmk_dns_first_address(const struct addrinfo* result,
                         char* out_buf,
                         size_t out_len,
                         int preferred_family);

#endif /* LMK_LANDMARK_DNS_H */
