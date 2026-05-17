/*
 * examples/dns_resolution/main.c
 *
 * TUTORIAL: Async DNS Resolution with the Landmark Runtime
 * ========================================================
 *
 * This example demonstrates the lmk_dns_* high-level API by resolving the
 * hostname "example.com" to its IPv4 and IPv6 addresses, then printing them
 * to stdout.
 *
 * LANDMARK vs RAW LIBUV
 * ---------------------
 * In raw libuv you would write:
 *
 *   uv_getaddrinfo_t req;
 *   struct addrinfo hints = { .ai_family = AF_UNSPEC,
 *                              .ai_socktype = SOCK_STREAM };
 *   uv_getaddrinfo(loop, &req, my_addrinfo_cb,
 *                  "example.com", "80", &hints);
 *
 *   // Inside my_addrinfo_cb:
 *   //   Iterate req.addrinfo, convert addresses with inet_ntop, wake task.
 *
 * With lmk_dns_resolve the uv_getaddrinfo_t is allocated in the arena,
 * the task wake-up is wired in, and lmk_dns_first_ipv4/ipv6 extract
 * addresses without extra boilerplate.
 *
 * EXECUTION FLOW
 * --------------
 *   lmk_main
 *     └── spawn dns_task_cb
 *           ├── [blocked] lmk_dns_resolve → uv_getaddrinfo (thread pool)
 *           └── [resumed] extract IPs, print, free result, complete
 */

#include <lmk/const.h>
#include <lmk/landmark_console.h>
#include <lmk/landmark_dns.h>
#include <string.h>

#define HOSTNAME "example.com"
#define SERVICE  "80"

typedef struct {
    lmk_Environment* env;
    lmk_Lifetime*    local;
    lmk_UvRequest*   dnsReq;
} DnsTaskData;

static void dns_task_cb(lmk_Task* task, void* raw) {
    DnsTaskData* d = (DnsTaskData*)raw;

    /* ----------------------------------------------------------------
     * STEP A — first invocation: launch the DNS query.
     *
     * lmk_dns_resolve maps to uv_getaddrinfo.  libuv offloads the actual
     * resolver call to its internal thread pool (via a uv_work_t), so the
     * event loop remains unblocked while the OS looks up the hostname.
     *
     * The Landmark lifetime system pins `local` so the request struct in the
     * arena cannot be freed while the thread-pool work is in flight.
     * ---------------------------------------------------------------- */
    if (is_undefined(d->dnsReq)) {
        lmk_Context ctx = {0};
        ctx.staticLifetime = __static;
        ctx.localLifetime  = d->local;

        /* Hints: accept any address family, stream socket. */
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family   = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;

        lmk_console_println(d->env->thread,
                             "Resolving " HOSTNAME " ...", 25);

        d->dnsReq = lmk_dns_resolve(
            d->local,       /* lifetime                     */
            d->env->thread, /* thread (event loop)          */
            ctx,            /* execution context            */
            task,           /* task to wake on completion   */
            HOSTNAME,       /* hostname to look up          */
            SERVICE,        /* service / port hint          */
            &hints          /* resolver hint flags          */
        );

        /* Suspend until the thread-pool callback re-enqueues us. */
        task->state = lmk_TaskBlocked;
        return;
    }

    /* ----------------------------------------------------------------
     * STEP B — second invocation: process the result.
     *
     * lmk_uv_request_status < 0 means getaddrinfo failed (e.g. NXDOMAIN).
     * lmk_uv_request_pointer returns the head of the struct addrinfo list,
     * exactly as getaddrinfo(3) would.
     * ---------------------------------------------------------------- */
    int status = lmk_uv_request_status(d->dnsReq);
    if (status < 0) {
        const char* err = uv_err_name(status);
        lmk_console_eprint(d->env->thread, "DNS error: ", 11);
        lmk_console_eprint(d->env->thread, err, strlen(err));
        lmk_console_eprint(d->env->thread, "\n", 1);
        lmk_task_complete(task);
        return;
    }

    struct addrinfo* result = (struct addrinfo*)lmk_uv_request_pointer(d->dnsReq);

    /* Extract and print the first IPv4 address. */
    char ipv4[INET_ADDRSTRLEN];
    if (lmk_dns_first_ipv4(result, ipv4, sizeof(ipv4)) == 0) {
        lmk_console_print(d->env->thread, "IPv4: ", 6);
        lmk_console_println(d->env->thread, ipv4, strlen(ipv4));
    } else {
        lmk_console_println(d->env->thread, "IPv4: (none)", 12);
    }

    /* Extract and print the first IPv6 address. */
    char ipv6[INET6_ADDRSTRLEN];
    if (lmk_dns_first_ipv6(result, ipv6, sizeof(ipv6)) == 0) {
        lmk_console_print(d->env->thread, "IPv6: ", 6);
        lmk_console_println(d->env->thread, ipv6, strlen(ipv6));
    } else {
        lmk_console_println(d->env->thread, "IPv6: (none)", 12);
    }

    /*
     * IMPORTANT: the struct addrinfo list is owned by libuv (not by the
     * Landmark arena) so it must be freed explicitly with lmk_dns_free_result
     * (which calls uv_freeaddrinfo internally).
     */
    lmk_dns_free_result(result);

    lmk_task_complete(task);
}

void lmk_main(lmk_Environment* env) {
    /*
     * Allocate a local lifetime for this async frame.
     * The runtime pins it while the DNS request is in flight.
     */
    lmk_Lifetime* local =
        lmk_lifetime_newClass(env->thread, lmk_LifetimeLocal, __static);

    lmk_console_println(env->thread,
                         "=== Landmark DNS Resolution Example ===", 39);

    DnsTaskData* d = (DnsTaskData*)lmk_chunk_alloc(
        local, sizeof(DnsTaskData), lmk_TypeRunnable);
    d->env    = env;
    d->local  = local;
    d->dnsReq = null;

    lmk_task_spawn(env->thread->runtime, dns_task_cb, d, local, null);
}
