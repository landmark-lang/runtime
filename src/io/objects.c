#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
/* Landmark I/O bridge. Each call captures values before enqueueing. Native
 * requests use a temporary lifetime, while handles and returned values live
 * as long as their Landmark aliases. Only the owning loop mutates them. */
#include "../task/result.h"
#include <lmk/landmark_tcp.h>
#include <lmk/landmark_udp.h>
#include <lmk/landmark_fs.h>
#include <lmk/landmark_dns.h>
#include <lmk/landmark_console.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/socket.h>
#ifdef __APPLE__
#include <pthread.h>
#endif
#include <unistd.h>

/* Parse only complete literals. uv_inet_pton accepts a C string, so
 * exclude embedded zeroes and scoped IPv6 suffixes before conversion.
 * Copy the result out of aligned scratch space only on success. */
lmk_Array lm_ip_parse(lmk_String text) {
    char literal[INET6_ADDRSTRLEN];
    if (!text.length || text.length >= sizeof(literal) ||
        memchr(text.data, 0, text.length) || memchr(text.data, '%', text.length))
        return (lmk_Array){0};
    memcpy(literal, text.data, text.length);
    literal[text.length] = 0;
    struct in_addr v4;
    struct in6_addr v6;
    if (!uv_inet_pton(AF_INET, literal, &v4))
        return lm_array(&v4, 4, 1);
    if (!uv_inet_pton(AF_INET6, literal, &v6))
        return lm_array(&v6, 16, 1);
    return (lmk_Array){0};
}

/* Use the same network byte order as the socket and DNS adapters. */
lmk_String lm_ip_format(lmk_Array bytes) {
    if (bytes.width != 1 || !bytes.data ||
        (bytes.length != 4 && bytes.length != 16))
        lm_fail("Invalid IP address bytes");
    char text[INET6_ADDRSTRLEN];
    int family = bytes.length == 4 ? AF_INET : AF_INET6;
    if (uv_inet_ntop(family, bytes.data, text, sizeof(text)))
        lm_fail("IP address formatting failed");
    return lm_text(text, strlen(text));
}

typedef enum {
    OP_TCP_LISTEN,
    TCP_ACCEPT,
    TCP_CONNECT,
    STREAM_READ,
    STREAM_WRITE,
    STREAM_SHUTDOWN,
    UDP_BIND,
    UDP_CONNECT,
    UDP_SEND,
    UDP_SEND_TO,
    UDP_RECEIVE,
    PIPE_PASS,
    PIPE_LISTEN,
    PIPE_ACCEPT,
    PIPE_CONNECT,
    DNS_RESOLVE,
    DNS_ALL,
    DNS_REVERSE,
    FILE_OPEN,
    FILE_UPDATE,
    FILE_CREATE,
    FILE_APPEND,
    FILE_READ,
    FILE_READ_AT,
    FILE_WRITE,
    FILE_WRITE_AT,
    FILE_SYNC,
    FILE_TRUNCATE,
    FILE_CLOSE,
    FS_EXTENDED,
    FS_STAT,
    FS_LIST,
    FS_MKDIR,
    FS_RMDIR,
    FS_REMOVE,
    FS_RENAME,
    FS_COPY,
    FS_WATCH,
    FS_POLL,
    TIMER_NEXT,
    SIGNAL_WAIT,
    TERMINAL_OPEN,
    TERMINAL_MODE,
    CONSOLE_READ,
    CONSOLE_WRITE,
    CONSOLE_ERROR
} OperationKind;

typedef struct {
    OperationKind kind;
    uv_fs_type fsKind;
    lm_IO *second;
    lm_IO *object;
    lmk_String address, host, path, destination, data;
    bool enabled, ipv6Only, reusePort, sharedUdp;
    uint64_t generation;
    int64_t port, backlog, capacity, offset, length, interval, number;
} Operation;

#ifdef __APPLE__
/* Darwin allows duplicate binds but can direct all unicast traffic to
 * the last socket. For TCP listeners and unconnected UDP workers, duplicate
 * the descriptor per loop and let the kernel service one shared queue.
 * Only bind and close take the lock. Never touch another loop's uv handles. */
typedef struct SharedListener {
    struct SharedListener *next;
    struct sockaddr_storage address;
    int fd, backlog;
    bool ipv6Only, udp;
} SharedListener;

static pthread_mutex_t listenerLock = PTHREAD_MUTEX_INITIALIZER;
static SharedListener *listeners;

static void detach_listener(SharedListener *entry) {
    if (!entry) return;
    pthread_mutex_lock(&listenerLock);
    SharedListener **slot = &listeners;
    while (*slot && *slot != entry) slot = &(*slot)->next;
    if (*slot) *slot = entry->next;
    pthread_mutex_unlock(&listenerLock);
}
#endif

/* Only live resources join the owner list. Immutable metadata and packet
 * snapshots need no shutdown hook. */
struct lm_IO {
#ifdef __APPLE__
    SharedListener *shared;
#endif
    lmk_Runtime *owner;
    lm_IO *next, **link;
    lmk_UvHandleBase *base;
    uv_dir_t *directory;
    uv_statfs_t *space;
    uv_file fd;
    lm_Task *active;
    bool closed, eof, append, sharedUdp;
    int64_t localPort, peerPort;
    lmk_String peer, text;
    unsigned flags;
    uv_stat_t stat;
};

#ifdef __APPLE__
/* The registry node must outlive dispose even when an arena spans chunks.
 * Allocate it with its owner and only for listeners requesting port reuse. */
typedef struct {
    lm_IO io;
    SharedListener entry;
} ReusableServer;
#endif

static lm_IO *object(lmk_Runtime *owner) {
    lm_IO *io = lm_new_block(sizeof(*io));
    *io = (lm_IO){.owner = owner, .fd = -1};
    return io;
}

static void dispose(void *raw);

static void track(lm_IO *io) {
    // Operations retain the object's arena until their callbacks finish.
    // An idle open descriptor must not itself keep that arena alive.
    lmk_alloc_getChunk(io)->deallocator=dispose;
    io->link = &io->owner->ioObjects;
    io->next = *io->link;
    if (io->next) io->next->link = &io->next;
    *io->link = io;
}

static void forget(lm_IO *io) {
    if (io->base && io->base->handle->type == UV_TTY) {
        lmk_uv_tty_set_mode((lmk_UvTty *)io->base, UV_TTY_MODE_NORMAL);
        io->owner->inputBusy = false;
    }
    io->closed = true;
    if (!io->link) return;
    *io->link = io->next;
    if (io->next) io->next->link = io->link;
    io->link = NULL;
    io->next = NULL;
}

/* Explicit close unlinks first. The native resource has a separate libuv
 * lifetime, so the close callback never needs to touch the Landmark object. */
static void dispose(void *raw){
    lm_IO *io=raw;
    if(!io->link)return;
    // Restore terminal settings before uv_close can invalidate the fd.
    forget(io);
#ifdef __APPLE__
    // Unpublish before libuv can close and the OS can recycle this number.
    detach_listener(io->shared);
#endif
    if(io->base)lmk_uv_handle_close(io->base);
    else if (io->directory) {
        uv_fs_t req;
        uv_fs_closedir(NULL, &req, io->directory, NULL);
        uv_fs_req_cleanup(&req);
        io->directory = NULL;
    }
    else if(io->fd>=0)close(io->fd);
}

/* The timer outlives the request arena, including during asynchronous close.
 * Only an armed timer borrows a request. Both callbacks run on the same loop. */
typedef struct lm_StreamDeadline {
    uv_timer_t timer;
    lmk_Lifetime *arena;
    lmk_UvRequest *request;
    bool expired;
} StreamDeadline;

static void deadline_closed(uv_handle_t *handle) {
    StreamDeadline *watch = handle->data;
    lmk_lifetime_retire(watch->arena);
}

static void deadline_elapsed(uv_timer_t *timer) {
    StreamDeadline *watch = timer->data;
    // Completion may already have queued the waiter during the previous poll.
    if (lmk_uv_request_is_complete(watch->request)) return;
    watch->expired = true;
    lmk_uv_request_cancel(watch->request);
}

/* Idle listeners are unreferenced. An outstanding accept holds a loop
 * reference until it completes, so an unused listener cannot strand main. */
void lm_io_shutdown(lmk_Runtime *runtime) {
    while (runtime->ioObjects) {
        dispose(runtime->ioObjects);
    }
    while (runtime->idleDeadlineCount) {
        StreamDeadline *watch = runtime->idleDeadlines[--runtime->idleDeadlineCount];
        uv_close((uv_handle_t *)&watch->timer, deadline_closed);
    }
    while (runtime->idleScratchCount)
        lmk_lifetime_retire(runtime->idleScratch[--runtime->idleScratchCount]);
}

/* Keep each pipe in an independent native arena through uv_close. The
 * Landmark object, outstanding reads and writes use the usual I/O ledger. */
static lm_IO *pipe_endpoint(uv_stream_t **stream, bool ipc) {
    lmk_Runtime *rt = lmk_task_current()->runtime;
    lm_IO *io = object(rt);
    lmk_Lifetime *resource = lmk_lifetime_new(rt->owner);
    lmk_Context ctx = {.staticLifetime = __static};
    io->base = &lmk_uv_pipe_new(resource, rt->owner, ctx, ipc)->base;
    bool opened = atomic_load(&io->base->open);
    lmk_lifetime_retire(resource);
    if (!opened) return NULL;
    track(io);
    *stream = (uv_stream_t *)io->base->handle;
    return io;
}

lm_IO *lm_process_pipe(uv_stream_t **stream) {
    return pipe_endpoint(stream, false);
}

/* Cancellation can originate in a libuv callback without a current task. */
void lm_process_pipe_close(lm_IO *io) {
    if (io) dispose(io);
}

static lm_IO *checked(lm_IO *const *self) {
    if (!self || !*self || !lmk_task_current() || (*self)->owner != lmk_task_current()->runtime)
        lm_fail("Invalid I/O object or event loop");
    return *self;
}

uv_handle_t *lm_io_handle(lm_IO *const *self) {
    lm_IO *io = checked(self);
    if (io->closed || !io->base || atomic_load(&io->base->closing)) {
        lm_uv_error(UV_EBADF);
        return NULL;
    }
    return io->base->handle;
}

void lm_io_close(lm_IO *const *self) {
    lm_IO *io = checked(self);
    if (io->closed) return;
    dispose(io);
}

int64_t lm_io_local_port(lm_IO *const *self) { return checked(self)->localPort; }
int64_t lm_io_peer_port(lm_IO *const *self) { return checked(self)->peerPort; }
lmk_String lm_io_peer_address(lm_IO *const *self) { return checked(self)->peer; }
lmk_String lm_packet_data(lm_IO *const *self) { return checked(self)->text; }
bool lm_packet_truncated(lm_IO *const *self) { return checked(self)->flags & UV_UDP_PARTIAL; }
int64_t lm_stat_size(lm_IO *const *self) { return checked(self)->stat.st_size; }
int64_t lm_stat_modified(lm_IO *const *self) { return checked(self)->stat.st_mtim.tv_sec; }
bool lm_stat_directory(lm_IO *const *self) { return S_ISDIR(checked(self)->stat.st_mode); }
bool lm_stat_file(lm_IO *const *self) { return S_ISREG(checked(self)->stat.st_mode); }
lmk_String lm_io_local_address(lm_IO *const *self) { return checked(self)->text; }
lmk_String lm_file_path(lm_IO *const *self) { return checked(self)->text; }
lmk_String lm_event_name(lm_IO *const *self) { return checked(self)->text; }
bool lm_event_renamed(lm_IO *const *self) { return checked(self)->flags & UV_RENAME; }
bool lm_event_changed(lm_IO *const *self) { return checked(self)->flags & UV_CHANGE; }

static lmk_String text(const char *data) {
    return lm_text(data, data ? strlen(data) : 0);
}

/* Paths and hostnames are the only C strings in the API. Payloads always
 * carry a separate byte count and can include embedded NUL bytes. */
static char *cstring(lmk_TaskScope scope, lmk_String value) {
    if (!value.length || value.length > INT_MAX || memchr(value.data, 0, value.length)) return NULL;
    char *path = lmk_chunk_alloc(scope.lifetime, value.length + 1, lmk_TypeByte);
    memcpy(path, value.data, value.length);
    path[value.length] = 0;
    return path;
}

static int endpoint(struct sockaddr *address, int64_t *port, lmk_String *name) {
    char buffer[INET6_ADDRSTRLEN];
    int status;
    if (address->sa_family == AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)address;
        *port = ntohs(in->sin_port);
        status = uv_ip4_name(in, buffer, sizeof(buffer));
    } else if (address->sa_family == AF_INET6) {
        struct sockaddr_in6 *in = (struct sockaddr_in6 *)address;
        *port = ntohs(in->sin6_port);
        status = uv_ip6_name(in, buffer, sizeof(buffer));
    } else return UV_EAFNOSUPPORT;
    if (!status && name) *name = text(buffer);
    return status;
}

static int socket_names(lm_IO *io, bool peer) {
    struct sockaddr_storage storage;
    struct sockaddr *address = (struct sockaddr *)&storage;
    int size = sizeof(storage);
    uv_handle_t *handle = io->base->handle;
    int status = handle->type == UV_UDP
        ? uv_udp_getsockname((uv_udp_t *)handle, address, &size)
        : uv_tcp_getsockname((uv_tcp_t *)handle, address, &size);
    if (!status) status = endpoint(address, &io->localPort, &io->text);
    if (status || !peer) return status;
    size = sizeof(storage);
    status = uv_tcp_getpeername((uv_tcp_t *)handle, address, &size);
    return status ? status : endpoint(address, &io->peerPort, &io->peer);
}

/* Apply port sharing independently of address reuse, including with the
 * bundled pre-1.49 libuv headers. Never silently drop the requested option. */
static int enable_reuse_port(int fd) {
#if defined(SO_REUSEPORT_LB) || defined(SO_REUSEPORT)
#ifdef SO_REUSEPORT_LB
    const int option = SO_REUSEPORT_LB;
#else
    const int option = SO_REUSEPORT;
#endif
    int enabled = 1;
    return setsockopt(fd, SOL_SOCKET, option, &enabled, sizeof(enabled)) < 0
        ? uv_translate_sys_error(errno) : 0;
#else
    (void)fd;
    return UV_ENOTSUP;
#endif
}

/* Set the option before binding. libuv owns the descriptor only on
 * success. Every later error uses the standard handle close path. */
static int open_reusable(uv_handle_t *handle, int family) {
    int kind = handle->type == UV_UDP ? SOCK_DGRAM : SOCK_STREAM;
#ifdef SOCK_CLOEXEC
    kind |= SOCK_CLOEXEC;
#endif
    int fd = socket(family, kind, 0);
    if (fd < 0) return uv_translate_sys_error(errno);
#ifndef SOCK_CLOEXEC
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
        int error = uv_translate_sys_error(errno);
        close(fd);
        return error;
    }
#endif
    int rc = enable_reuse_port(fd);
    if (!rc) rc = handle->type == UV_UDP ? uv_udp_open((uv_udp_t *)handle, fd)
                                         : uv_tcp_open((uv_tcp_t *)handle, fd);
    if (rc) close(fd);
    return rc;
}

#ifdef __APPLE__
/* Compare numeric endpoints without sockaddr padding. Port zero must always
 * allocate a new endpoint, whose actual port can then be joined by peers. */
static bool same_endpoint(const struct sockaddr *a, const struct sockaddr *b) {
    if (a->sa_family != b->sa_family) return false;
    if (a->sa_family == AF_INET) {
        const struct sockaddr_in *x = (const struct sockaddr_in *)a, *y = (const struct sockaddr_in *)b;
        return x->sin_port == y->sin_port && x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)a, *y = (const struct sockaddr_in6 *)b;
    return x->sin6_port == y->sin6_port && x->sin6_scope_id == y->sin6_scope_id &&
        memcmp(&x->sin6_addr, &y->sin6_addr, sizeof(x->sin6_addr)) == 0;
}

/* Called with listenerLock held. No task may suspend during publication. */
static int join_listener(lm_IO *io, const struct sockaddr *address, SharedListener *entry) {
    uv_handle_t *handle = io->base->handle;
    SharedListener *peer = listeners;
    while (peer && (peer->udp != entry->udp ||
           !same_endpoint(address, (const struct sockaddr *)&peer->address)))
        peer = peer->next;
    int rc;
    if (peer) {
        if (entry->ipv6Only != peer->ipv6Only || entry->backlog != peer->backlog)
            return UV_EINVAL;
        int copy = fcntl(peer->fd, F_DUPFD_CLOEXEC, 0);
        if (copy < 0) return uv_translate_sys_error(errno);
        rc = entry->udp ? uv_udp_open((uv_udp_t *)handle, copy) : uv_tcp_open((uv_tcp_t *)handle, copy);
        if (rc) close(copy);
    } else {
        rc = open_reusable(handle, address->sa_family);
        if (!rc) {
            rc = entry->udp
                ? uv_udp_bind((uv_udp_t *)handle, address, entry->ipv6Only ? UV_UDP_IPV6ONLY : 0)
                : uv_tcp_bind((uv_tcp_t *)handle, address, entry->ipv6Only ? UV_TCP_IPV6ONLY : 0);
        }
    }
    if (!rc && !entry->udp) rc = lmk_uv_listen(io->base, entry->backlog);
    int size = sizeof(entry->address);
    struct sockaddr *local = (struct sockaddr *)&entry->address;
    if (!rc) rc = entry->udp ? uv_udp_getsockname((uv_udp_t *)handle, local, &size)
                             : uv_tcp_getsockname((uv_tcp_t *)handle, local, &size);
    if (!rc) rc = uv_fileno(handle, &entry->fd);
    if (!rc) {
        entry->next = listeners;
        listeners = entry;
        io->shared = entry;
    }
    return rc;
}

/* The registry is process-local. Each loop owns and closes its descriptor. */
static int share_queue(lm_IO *io, const struct sockaddr *address, const Operation *op) {
    SharedListener *entry = &((ReusableServer *)io)->entry;
    *entry = (SharedListener){.backlog = (int)op->backlog, .ipv6Only = op->ipv6Only,
                              .udp = op->kind == UDP_BIND};
    pthread_mutex_lock(&listenerLock);
    int rc = join_listener(io, address, entry);
    pthread_mutex_unlock(&listenerLock);
    return rc;
}
#endif

/* A normal bind never joins a reuse group. On platforms with native
 * distribution each event loop independently sets SO_REUSEPORT and binds. */
static int bind_server(lm_IO *io, const struct sockaddr *address, const Operation *op) {
    if (op->ipv6Only && address->sa_family != AF_INET6) return UV_EINVAL;
#ifdef __APPLE__
    if ((op->kind == OP_TCP_LISTEN && op->reusePort) || op->sharedUdp)
        return share_queue(io, address, op);
#endif
    int rc = 0;
    if (op->kind == UDP_BIND) {
        if (op->reusePort) {
            uv_os_fd_t fd;
            rc = uv_fileno(io->base->handle, &fd);
            if (!rc) rc = enable_reuse_port(fd);
        }
        return rc ? rc : lmk_uv_udp_bind((lmk_UvUdp *)io->base, address,
            (op->enabled ? UV_UDP_REUSEADDR : 0) | (op->ipv6Only ? UV_UDP_IPV6ONLY : 0));
    }
    if (op->reusePort) rc = open_reusable(io->base->handle, address->sa_family);
    if (!rc) rc = lmk_uv_tcp_bind((lmk_UvTcp *)io->base, address, op->ipv6Only ? UV_TCP_IPV6ONLY : 0);
    return rc ? rc : lmk_uv_listen(io->base, (int)op->backlog);
}

/* The candidate belongs to this operation until publication. In particular,
 * cancellation after a successful connect/accept must close the candidate,
 * never the listening socket or an unrelated connection. */
static int open_socket(Operation *op, lmk_TaskScope scope, void *out) {
    lmk_Thread *thread = scope.thread;
    lmk_Runtime *rt = thread->runtime;
    lmk_Context ctx = scope.context;
    bool pipe = op->kind == PIPE_CONNECT || op->kind == PIPE_LISTEN || op->kind == PIPE_ACCEPT;
    bool listener = op->kind == OP_TCP_LISTEN || op->kind == PIPE_LISTEN;
    bool accept = op->kind == TCP_ACCEPT || op->kind == PIPE_ACCEPT;
    if (listener && (op->backlog < 1 || op->backlog > INT_MAX)) return UV_EINVAL;
    char *name = accept ? NULL : cstring(scope, pipe ? op->path : op->address);
    if (!accept && !name) return UV_EINVAL;
    struct sockaddr_storage address;
    if (!accept && !pipe && (op->port < (op->kind == TCP_CONNECT) || op->port > 65535 ||
            lmk_io_parse_ip_address(name, (int)op->port, &address))) return UV_EINVAL;

    lm_IO *io;
    bool eagerUdp = op->kind == UDP_BIND && op->reusePort;
#ifdef __APPLE__
    if ((op->kind == OP_TCP_LISTEN && op->reusePort) || op->sharedUdp) {
        eagerUdp = false;  // The registry opens or duplicates the socket.
        ReusableServer *server = lm_new_block(sizeof(*server));
        io = &server->io;
        *io = (lm_IO){.owner = rt, .fd = -1};
    } else
#endif
        io = object(rt);
    io->sharedUdp = op->sharedUdp;
    // Requests are shorter-lived than a connected socket. Retire this
    // separate arena once its handle holds the pin. Closing releases it.
    lmk_Lifetime *resource=lmk_lifetime_new(thread);
    int status = 0;
    if (pipe) io->base = &lmk_uv_pipe_new(resource, thread, ctx, 0)->base;
    else if (op->kind == UDP_BIND)
        io->base = &lmk_uv_udp_new_ex(resource, thread, ctx,
            eagerUdp ? address.ss_family : AF_UNSPEC, &status)->base;
    else io->base = &lmk_tcp_new(resource, thread, ctx)->base;
    bool opened=atomic_load(&io->base->open);
    lmk_lifetime_retire(resource);
    if (!opened) return status ? status : UV_EIO;
    if (accept) {
        lmk_UvHandleBase *server = op->object->base;
        if (server->pendingAccept) status = UV_EBUSY;
        else if (server->connectionReady) {
            // libuv already accepted a descriptor between waiters. Consume
            // it on this loop without manufacturing a completed request or
            // toggling the listener's reference count. The usual ownership
            // and cancellation checks below still apply to the new client.
            server->connectionReady = false;
            status = uv_accept((uv_stream_t *)server->handle, (uv_stream_t *)io->base->handle);
        } else {
            uv_ref(server->handle);
            lmk_UvRequest *request = pipe
                ? lmk_uv_pipe_accept(scope.lifetime, rt, NULL, ctx, (lmk_UvPipe *)server, (lmk_UvPipe *)io->base, 1)
                : lmk_tcp_accept(scope, (lmk_UvTcp *)server, (lmk_UvTcp *)io->base, 1);
            status = lm_wait_request(request);
            if (!server->pendingAccept && !atomic_load(&server->closing)) uv_unref(server->handle);
        }
    } else if (listener || op->kind == UDP_BIND) {
        if (pipe) {
            status = lmk_uv_pipe_bind((lmk_UvPipe *)io->base, name);
            if (!status) status = lmk_uv_listen(io->base, (int)op->backlog);
        } else {
            status = bind_server(io, (struct sockaddr *)&address, op);
        }
        if (!status && listener) uv_unref(io->base->handle);
    } else {
        status = lm_wait_request(pipe
            ? lmk_uv_pipe_connect(scope.lifetime, rt, NULL, ctx, (lmk_UvPipe *)io->base, name)
            : lmk_tcp_connect(scope, (lmk_UvTcp *)io->base, name, (int)op->port));
    }
    if (!status && !pipe) status = socket_names(io, !listener && op->kind != UDP_BIND);
    if (status || lm_task_should_cancel()) {
#ifdef __APPLE__
        detach_listener(io->shared);
#endif
        lmk_uv_handle_close(io->base);
        return status;
    }
    track(io);
    *(lm_IO **)out = io;
    return 0;
}

/* uv_write2 can retain its send handle while the channel is backpressured.
 * Duplicate the descriptor before yielding so closing an alias cannot turn a
 * pending transfer into a dangling pointer or a transfer of a reused fd. */
static int pass_handle(Operation *op, lmk_TaskScope scope, lmk_IoBuffer *buffer, void *out) {
    lm_IO *other = op->second;
    uv_pipe_t *pipe = (uv_pipe_t *)op->object->base->handle;
    if (!pipe->ipc || !buffer->length || !other || other == op->object)
        return UV_EINVAL;
    if (other->closed || other->owner != scope.thread->runtime)
        return UV_EBADF;
    uv_handle_t *original = other->base->handle;
    uv_os_fd_t fd;
    int status = uv_fileno(original, &fd);
    if (status) return status;
    int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) return uv_translate_sys_error(errno);
    bool tcp = original->type == UV_TCP;
    lmk_UvHandleBase *transfer = tcp
        ? &lmk_uv_tcp_new(scope.lifetime, scope.thread, scope.context)->base
        : &lmk_uv_pipe_new(scope.lifetime, scope.thread, scope.context, 0)->base;
    if (!atomic_load(&transfer->open)) {
        close(copy);
        return UV_EIO;
    }
    status = tcp ? uv_tcp_open((uv_tcp_t *)transfer->handle, copy)
                 : uv_pipe_open((uv_pipe_t *)transfer->handle, copy);
    if (status) {
        close(copy);
    } else {
        lmk_UvRequest *request = lmk_uv_stream_pass(scope, (uv_stream_t *)pipe, buffer,
                                                   (uv_stream_t *)transfer->handle);
        status = lm_wait_request(request);
        if (!status) *(int64_t *)out = request->result;
    }
    lmk_uv_handle_close(transfer);
    return status;
}

static int network(Operation *op, lmk_TaskScope scope, lmk_IoBuffer *buffer, void *out) {
    lm_IO *io = op->object;
    uv_stream_t *stream = (uv_stream_t *)io->base->handle;
    lmk_Runtime *rt = scope.thread->runtime;
    lmk_UvUdp *udp = (lmk_UvUdp *)io->base;
    lmk_UvRequest *request;
    switch (op->kind) {
    case STREAM_READ:
        if (io->eof) { *(lmk_String *)out = text(""); return 0; }
        request = lmk_uv_stream_read(scope.lifetime, rt, NULL, scope.context, stream, buffer);
        break;
    case STREAM_WRITE:
        request = lmk_uv_stream_write(scope.lifetime, rt, NULL, scope.context, stream, buffer);
        break;
    case STREAM_SHUTDOWN:
        request = lmk_uv_stream_shutdown(scope.lifetime, rt, NULL, scope.context, stream);
        break;
    case UDP_RECEIVE:
        request = lmk_udp_recv(scope, udp, buffer, 0);
        break;
    case UDP_SEND:
        request = lmk_udp_send_to(scope, udp, buffer, NULL);
        break;
    default: {
        char *name = cstring(scope, op->address);
        if (!name || op->port < 1 || op->port > 65535) return UV_EINVAL;
        if (op->kind == UDP_CONNECT)
            return io->sharedUdp ? UV_ENOTSUP : lmk_udp_connect(udp, name, (int)op->port);
        request = lmk_udp_send(scope, udp, buffer, name, (int)op->port);
    }
    }
    int status = lm_wait_request(request);
    if (status == UV_EOF && op->kind == STREAM_READ) {
        io->eof = true;
        status = 0;
    }
    if (status) return status;
    if (op->kind == UDP_RECEIVE) {
        lm_IO *packet = object(rt);
        packet->text = lm_text(buffer->data, buffer->length);
        packet->flags = request->flags;
        status = endpoint((struct sockaddr *)&request->address, &packet->peerPort, &packet->peer);
        *(lm_IO **)out = packet;
    } else if (op->kind == STREAM_READ) *(lmk_String *)out = lm_text(buffer->data, buffer->length);
    else if (op->kind != STREAM_SHUTDOWN) *(int64_t *)out = request->result;
    return status;
}

static int resolve(Operation *op, lmk_TaskScope scope, void *out) {
    if (op->kind == DNS_REVERSE) {
        struct sockaddr_storage address;
        int status = lmk_io_parse_ip_address(cstring(scope, op->address), 0, &address);
        if (status) return status;
        lmk_UvRequest *req = lmk_dns_reverse_task(scope, (struct sockaddr *)&address, 0);
        status = lm_wait_request(req);
        if (!status) *(lmk_String *)out = text(req->primaryText);
        return status;
    }
    char *host = cstring(scope, op->host);
    if (!host) return UV_EINVAL;
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM};
    lmk_UvRequest *req = lmk_dns_resolve_task(scope, host, NULL, &hints);
    int status = lm_wait_request(req);
    if (status) return status;
    struct addrinfo *list = req->pointerResult;
    if (!list) return UV_ENOENT;
    if (op->kind == DNS_RESOLVE) {
        char address[INET6_ADDRSTRLEN];
        status = lmk_dns_first_address(list, address, sizeof(address), AF_UNSPEC);
        if (!status) *(lmk_String *)out = text(address);
    } else {
        size_t count = 0;
        for (struct addrinfo *ai = list; ai; ai = ai->ai_next) count++;
        lmk_Array result = lm_array(NULL, count, sizeof(lmk_String));
        size_t i = 0;
        for (struct addrinfo *ai = list; ai; ai = ai->ai_next) {
            int64_t port;
            status = endpoint(ai->ai_addr, &port, &((lmk_String *)result.data)[i++]);
            if (status) break;
        }
        *(lmk_Array *)out = result;
    }
    lmk_dns_free_result(list);
    return status;
}

/* A short write advances both the data pointer and any explicit file offset.
 * Never retry after cancellation. Previous writes may already be visible. */
static int write_file(lmk_TaskScope scope, uv_file fd, lmk_IoBuffer *buffer, int64_t offset, void *out) {
    size_t total = 0;
    while (buffer->length && !lm_task_should_cancel()) {
        lmk_UvRequest *req = lmk_fs_write_task(scope, fd, buffer, offset);
        int status = lm_wait_request(req);
        if (status) return status;
        if (req->result <= 0 || (size_t)req->result > buffer->length) return UV_EIO;
        total += req->result;
        buffer->data += req->result;
        buffer->capacity -= req->result;
        buffer->length -= req->result;
        if (offset >= 0) offset += req->result;
    }
    *(int64_t *)out = (int64_t)total;
    return 0;
}

static int file_operation(Operation *op, lmk_TaskScope scope, lmk_IoBuffer *buffer, void *out) {
    lm_IO *io = op->object;
    int64_t offset = -1;
    if (op->kind == FILE_READ_AT || op->kind == FILE_WRITE_AT) {
        if (op->offset < 0 || (uint64_t)op->offset > INT64_MAX - buffer->capacity ||
            (io->append && op->kind == FILE_WRITE_AT)) return UV_EINVAL;
        offset = op->offset;
    }
    switch (op->kind) {
    case FILE_READ:
    case FILE_READ_AT: {
        int status = lm_wait_request(lmk_fs_read_task(scope, io->fd, buffer, offset));
        if (!status) *(lmk_String *)out = lm_text(buffer->data, buffer->length);
        return status;
    }
    case FILE_WRITE:
    case FILE_WRITE_AT: return write_file(scope, io->fd, buffer, offset, out);
    case FILE_SYNC:
    case FILE_TRUNCATE:
        if (op->length < 0) return UV_EINVAL;
        return lm_wait_request(lmk_uv_fs_change(scope, op->kind == FILE_SYNC ? UV_FS_FSYNC : UV_FS_FTRUNCATE,
                                              io->fd, NULL, NULL, op->length));
    case FILE_CLOSE: {
        int status = lm_wait_request(lmk_fs_close_task(scope, io->fd));
        /* Retrying a failed close can close a descriptor reused by another file. */
        forget(io);
        io->fd = -1;
        return status;
    }
    default: return UV_EINVAL;
    }
}

/* Queue behind the operation that owns the descriptor. Re-check after waking
 * because multiple callers may have been released by the same completion.
 * A cancelled waiter must not interrupt another user's read or close. */
static int serialize_file(Operation *op, lmk_TaskScope scope, lmk_IoBuffer *buffer, void *out) {
    lm_IO *io = op->object;
    while (io->active) {
        lm_AwaitStatus status = lm_await_discard(io->active);
        if (status == LM_AWAIT_CALLER_CANCELLED) return UV_ECANCELED;
    }
    if (io->closed) return op->kind == FILE_CLOSE ? 0 : UV_EBADF;
    io->active = lmk_task_current()->landmarkHandle;
    int status = file_operation(op, scope, buffer, out);
    io->active = NULL;
    return status;
}

static int filesystem(Operation *op, lmk_TaskScope scope, void *out) {
    char *path = cstring(scope, op->path);
    if (!path) return UV_EINVAL;
    lmk_Runtime *rt = scope.thread->runtime;
    lmk_UvRequest *req;
    lmk_UvHandleBase *watcher = NULL;
    switch (op->kind) {
    case FILE_OPEN:
    case FILE_UPDATE:
    case FILE_CREATE:
    case FILE_APPEND: {
        int flags = op->kind == FILE_OPEN ? O_RDONLY : op->kind == FILE_UPDATE ? O_RDWR :
                    O_RDWR | O_CREAT | (op->kind == FILE_CREATE ? O_TRUNC : O_APPEND);
        req = lmk_fs_open_task(scope, path, flags, 0666);
        int status = lm_wait_request(req);
        if (status) return status;
        if (lm_task_should_cancel()) {
            lm_wait_request(lmk_fs_close_task(scope, (uv_file)req->result));
            return UV_ECANCELED;
        }
        lm_IO *file = object(rt);
        file->fd = (uv_file)req->result;
        file->text = text(path);
        file->append = op->kind == FILE_APPEND;
        track(file);
        *(lm_IO **)out = file;
        return 0;
    }
    case FS_STAT: req = lmk_fs_stat_task(scope, path); break;
    case FS_LIST: req = lmk_fs_scandir_task(scope, path, 0); break;
    case FS_WATCH:
    case FS_POLL: {
        /* The scratch arena remains pinned through the close callback. */
        if (op->kind == FS_WATCH) {
            lmk_UvFsEvent *watch = lmk_uv_fs_event_new(scope.lifetime, scope.thread, scope.context);
            watcher = &watch->base;
            if (!atomic_load(&watcher->open)) return UV_EIO;
            req = lmk_uv_fs_event_wait(scope.lifetime, rt, NULL, scope.context, watch, path, 0);
        } else {
            if (op->interval <= 0 || op->interval > UINT_MAX) return UV_EINVAL;
            lmk_UvFsPoll *poll = lmk_uv_fs_poll_new(scope.lifetime, scope.thread, scope.context);
            watcher = &poll->base;
            if (!atomic_load(&watcher->open)) return UV_EIO;
            req = lmk_uv_fs_poll_wait(scope.lifetime, rt, NULL, scope.context, poll, path, (unsigned)op->interval);
        }
        break;
    }
    default: {
        char *dest = cstring(scope, op->destination);
        if ((op->kind == FS_RENAME || op->kind == FS_COPY) && !dest) return UV_EINVAL;
        uv_fs_type kind = op->kind == FS_MKDIR ? UV_FS_MKDIR :
                          op->kind == FS_RMDIR ? UV_FS_RMDIR :
                          op->kind == FS_REMOVE ? UV_FS_UNLINK :
                          op->kind == FS_RENAME ? UV_FS_RENAME : UV_FS_COPYFILE;
        return lm_wait_request(lmk_uv_fs_change(scope, kind, -1, path, dest, 0));
    }
    }
    int status = lm_wait_request(req);
    if (watcher) lmk_uv_handle_close(watcher);
    if (status) return status;
    if (op->kind == FS_LIST) {
        lmk_Array names = lm_array(NULL, req->entryCount, sizeof(lmk_String));
        for (size_t i = 0; i < names.length; i++)
            ((lmk_String *)names.data)[i] = text(req->entries[i].name);
        *(lmk_Array *)out = names;
    } else {
        lm_IO *info = object(rt);
        info->stat = req->currentStat;
        info->flags = req->events;
        if (req->primaryText) info->text = text(req->primaryText);
        *(lm_IO **)out = info;
    }
    return 0;
}

static int console_read(lmk_TaskScope scope, lmk_IoBuffer *buffer, void *out) {
    lmk_Runtime *rt = scope.thread->runtime;
    if (rt->inputBusy) return UV_EBUSY;
    rt->inputBusy = true;
    int status;
    uv_handle_type kind = uv_guess_handle(STDIN_FILENO);
    if (kind == UV_TTY) {
        status = lm_wait_request(lmk_console_read_async(scope.lifetime, scope.thread, scope.context, NULL, buffer));
    } else if (kind == UV_NAMED_PIPE) {
        /* A pipe may stay empty indefinitely. Use a stoppable stream reader
         * instead of leaving a blocked read on the worker pool. */
        lmk_UvPipe *pipe = lmk_uv_pipe_new(scope.lifetime, scope.thread, scope.context, 0);
        int fd = dup(STDIN_FILENO);
        status = fd < 0 || !atomic_load(&pipe->base.open) ? UV_EIO : lmk_uv_pipe_open(pipe, fd);
        if (status && fd >= 0) close(fd);
        if (!status) status = lm_wait_request(lmk_uv_stream_read(scope.lifetime, rt, NULL, scope.context,
                                                            (uv_stream_t *)&pipe->handle, buffer));
        if (atomic_load(&pipe->base.open)) lmk_uv_handle_close(&pipe->base);
    } else {
        status = lm_wait_request(lmk_fs_read_task(scope, STDIN_FILENO, buffer, -1));
    }
    rt->inputBusy = false;
    if (status == UV_EOF) status = 0;
    if (!status) *(lmk_String *)out = lm_text(buffer->data, buffer->length);
    return status;
}

/* Validate before pinning a request. Directory batches borrow scratch storage
 * only through cleanup. Every published name and stat record is copied. */
static int submit_fs(Operation *op, lmk_TaskScope scope, void *out) {
    lm_IO *io = op->object;
    uv_fs_type kind = op->fsKind;
    uv_loop_t *loop = scope.thread->eventLoop;
    int64_t a = op->offset, b = op->length;
    char *path = io ? NULL : cstring(scope, op->path);
    char *dest = NULL;
    if (!io && !path)
        return UV_EINVAL;
    if (kind == UV_FS_LINK || kind == UV_FS_SYMLINK) {
        dest = cstring(scope, op->destination);
        if (!dest)
            return UV_EINVAL;
    }
    if (kind == UV_FS_ACCESS && (a < 0 || a > 7))
        return UV_EINVAL;
    if ((kind == UV_FS_CHMOD || kind == UV_FS_FCHMOD) && (a < 0 || a > 07777))
        return UV_EINVAL;
    if ((kind == UV_FS_CHOWN || kind == UV_FS_LCHOWN || kind == UV_FS_FCHOWN) &&
        (a < -1 || b < -1 || a >= UINT32_MAX || b >= UINT32_MAX))
        return UV_EINVAL;
    if (kind == UV_FS_SENDFILE && (a < 0 || b < 0 || b > INT64_MAX - a || (uint64_t)b > SIZE_MAX))
        return UV_EINVAL;
    if (kind == UV_FS_READDIR) {
        if (op->capacity <= 0 || op->capacity > 4096)
            return UV_EINVAL;
        io->directory->nentries = (size_t)op->capacity;
        io->directory->dirents = lmk_chunk_alloc(scope.lifetime, op->capacity * sizeof(uv_dirent_t), 0);
    }

    lmk_UvRequest *request = lmk_uv_fs_begin(scope);
    uv_fs_t *req = &request->req.fs;
    uv_fs_cb done = lmk_uv_fs_ready;
    int rc;
    switch (kind) {
    case UV_FS_LSTAT:
        rc = uv_fs_lstat(loop, req, path, done);
        break;
    case UV_FS_FSTAT:
        rc = uv_fs_fstat(loop, req, io->fd, done);
        break;
    case UV_FS_STATFS:
        rc = uv_fs_statfs(loop, req, path, done);
        break;
    case UV_FS_ACCESS:
        rc = uv_fs_access(loop, req, path, (int)a, done);
        break;
    case UV_FS_CHMOD:
        rc = uv_fs_chmod(loop, req, path, (int)a, done);
        break;
    case UV_FS_FCHMOD:
        rc = uv_fs_fchmod(loop, req, io->fd, (int)a, done);
        break;
    case UV_FS_FDATASYNC:
        rc = uv_fs_fdatasync(loop, req, io->fd, done);
        break;
    case UV_FS_CHOWN:
        rc = uv_fs_chown(loop, req, path, a, b, done);
        break;
    case UV_FS_FCHOWN:
        rc = uv_fs_fchown(loop, req, io->fd, a, b, done);
        break;
    case UV_FS_LCHOWN:
        rc = uv_fs_lchown(loop, req, path, a, b, done);
        break;
    case UV_FS_UTIME:
        rc = uv_fs_utime(loop, req, path, a / 1000.0, b / 1000.0, done);
        break;
    case UV_FS_LUTIME:
        rc = uv_fs_lutime(loop, req, path, a / 1000.0, b / 1000.0, done);
        break;
    case UV_FS_FUTIME:
        rc = uv_fs_futime(loop, req, io->fd, a / 1000.0, b / 1000.0, done);
        break;
    case UV_FS_LINK:
        rc = uv_fs_link(loop, req, path, dest, done);
        break;
    case UV_FS_SYMLINK:
        rc = uv_fs_symlink(loop, req, path, dest, 0, done);
        break;
    case UV_FS_REALPATH:
        rc = uv_fs_realpath(loop, req, path, done);
        break;
    case UV_FS_READLINK:
        rc = uv_fs_readlink(loop, req, path, done);
        break;
    case UV_FS_MKDTEMP:
        rc = uv_fs_mkdtemp(loop, req, path, done);
        break;
    case UV_FS_MKSTEMP:
        rc = uv_fs_mkstemp(loop, req, path, done);
        break;
    case UV_FS_OPENDIR:
        rc = uv_fs_opendir(loop, req, path, done);
        break;
    case UV_FS_READDIR:
        rc = uv_fs_readdir(loop, req, io->directory, done);
        break;
    case UV_FS_CLOSEDIR:
        rc = uv_fs_closedir(loop, req, io->directory, done);
        break;
    case UV_FS_SENDFILE:
        rc = uv_fs_sendfile(loop, req, op->second->fd, io->fd, a, (size_t)b, done);
        break;
    default:
        rc = UV_EINVAL;
        break;
    }
    lmk_uv_fs_submitted(request, rc);
    int status = lm_wait_request(request);
    if (!status) {
        lmk_Runtime *rt = scope.thread->runtime;
        switch (kind) {
        case UV_FS_LSTAT:
        case UV_FS_FSTAT:
        case UV_FS_STATFS: {
            lm_IO *info = object(rt);
            if (kind == UV_FS_STATFS) {
                info->space = lm_new_block(sizeof(*info->space));
                *info->space = *(uv_statfs_t *)req->ptr;
            } else
                info->stat = req->statbuf;
            *(lm_IO **)out = info;
            break;
        }
        case UV_FS_REALPATH:
        case UV_FS_READLINK:
            *(lmk_String *)out = text(req->ptr);
            break;
        case UV_FS_MKDTEMP:
            if (lm_task_should_cancel())
                rmdir(req->path);
            else
                *(lmk_String *)out = text(req->path);
            break;
        case UV_FS_MKSTEMP:
        case UV_FS_OPENDIR: {
            lm_IO *resource = object(rt);
            if (kind == UV_FS_OPENDIR)
                resource->directory = req->ptr;
            else {
                resource->fd = (uv_file)req->result;
                resource->text = text(req->path);
            }
            track(resource);
            if (lm_task_should_cancel()) {
                dispose(resource);
                if (kind == UV_FS_MKSTEMP)
                    unlink(req->path);
            } else
                *(lm_IO **)out = resource;
            break;
        }
        case UV_FS_READDIR: {
            lmk_Array names = lm_array(NULL, (size_t)req->result, sizeof(lmk_String));
            for (size_t i = 0; i < names.length; ++i)
                ((lmk_String *)names.data)[i] = text(io->directory->dirents[i].name);
            *(lmk_Array *)out = names;
            break;
        }
        case UV_FS_CLOSEDIR:
            io->directory = NULL;
            forget(io);
            break;
        case UV_FS_SENDFILE:
            *(int64_t *)out = req->result;
            break;
        default:
            break;
        }
    }
    uv_fs_req_cleanup(req);
    if (kind == UV_FS_READDIR) {
        io->directory->dirents = NULL;
        io->directory->nentries = 0;
    }
    return status;
}

/* Wait for both files to become free before claiming either. This prevents
 * opposite-direction transfers from deadlocking or racing a queued close. */
static int extended_fs(Operation *op, lmk_TaskScope scope, void *out) {
    lm_IO *first = op->object, *second = op->second;
    if (!first)
        return submit_fs(op, scope, out);
    if (op->fsKind == UV_FS_SENDFILE &&
        (!second || second == first || second->owner != first->owner || second->append))
        return UV_EINVAL;
    while (first->active || (second && second->active)) {
        lm_Task *busy = first->active ? first->active : second->active;
        if (lm_await_discard(busy) == LM_AWAIT_CALLER_CANCELLED)
            return UV_ECANCELED;
    }
    if (first->closed || (second && second->closed))
        return op->fsKind == UV_FS_CLOSEDIR ? 0 : UV_EBADF;
    first->active = lmk_task_current()->landmarkHandle;
    if (second)
        second->active = first->active;
    int status = submit_fs(op, scope, out);
    first->active = NULL;
    if (second)
        second->active = NULL;
    return status;
}

static int execute(Operation *op, lmk_TaskScope scope, void *out) {
    lm_IO *io = op->object;
    lmk_Runtime *rt = scope.thread->runtime;
    lmk_IoBuffer *buffer = NULL;
    /* A close interrupts already queued waits. A fresh wait on a closed
       timer is a bad handle, even if no operation ran between the calls. */
    if (op->kind == TIMER_NEXT && io->closed && op->enabled) return UV_ECANCELED;
    if (op->kind == FS_EXTENDED) return extended_fs(op, scope, out);
    if (io && (io->owner != rt || (io->closed && op->kind != FILE_CLOSE))) return UV_EBADF;
    switch (op->kind) {
    case FILE_READ: case FILE_READ_AT: case STREAM_READ: case UDP_RECEIVE: case CONSOLE_READ:
        if (op->capacity < 1 || op->capacity > INT_MAX) return UV_EINVAL;
        buffer = lmk_io_buffer_new(scope.lifetime, (size_t)op->capacity);
        break;
    case FILE_WRITE: case FILE_WRITE_AT: case PIPE_PASS: case STREAM_WRITE: case UDP_SEND: case UDP_SEND_TO:
    case CONSOLE_WRITE: case CONSOLE_ERROR:
        if (op->data.length > INT_MAX) return UV_EINVAL;
        buffer = lmk_io_buffer_new(scope.lifetime, op->data.length);
        buffer->length = op->data.length;
        if (buffer->length) memcpy(buffer->data, op->data.data, buffer->length);
        break;
    default: break;
    }

    switch (op->kind) {
    case PIPE_PASS:
        return pass_handle(op, scope, buffer, out);
    case OP_TCP_LISTEN: case TCP_CONNECT: case TCP_ACCEPT: case UDP_BIND:
    case PIPE_LISTEN: case PIPE_CONNECT: case PIPE_ACCEPT:
        if ((op->kind == TCP_ACCEPT || op->kind == PIPE_ACCEPT) && !io) return UV_EBADF;
        return open_socket(op, scope, out);
    case STREAM_READ: case STREAM_WRITE: case STREAM_SHUTDOWN:
    case UDP_RECEIVE: case UDP_SEND: case UDP_SEND_TO: case UDP_CONNECT:
        return io ? network(op, scope, buffer, out) : UV_EBADF;
    case DNS_RESOLVE: case DNS_ALL: case DNS_REVERSE:
        return resolve(op, scope, out);
    case FILE_READ: case FILE_READ_AT: case FILE_WRITE: case FILE_WRITE_AT:
    case FILE_SYNC: case FILE_TRUNCATE: case FILE_CLOSE:
        return io ? serialize_file(op, scope, buffer, out) : UV_EBADF;
    case TIMER_NEXT: {
        lmk_UvTimer *timer = (lmk_UvTimer *)io->base;
        if (op->generation != timer->generation) return UV_ECANCELED;
        lmk_UvRequest *req = lmk_uv_timer_next(scope, timer);
        int status = lm_wait_request(req);
        if (!status) *(int64_t *)out = req->result;
        return status;
    }
    case SIGNAL_WAIT: {
        if (op->number <= 0 || op->number > INT_MAX || sigaction((int)op->number, NULL, NULL) < 0 || op->number == SIGKILL || op->number == SIGSTOP)
            return UV_EINVAL;
        lmk_UvSignal *signal = lmk_uv_signal_new(scope.lifetime, scope.thread, scope.context);
        if (!atomic_load(&signal->base.open)) return UV_EIO;
        lmk_UvRequest *req = lmk_uv_signal_wait(scope.lifetime, rt, NULL, scope.context, signal, (int)op->number);
        int status = lm_wait_request(req);
        lmk_uv_handle_close(&signal->base);
        if (!status) *(int64_t *)out = req->result;
        return status;
    }
    case TERMINAL_OPEN: {
        if (rt->inputBusy) return UV_EBUSY;
        if (uv_guess_handle(STDIN_FILENO) != UV_TTY) return UV_ENOTTY;
        lmk_Lifetime *resource=lmk_lifetime_new(scope.thread);
        lmk_UvTty *tty = lmk_uv_tty_new(resource, scope.thread, scope.context, STDIN_FILENO, 1);
        bool opened=atomic_load(&tty->base.open);
        lmk_lifetime_retire(resource);
        if (!opened) return UV_EIO;
        rt->inputBusy = true;
        lm_IO *terminal = object(rt);
        terminal->base = &tty->base;
        track(terminal);
        *(lm_IO **)out = terminal;
        return 0;
    }
    case TERMINAL_MODE:
        if (!io) return UV_EBADF;
        return lmk_uv_tty_set_mode((lmk_UvTty *)io->base, op->enabled ? UV_TTY_MODE_RAW : UV_TTY_MODE_NORMAL);
    case CONSOLE_READ: return console_read(scope, buffer, out);
    case CONSOLE_WRITE: case CONSOLE_ERROR: {
        int fd = op->kind == CONSOLE_WRITE ? STDOUT_FILENO : STDERR_FILENO;
        if (fflush(fd == STDOUT_FILENO ? stdout : stderr)) return UV_EIO;
        return write_file(scope, fd, buffer, -1, out);
    }
    default: return filesystem(op, scope, out);
    }
}

/* Stream request structs and buffers live only through their native callback.
 * Return a small, unpinned arena to this loop after copying out the result.
 * Handle lifetimes, large reads and requests with deferred cleanup always
 * follow the full retirement path. Never recycle a user-visible lifetime. */
static bool stream_scratch(int kind) {
    return kind == TCP_ACCEPT || kind == STREAM_READ || kind == STREAM_WRITE || kind == STREAM_SHUTDOWN;
}

static void release_scratch(lmk_Runtime *rt, lmk_Lifetime *scratch, bool reusable) {
    if (reusable && lmk_lifetime_canRelease(scratch) && !scratch->arena->next &&
        scratch->arena->capacity <= 65536 &&
        rt->idleScratchCount < sizeof(rt->idleScratch) / sizeof(rt->idleScratch[0])) {
        for (lmk_Chunk *c = scratch->head; c; c = c->next) {
            if (c->deallocator || c->valueDrop) {
                lmk_lifetime_retire(scratch);
                return;
            }
        }
        // Forget every address before recycling storage. The allocator
        // zeroes the full header and payload on each subsequent allocation.
        scratch->rangeCount = scratch->length = scratch->size = 0;
        scratch->head = scratch->tail = NULL;
        scratch->arena->size = 0;
        rt->idleScratch[rt->idleScratchCount++] = scratch;
        return;
    }
    lmk_lifetime_retire(scratch);
}

static lmk_Lifetime *take_scratch(lmk_Runtime *rt, bool reusable) {
    return reusable && rt->idleScratchCount
        ? rt->idleScratch[--rt->idleScratchCount] : lmk_lifetime_new(rt->owner);
}

/* Arm before submitting I/O so setup failure cannot leave a borrowed buffer
 * in flight. libuv uses its cached loop clock when starting relative timers. */
static int arm_deadline(lmk_Runtime *rt, int64_t deadline, StreamDeadline **out) {
    uv_update_time(rt->loop);
    int64_t now = lm_monotonic_ms();
    if (deadline <= now) return UV_ETIMEDOUT;
    StreamDeadline *watch;
    if (rt->idleDeadlineCount) {
        watch = rt->idleDeadlines[--rt->idleDeadlineCount];
    } else {
        lmk_Lifetime *arena = lmk_lifetime_new(rt->owner);
        watch = lmk_chunk_alloc(arena, sizeof(*watch), 0);
        int status = uv_timer_init(rt->loop, &watch->timer);
        if (status) {
            lmk_lifetime_retire(arena);
            return status;
        }
        watch->timer.data = watch;
        watch->arena = arena;
    }
    watch->expired = false;
    int status = uv_timer_start(&watch->timer, deadline_elapsed, (uint64_t)(deadline - now), 0);
    if (status) uv_close((uv_handle_t *)&watch->timer, deadline_closed);
    else *out = watch;
    return status;
}

/* The last pin of a managed arena can run its destructor immediately.
 * Only native retired handles need a second step to reclaim storage. */
static void release_handle_pin(lmk_Lifetime *handle) {
    if (!handle) return;
    bool retired = handle->retired;
    lmk_lifetime_unpin(handle);
    if (retired && lmk_lifetime_canRelease(handle)) lmk_lifetime_dealloc(handle);
}

/* A serial protocol already has a coroutine and immediately needs the result.
 * Park it directly. Its stack and input/output arenas remain live until the
 * real libuv callback, even on cancellation or expiry. An exclusive write or
 * shutdown may be aborted by closing the socket. Ordinary Task operations
 * leave abortStream unset so shared sockets retain their existing behavior. */
static int wait_tcp(lm_IO *io, int kind, lmk_IoBuffer *buffer, int64_t deadline) {
    lmk_Runtime *rt = io->owner;
    StreamDeadline *watch = NULL;
    int status = arm_deadline(rt, deadline, &watch);
    if (status) return status;
    lmk_Lifetime *handle = io->base->lifetime;
    lmk_lifetime_pin(handle);
    lmk_Lifetime *scratch = take_scratch(rt, true);
    lmk_Context ctx = {.staticLifetime = __static};
    uv_stream_t *stream = (uv_stream_t *)io->base->handle;
    if (kind == STREAM_READ) {
        watch->request = lmk_uv_stream_read(scratch, rt, NULL, ctx, stream, buffer);
    } else {
        watch->request = kind == STREAM_WRITE
            ? lmk_uv_stream_write(scratch, rt, NULL, ctx, stream, buffer)
            : lmk_uv_stream_shutdown(scratch, rt, NULL, ctx, stream);
        watch->request->abortStream = dispose;
        watch->request->userData = io;
    }
    status = lm_wait_request(watch->request);
    uv_timer_stop(&watch->timer);
    watch->request = NULL;
    if (watch->expired) status = UV_ETIMEDOUT;
    if (rt->idleDeadlineCount < sizeof(rt->idleDeadlines) / sizeof(rt->idleDeadlines[0]))
        rt->idleDeadlines[rt->idleDeadlineCount++] = watch;
    else
        uv_close((uv_handle_t *)&watch->timer, deadline_closed);
    release_scratch(rt, scratch, true);
    release_handle_pin(handle);
    return status;
}

/* Read directly into the unused suffix. No task result or temporary text owns
 * these bytes. A cancelled read stops its subscription and leaves TCP open. */
int64_t lm_tcp_read_until(lm_IO *const *self, lmk_Array bytes, int64_t start, int64_t deadline) {
    if (lm_task_should_cancel()) return 0;
    uv_handle_t *handle = lm_io_handle(self);
    if (!handle || (*self)->eof) return 0;
    if (!bytes.data || bytes.width != 1 || start < 0 || (size_t)start >= bytes.length ||
        bytes.length - (size_t)start > INT_MAX) {
        lm_uv_error(UV_EINVAL);
        return 0;
    }
    lmk_IoBuffer buffer = {.data = (char *)bytes.data + start, .capacity = bytes.length - (size_t)start};
    // A client often sends its request before the accept task runs. Try a
    // single nonblocking receive on this loop, without installing a timer
    // or switching stacks. Never take bytes from an outstanding reader.
    if (deadline <= lm_monotonic_ms()) {
        lm_uv_error(UV_ETIMEDOUT);
        return 0;
    }
#if defined(MSG_DONTWAIT) && !defined(_WIN32)
    uv_os_fd_t fd;
    if (!(*self)->base->pendingRead && uv_fileno(handle, &fd) == 0) {
        ssize_t n = recv(fd, buffer.data, buffer.capacity, MSG_DONTWAIT);
        if (n > 0) return n;
        if (!n) {
            (*self)->eof = true;
            return 0;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            lm_uv_error(uv_translate_sys_error(errno));
            return 0;
        }
    }
#endif
    // No bytes yet. The regular libuv path checks the remaining deadline,
    // rejects competing readers and owns cancellation until the callback.
    int status = wait_tcp(*self, STREAM_READ, &buffer, deadline);
    if (status == UV_EOF) (*self)->eof = true;
    else if (status && !lm_task_should_cancel()) lm_uv_error(status);
    return status ? 0 : (int64_t)buffer.length;
}

/* Small replies normally fit the kernel send buffer. Queue just the unsent
 * suffix under backpressure. Never replay a prefix already accepted by TCP. */
int64_t lm_tcp_write_until(lm_IO *const *self, lmk_String data, int64_t deadline) {
    if (lm_task_should_cancel()) return 0;
    uv_stream_t *stream = (uv_stream_t *)lm_io_handle(self);
    if (!stream || !data.length) return 0;
    if (data.length > INT_MAX || deadline <= lm_monotonic_ms()) {
        lm_uv_error(data.length > INT_MAX ? UV_EINVAL : UV_ETIMEDOUT);
        return 0;
    }
    uv_buf_t buf = uv_buf_init((char *)data.data, (unsigned)data.length);
    int sent = uv_try_write(stream, &buf, 1);
    if (sent == UV_EAGAIN || sent == UV_ENOSYS) sent = 0;
    if (sent < 0) {
        lm_uv_error(sent);
        return 0;
    }
    if ((size_t)sent == data.length) return sent;
    size_t remaining = data.length - (size_t)sent;
    lmk_IoBuffer buffer = {.data = buf.base + sent, .capacity = remaining, .length = remaining};
    int status = wait_tcp(*self, STREAM_WRITE, &buffer, deadline);
    if (status && !lm_task_should_cancel()) lm_uv_error(status);
    return status ? 0 : (int64_t)data.length;
}

/* Flush the final response and signal EOF before the caller closes the socket. */
void lm_tcp_shutdown_until(lm_IO *const *self, int64_t deadline) {
    if (lm_task_should_cancel() || !lm_io_handle(self)) return;
    int status = wait_tcp(*self, STREAM_SHUTDOWN, NULL, deadline);
    if (status && !lm_task_should_cancel()) lm_uv_error(status);
}

/* A rejected request can leave data in the kernel receive queue. Closing
 * with unread bytes can turn the final error response into a TCP reset.
 * Consume only bytes already available, with a fixed per-session budget. */
void lm_tcp_discard_pending(lm_IO *const *self) {
#if defined(MSG_DONTWAIT) && !defined(_WIN32)
    uv_handle_t *handle = lm_io_handle(self);
    uv_os_fd_t fd;
    if (!handle || (*self)->base->pendingRead || uv_fileno(handle, &fd)) return;
    char buffer[4096];
    for (int i = 0; i < 16; i++) {
        if (recv(fd, buffer, sizeof buffer, MSG_DONTWAIT) < (ssize_t)sizeof buffer) break;
    }
#else
    (void)self;
#endif
}

/* End an exclusive session after the final write. With no queued bytes the
 * kernel can order FIN after the data immediately. Close through libuv in
 * the same turn so no caller can observe stale writable state. A normal
 * half-close, where the socket remains usable for reads, must use libuv. */
void lm_tcp_finish_session(lm_IO *const *self, int64_t deadline) {
    lm_IO *io = checked(self);
    if (io->closed) return;
#if defined(SHUT_WR) && !defined(_WIN32)
    uv_os_fd_t fd;
    uv_handle_t *handle = io->base->handle;
    if (!lm_task_should_cancel() && deadline > lm_monotonic_ms() &&
        uv_stream_get_write_queue_size((uv_stream_t *)handle) == 0 &&
        uv_fileno(handle, &fd) == 0) {
        int rc = shutdown(fd, SHUT_WR);
        int status = rc ? uv_translate_sys_error(errno) : 0;
        dispose(io);
        if (status) lm_uv_error(status);
        return;
    }
#endif
    // Let libuv drain outstanding writes under the original time limit.
    lm_tcp_shutdown_until(self, deadline);
    dispose(io);
}

/* Both task producers and serial accept loops use the same native ownership
 * rules. Release scratch only after the callback has relinquished all pins. */
static int run_operation(Operation *op, void *out) {
    lmk_Runtime *rt = lmk_task_current()->runtime;
    lmk_Thread *thread = rt->owner;
    bool reusable = stream_scratch(op->kind);
    lmk_Lifetime *scratch = take_scratch(rt, reusable);
    lmk_Context ctx = {.staticLifetime = __static};
    lmk_TaskScope scope = lmk_task_scope(scratch, thread, ctx, NULL);
    /* Unit occupies one byte. Other operations overwrite the full result. */
    *(uint8_t *)out = 0;
    // Another task can close the handle while this operation is parked.
    // Keep the native owner alive through post-callback status handling.
    lm_IO *io = op->object;
    lmk_Lifetime *handle=io && !io->closed && io->base ? io->base->lifetime : NULL;
    lmk_lifetime_pin(handle);
    int status = execute(op, scope, out);
    release_handle_pin(handle);
    release_scratch(rt, scratch, reusable);
    return status;
}

/* The scheduler publishes errors through TaskOutcome.Failed and catch. */
static void perform(void *capture, void *out) {
    lmk_Task *task = lmk_task_current();
    int status = run_operation(capture, out);
    if (status < 0 && !lm_task_should_cancel())
        lmk_task_raise_error(task, __static, uv_err_name(status), "I/O operation", uv_strerror(status));
}

static lm_Task *schedule(Operation operation, size_t width) {
    Operation *capture = lm_new_block(sizeof(*capture));
    *capture = operation;
    lmk_Lifetime *owner=lm_destination();
    lm_region_hold(owner,operation.second);
    lm_region_hold(owner,operation.object);
    lm_region_hold(owner,operation.data.data);
    lm_region_hold(owner,operation.path.data);
    lm_region_hold(owner,operation.destination.data);
    lm_region_hold(owner,operation.host.data);
    lm_region_hold(owner,operation.address.data);
    return lm_spawn(perform, capture, width);
}

lm_Task *lm_tcp_listen(lmk_String address, int64_t port, int64_t backlog) {
    return lm_tcp_listen_flags(address, port, backlog, false, false);
}

/* Immediately awaited accepts need no producer coroutine. The native frame
 * selects the session arena, and open_socket still owns the candidate until
 * successful publication, including when cancellation wins the wakeup. */
lm_IO *lm_tcp_accept_session(lm_IO *const *self) {
    if (lm_task_should_cancel() || !lm_io_handle(self)) return NULL;
    Operation op = {.kind = TCP_ACCEPT, .object = *self};
    lm_IO *client = NULL;
    int status = run_operation(&op, &client);
    if (status && !lm_task_should_cancel()) lm_uv_error(status);
    return client;
}

lm_Task *lm_tcp_accept(lm_IO *const *self) {
    return schedule((Operation){.kind = TCP_ACCEPT, .object = *self}, sizeof(lm_IO *));
}

lm_Task *lm_tcp_connect(lmk_String address, int64_t port) {
    return schedule((Operation){.kind = TCP_CONNECT, .address = address, .port = port}, sizeof(lm_IO *));
}

lm_Task *lm_stream_read(lm_IO *const *self, int64_t capacity) {
    return schedule((Operation){.kind = STREAM_READ, .object = *self, .capacity = capacity}, sizeof(lmk_String));
}

lm_Task *lm_stream_write(lm_IO *const *self, lmk_String data) {
    return schedule((Operation){.kind = STREAM_WRITE, .object = *self, .data = data}, sizeof(int64_t));
}

lm_Task *lm_stream_shutdown(lm_IO *const *self) {
    return schedule((Operation){.kind = STREAM_SHUTDOWN, .object = *self}, sizeof(uint8_t));
}

lm_Task *lm_udp_bind(lmk_String address, int64_t port) {
    return lm_udp_bind_flags(address, port, false, false, false);
}

lm_Task *lm_udp_connect(lm_IO *const *self, lmk_String address, int64_t port) {
    return schedule((Operation){.kind = UDP_CONNECT, .object = *self, .address = address, .port = port}, sizeof(uint8_t));
}

lm_Task *lm_udp_send(lm_IO *const *self, lmk_String data) {
    return schedule((Operation){.kind = UDP_SEND, .object = *self, .data = data}, sizeof(int64_t));
}

lm_Task *lm_udp_send_to(lm_IO *const *self, lmk_String data, lmk_String address, int64_t port) {
    return schedule((Operation){.kind = UDP_SEND_TO, .object = *self, .data = data, .address = address, .port = port}, sizeof(int64_t));
}

lm_Task *lm_udp_receive(lm_IO *const *self, int64_t capacity) {
    return schedule((Operation){.kind = UDP_RECEIVE, .object = *self, .capacity = capacity}, sizeof(lm_IO *));
}

lm_Task *lm_pipe_listen(lmk_String path, int64_t backlog) {
    return schedule((Operation){.kind = PIPE_LISTEN, .path = path, .backlog = backlog}, sizeof(lm_IO *));
}

lm_Task *lm_pipe_accept(lm_IO *const *self) {
    return schedule((Operation){.kind = PIPE_ACCEPT, .object = *self}, sizeof(lm_IO *));
}

lm_Task *lm_pipe_connect(lmk_String path) {
    return schedule((Operation){.kind = PIPE_CONNECT, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_dns_resolve(lmk_String host) {
    return schedule((Operation){.kind = DNS_RESOLVE, .host = host}, sizeof(lmk_String));
}

lm_Task *lm_dns_all(lmk_String host) {
    return schedule((Operation){.kind = DNS_ALL, .host = host}, sizeof(lmk_Array));
}

lm_Task *lm_dns_reverse(lmk_String address) {
    return schedule((Operation){.kind = DNS_REVERSE, .address = address}, sizeof(lmk_String));
}

lm_Task *lm_file_open(lmk_String path) {
    return schedule((Operation){.kind = FILE_OPEN, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_file_update(lmk_String path) {
    return schedule((Operation){.kind = FILE_UPDATE, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_file_create(lmk_String path) {
    return schedule((Operation){.kind = FILE_CREATE, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_file_append(lmk_String path) {
    return schedule((Operation){.kind = FILE_APPEND, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_file_read(lm_IO *const *self, int64_t capacity) {
    return schedule((Operation){.kind = FILE_READ, .object = *self, .capacity = capacity}, sizeof(lmk_String));
}

lm_Task *lm_file_read_at(lm_IO *const *self, int64_t capacity, int64_t offset) {
    return schedule((Operation){.kind = FILE_READ_AT, .object = *self, .capacity = capacity, .offset = offset}, sizeof(lmk_String));
}

lm_Task *lm_file_write(lm_IO *const *self, lmk_String data) {
    return schedule((Operation){.kind = FILE_WRITE, .object = *self, .data = data}, sizeof(int64_t));
}

lm_Task *lm_file_write_at(lm_IO *const *self, lmk_String data, int64_t offset) {
    return schedule((Operation){.kind = FILE_WRITE_AT, .object = *self, .data = data, .offset = offset}, sizeof(int64_t));
}

lm_Task *lm_file_sync(lm_IO *const *self) {
    return schedule((Operation){.kind = FILE_SYNC, .object = *self}, sizeof(uint8_t));
}

lm_Task *lm_file_truncate(lm_IO *const *self, int64_t length) {
    return schedule((Operation){.kind = FILE_TRUNCATE, .object = *self, .length = length}, sizeof(uint8_t));
}

lm_Task *lm_file_close(lm_IO *const *self) {
    return schedule((Operation){.kind = FILE_CLOSE, .object = *self}, sizeof(uint8_t));
}

lm_Task *lm_fs_stat(lmk_String path) {
    return schedule((Operation){.kind = FS_STAT, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_fs_list(lmk_String path) {
    return schedule((Operation){.kind = FS_LIST, .path = path}, sizeof(lmk_Array));
}

lm_Task *lm_fs_mkdir(lmk_String path) {
    return schedule((Operation){.kind = FS_MKDIR, .path = path}, sizeof(uint8_t));
}

lm_Task *lm_fs_rmdir(lmk_String path) {
    return schedule((Operation){.kind = FS_RMDIR, .path = path}, sizeof(uint8_t));
}

lm_Task *lm_fs_remove(lmk_String path) {
    return schedule((Operation){.kind = FS_REMOVE, .path = path}, sizeof(uint8_t));
}

lm_Task *lm_fs_rename(lmk_String path, lmk_String destination) {
    return schedule((Operation){.kind = FS_RENAME, .path = path, .destination = destination}, sizeof(uint8_t));
}

lm_Task *lm_fs_copy(lmk_String path, lmk_String destination) {
    return schedule((Operation){.kind = FS_COPY, .path = path, .destination = destination}, sizeof(uint8_t));
}

lm_Task *lm_fs_watch(lmk_String path) {
    return schedule((Operation){.kind = FS_WATCH, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_fs_poll(lmk_String path, int64_t interval) {
    return schedule((Operation){.kind = FS_POLL, .path = path, .interval = interval}, sizeof(lm_IO *));
}

lm_Task *lm_signal_wait(int64_t number) {
    return schedule((Operation){.kind = SIGNAL_WAIT, .number = number}, sizeof(int64_t));
}

lm_Task *lm_console_read(int64_t capacity) {
    return schedule((Operation){.kind = CONSOLE_READ, .capacity = capacity}, sizeof(lmk_String));
}

lm_Task *lm_console_write(lmk_String data) {
    return schedule((Operation){.kind = CONSOLE_WRITE, .data = data}, sizeof(int64_t));
}

lm_Task *lm_console_error(lmk_String data) {
    return schedule((Operation){.kind = CONSOLE_ERROR, .data = data}, sizeof(int64_t));
}

lm_Task *lm_terminal_open(void) {
    return schedule((Operation){.kind = TERMINAL_OPEN}, sizeof(lm_IO *));
}

lm_Task *lm_terminal_mode(lm_IO *const *self, bool enabled) {
    return schedule((Operation){.kind = TERMINAL_MODE, .object = *self, .enabled = enabled}, sizeof(uint8_t));
}

/* Timer storage lives independently of its Landmark aliases through uv_close.
 * A scheduled wait retains the object and snapshots its generation so an
 * immediate reset cannot redirect an old subscription to the new schedule. */
static lmk_UvTimer *live_timer(lm_IO *const *self) {
    lm_IO *io = checked(self);
    if (io->closed) {
        lm_uv_error(UV_EBADF);
        return NULL;
    }
    return (lmk_UvTimer *)io->base;
}

lm_IO *lm_timer_start(int64_t delay, int64_t repeat) {
    if (delay < 0 || repeat < 0) {
        lm_uv_error(UV_EINVAL);
        return NULL;
    }
    lmk_Runtime *rt = lmk_task_current()->runtime;
    lm_IO *io = object(rt);
    lmk_Lifetime *resource = lmk_lifetime_new(rt->owner);
    lmk_Context context = {.staticLifetime = __static};
    lmk_UvTimer *timer = lmk_uv_timer_new(resource, rt->owner, context);
    bool opened = atomic_load(&timer->base.open);
    lmk_lifetime_retire(resource);
    int status = opened ? lmk_uv_timer_start(timer, delay, repeat) : UV_EIO;
    if (status) {
        if (opened)
            lmk_uv_handle_close(&timer->base);
        lm_uv_error(status);
        return NULL;
    }
    io->base = &timer->base;
    track(io);
    return io;
}

lm_Task *lm_timer_next(lm_IO *const *self) {
    lm_IO *io = checked(self);
    uint64_t generation = io->closed ? 0 : ((lmk_UvTimer *)io->base)->generation;
    return schedule(
        (Operation){.kind = TIMER_NEXT, .object = io, .generation = generation, .enabled = !io->closed},
        sizeof(int64_t));
}

void lm_timer_reset(lm_IO *const *self, int64_t delay, int64_t repeat) {
    lmk_UvTimer *timer = live_timer(self);
    if (timer)
        lm_uv_error(delay < 0 || repeat < 0 ? UV_EINVAL : lmk_uv_timer_start(timer, delay, repeat));
}

void lm_timer_stop(lm_IO *const *self) {
    lmk_UvTimer *timer = live_timer(self);
    if (timer)
        lm_uv_error(lmk_uv_timer_stop(timer));
}

void lm_timer_again(lm_IO *const *self) {
    lmk_UvTimer *timer = live_timer(self);
    if (!timer)
        return;
    uint64_t interval = uv_timer_get_repeat(&timer->handle);
    if (!interval) {
        lm_uv_error(UV_EINVAL);
        return;
    }
    lmk_uv_timer_stop(timer);
    uv_update_time(timer->handle.loop);
    lm_uv_error(uv_timer_again(&timer->handle));
}

void lm_timer_set_repeat(lm_IO *const *self, int64_t repeat) {
    lmk_UvTimer *timer = live_timer(self);
    if (!timer)
        return;
    if (repeat < 0) {
        lm_uv_error(UV_EINVAL);
        return;
    }
    uv_timer_set_repeat(&timer->handle, repeat);
}

int64_t lm_timer_repeat(lm_IO *const *self) {
    lmk_UvTimer *timer = live_timer(self);
    return timer ? (int64_t)uv_timer_get_repeat(&timer->handle) : 0;
}

bool lm_timer_active(lm_IO *const *self) {
    lm_IO *io = checked(self);
    return !io->closed && uv_is_active(io->base->handle);
}

int64_t lm_timer_due(lm_IO *const *self) {
    lmk_UvTimer *timer = live_timer(self);
    if (!timer || !uv_is_active(timer->base.handle))
        return 0;
    uv_update_time(timer->handle.loop);
    return (int64_t)uv_timer_get_due_in(&timer->handle);
}

lm_Task *lm_fs_fstat(lm_IO *const *self) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_FSTAT, .object = checked(self)},
                    sizeof(lm_IO *));
}

lm_Task *lm_fs_fdatasync(lm_IO *const *self) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_FDATASYNC, .object = checked(self)},
                    sizeof(uint8_t));
}

lm_Task *lm_fs_fchmod(lm_IO *const *self, int64_t mode) {
    return schedule(
        (Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_FCHMOD, .object = checked(self), .offset = mode},
        sizeof(uint8_t));
}

lm_Task *lm_fs_fchown(lm_IO *const *self, int64_t uid, int64_t gid) {
    return schedule((Operation){.kind = FS_EXTENDED,
                                .fsKind = UV_FS_FCHOWN,
                                .object = checked(self),
                                .offset = uid,
                                .length = gid},
                    sizeof(uint8_t));
}

lm_Task *lm_fs_futime(lm_IO *const *self, int64_t accessed, int64_t modified) {
    return schedule((Operation){.kind = FS_EXTENDED,
                                .fsKind = UV_FS_FUTIME,
                                .object = checked(self),
                                .offset = accessed,
                                .length = modified},
                    sizeof(uint8_t));
}

lm_Task *lm_fs_sendfile(lm_IO *const *self, lm_IO *target, int64_t offset, int64_t length) {
    return schedule((Operation){.kind = FS_EXTENDED,
                                .fsKind = UV_FS_SENDFILE,
                                .object = checked(self),
                                .second = target,
                                .offset = offset,
                                .length = length},
                    sizeof(int64_t));
}

lm_Task *lm_fs_mkstemp(lmk_String path) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_MKSTEMP, .path = path},
                    sizeof(lm_IO *));
}

lm_Task *lm_fs_opendir(lmk_String path) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_OPENDIR, .path = path},
                    sizeof(lm_IO *));
}

lm_Task *lm_fs_readdir(lm_IO *const *self, int64_t capacity) {
    return schedule(
        (Operation){
            .kind = FS_EXTENDED, .fsKind = UV_FS_READDIR, .object = checked(self), .capacity = capacity},
        sizeof(lmk_Array));
}

lm_Task *lm_fs_closedir(lm_IO *const *self) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_CLOSEDIR, .object = checked(self)},
                    sizeof(uint8_t));
}

lm_Task *lm_fs_lstat(lmk_String path) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_LSTAT, .path = path}, sizeof(lm_IO *));
}

lm_Task *lm_fs_statfs(lmk_String path) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_STATFS, .path = path},
                    sizeof(lm_IO *));
}

lm_Task *lm_fs_realpath(lmk_String path) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_REALPATH, .path = path},
                    sizeof(lmk_String));
}

lm_Task *lm_fs_readlink(lmk_String path) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_READLINK, .path = path},
                    sizeof(lmk_String));
}

lm_Task *lm_fs_link(lmk_String path, lmk_String destination) {
    return schedule(
        (Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_LINK, .path = path, .destination = destination},
        sizeof(uint8_t));
}

lm_Task *lm_fs_symlink(lmk_String path, lmk_String destination) {
    return schedule(
        (Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_SYMLINK, .path = path, .destination = destination},
        sizeof(uint8_t));
}

lm_Task *lm_fs_mkdtemp(lmk_String path) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_MKDTEMP, .path = path},
                    sizeof(lmk_String));
}

lm_Task *lm_fs_access(lmk_String path, int64_t mode) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_ACCESS, .path = path, .offset = mode},
                    sizeof(uint8_t));
}

lm_Task *lm_fs_chmod(lmk_String path, int64_t mode) {
    return schedule((Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_CHMOD, .path = path, .offset = mode},
                    sizeof(uint8_t));
}

lm_Task *lm_fs_chown(lmk_String path, int64_t uid, int64_t gid) {
    return schedule(
        (Operation){.kind = FS_EXTENDED, .fsKind = UV_FS_CHOWN, .path = path, .offset = uid, .length = gid},
        sizeof(uint8_t));
}

lm_Task *lm_fs_lchown(lmk_String path, int64_t uid, int64_t gid) {
    return schedule(
        (Operation){
            .kind = FS_EXTENDED, .fsKind = UV_FS_LCHOWN, .path = path, .offset = uid, .length = gid},
        sizeof(uint8_t));
}

lm_Task *lm_fs_utime(lmk_String path, int64_t accessed, int64_t modified) {
    return schedule((Operation){.kind = FS_EXTENDED,
                                .fsKind = UV_FS_UTIME,
                                .path = path,
                                .offset = accessed,
                                .length = modified},
                    sizeof(uint8_t));
}

lm_Task *lm_fs_lutime(lmk_String path, int64_t accessed, int64_t modified) {
    return schedule((Operation){.kind = FS_EXTENDED,
                                .fsKind = UV_FS_LUTIME,
                                .path = path,
                                .offset = accessed,
                                .length = modified},
                    sizeof(uint8_t));
}
int64_t lm_stat_mode(lm_IO *const *self) { return checked(self)->stat.st_mode; }
int64_t lm_stat_device(lm_IO *const *self) { return checked(self)->stat.st_dev; }
int64_t lm_stat_inode(lm_IO *const *self) { return checked(self)->stat.st_ino; }
int64_t lm_stat_links(lm_IO *const *self) { return checked(self)->stat.st_nlink; }
int64_t lm_stat_uid(lm_IO *const *self) { return checked(self)->stat.st_uid; }
int64_t lm_stat_gid(lm_IO *const *self) { return checked(self)->stat.st_gid; }
int64_t lm_stat_accessed(lm_IO *const *self) { return checked(self)->stat.st_atim.tv_sec; }
int64_t lm_stat_changed(lm_IO *const *self) { return checked(self)->stat.st_ctim.tv_sec; }
int64_t lm_stat_created(lm_IO *const *self) { return checked(self)->stat.st_birthtim.tv_sec; }
int64_t lm_stat_blocks(lm_IO *const *self) { return checked(self)->stat.st_blocks; }
int64_t lm_stat_block_size(lm_IO *const *self) { return checked(self)->stat.st_blksize; }
bool lm_stat_symlink(lm_IO *const *self) { return S_ISLNK(checked(self)->stat.st_mode); }
uint64_t lm_space_bsize(lm_IO *const *self) { return checked(self)->space->f_bsize; }
uint64_t lm_space_blocks(lm_IO *const *self) { return checked(self)->space->f_blocks; }
uint64_t lm_space_bfree(lm_IO *const *self) { return checked(self)->space->f_bfree; }
uint64_t lm_space_bavail(lm_IO *const *self) { return checked(self)->space->f_bavail; }
uint64_t lm_space_files(lm_IO *const *self) { return checked(self)->space->f_files; }
uint64_t lm_space_ffree(lm_IO *const *self) { return checked(self)->space->f_ffree; }
uint64_t lm_space_type(lm_IO *const *self) { return checked(self)->space->f_type; }

/* Bind flags must be applied before the socket is published. */
lm_Task *lm_udp_bind_options(lmk_String address, int64_t port, bool reuse, bool ipv6Only) {
    return lm_udp_bind_flags(address, port, reuse, ipv6Only, false);
}

/* A connected peer would filter inbound traffic for every duplicate.
 * Keep the same contract on hosts with independent SO_REUSEPORT binds. */
void lm_udp_disconnect(lm_IO *const *self) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    if (udp) lm_uv_error((*self)->sharedUdp ? UV_ENOTSUP : uv_udp_connect(udp, NULL));
}

lm_Task *lm_udp_bind_shared(lmk_String address, int64_t port, bool ipv6Only) {
    return schedule((Operation){.kind = UDP_BIND, .address = address, .port = port,
        .sharedUdp = true, .ipv6Only = ipv6Only, .reusePort = true}, sizeof(lm_IO *));
}

lm_Task *lm_udp_bind_flags(lmk_String address, int64_t port, bool reuseAddress,
                           bool ipv6Only, bool reusePort) {
    return schedule((Operation){.kind = UDP_BIND, .address = address, .port = port,
        .enabled = reuseAddress, .ipv6Only = ipv6Only, .reusePort = reusePort}, sizeof(lm_IO *));
}
lm_Task *lm_tcp_listen_options(lmk_String address, int64_t port, int64_t backlog, bool ipv6Only) {
    return lm_tcp_listen_flags(address, port, backlog, ipv6Only, false);
}

lm_Task *lm_tcp_listen_flags(lmk_String address, int64_t port, int64_t backlog,
                             bool ipv6Only, bool reusePort) {
    return schedule((Operation){.kind = OP_TCP_LISTEN, .address = address, .port = port,
        .backlog = backlog, .ipv6Only = ipv6Only, .reusePort = reusePort}, sizeof(lm_IO *));
}

/* A wildcard UDP bind may acquire a concrete local address on connect.
 * Query the live socket because disconnect can change the port as well. */
static int udp_endpoint(lm_IO *const *self, bool remote, int64_t *port, lmk_String *name) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    if (!udp)
        return 0;
    struct sockaddr_storage peer;
    int size = sizeof peer;
    int status = remote ? uv_udp_getpeername(udp, (struct sockaddr *)&peer, &size)
                        : uv_udp_getsockname(udp, (struct sockaddr *)&peer, &size);
    return status ? status : endpoint((struct sockaddr *)&peer, port, name);
}

lmk_String lm_udp_local_name(lm_IO *const *self) {
    lmk_String name = {0};
    int64_t port;
    lm_uv_error(udp_endpoint(self, false, &port, &name));
    return name;
}

int64_t lm_udp_local_port(lm_IO *const *self) {
    int64_t port = 0;
    lm_uv_error(udp_endpoint(self, false, &port, NULL));
    return port;
}

lmk_String lm_udp_peer_name(lm_IO *const *self) {
    lmk_String name = {0};
    int64_t port;
    lm_uv_error(udp_endpoint(self, true, &port, &name));
    return name;
}

int64_t lm_udp_peer_port(lm_IO *const *self) {
    int64_t port = 0;
    lm_uv_error(udp_endpoint(self, true, &port, NULL));
    return port;
}

/* A pair has two independently tracked endpoints. On partial initialization
 * close descriptors that libuv has not adopted and dispose live handles. */
static lmk_Array make_pair(bool ipc, bool duplex) {
    uv_os_sock_t ends[2];
    int status = duplex ? uv_socketpair(SOCK_STREAM, 0, ends, UV_NONBLOCK_PIPE, UV_NONBLOCK_PIPE)
                        : uv_pipe(ends, UV_NONBLOCK_PIPE, UV_NONBLOCK_PIPE);
    if (status) {
        lm_uv_error(status);
        return (lmk_Array){0};
    }
    lm_IO *pipes[2] = {0};
    for (int i = 0; i < 2; ++i) {
        uv_stream_t *stream;
        pipes[i] = pipe_endpoint(&stream, ipc);
        status = pipes[i] ? uv_pipe_open((uv_pipe_t *)stream, ends[i]) : UV_EIO;
        if (status) {
            for (int j = i; j < 2; ++j)
                close(ends[j]);
            for (int j = 0; j <= i; ++j)
                lm_process_pipe_close(pipes[j]);
            lm_uv_error(status);
            return (lmk_Array){0};
        }
    }
    return lm_array(pipes, 2, sizeof(lm_IO *));
}

void lm_tcp_reset(lm_IO *const *self) {
    lm_IO *io = checked(self);
    if (io->closed)
        return;
    int status = lmk_uv_tcp_reset(io->base);
    if (status)
        lm_uv_error(status);
    else
        forget(io);
}

/* Only an unsafe caller can lend a native descriptor. Return a borrowed
 * number, never transfer ownership of an existing Landmark handle. */
int64_t lm_descriptor(lm_IO *const *self) {
    lm_IO *io = checked(self);
    if (io->closed) {
        lm_uv_error(UV_EBADF);
        return -1;
    }
    if (!io->base)
        return io->fd;
    uv_os_fd_t fd;
    int rc = uv_fileno(io->base->handle, &fd);
    if (rc) {
        lm_uv_error(rc);
        return -1;
    }
    return fd;
}

/* Accept a pending IPC descriptor or wrap a caller-supplied socket. A fresh
 * arena holds each native handle through its independent close callback. */
static lm_IO *adopt(uv_handle_type kind, uv_pipe_t *from, int64_t fd, bool ipc) {
    if (!from && (fd < 0 || fd > INT_MAX)) {
        lm_uv_error(UV_EBADF);
        return NULL;
    }
    if (from && uv_pipe_pending_type(from) != kind) {
        lm_uv_error(UV_EINVAL);
        return NULL;
    }
    lmk_Runtime *rt = lmk_task_current()->runtime;
    lmk_Lifetime *resource = lmk_lifetime_new(rt->owner);
    lmk_Context ctx = {.staticLifetime = __static};
    lm_IO *io = object(rt);
    if (kind == UV_TCP)
        io->base = &lmk_tcp_new(resource, rt->owner, ctx)->base;
    else if (kind == UV_UDP)
        io->base = &lmk_udp_new(resource, rt->owner, ctx)->base;
    else
        io->base = &lmk_uv_pipe_new(resource, rt->owner, ctx, ipc)->base;
    bool opened = atomic_load(&io->base->open);
    lmk_lifetime_retire(resource);
    if (!opened) {
        if (!from)
            close((int)fd);
        lm_uv_error(UV_EIO);
        return NULL;
    }
    uv_handle_t *h = io->base->handle;
    int rc;
    if (from)
        rc = uv_accept((uv_stream_t *)from, (uv_stream_t *)h);
    else if (kind == UV_TCP)
        rc = uv_tcp_open((uv_tcp_t *)h, (int)fd);
    else if (kind == UV_UDP)
        rc = uv_udp_open((uv_udp_t *)h, (int)fd);
    else
        rc = uv_pipe_open((uv_pipe_t *)h, (int)fd);
    if (rc && !from)
        close((int)fd);
    if (!rc && kind != UV_NAMED_PIPE)
        rc = socket_names(io, kind == UV_TCP);
    if (rc) {
        lmk_uv_handle_close(io->base);
        lm_uv_error(rc);
        return NULL;
    }
    track(io);
    return io;
}

/* Duplicate first so the caller owns the original descriptor on every path.
 * The duplicate shares OS file status flags with the original. */
static lm_IO *duplicate_socket(int64_t fd, uv_handle_type kind, bool ipc) {
    if (fd < 0 || fd > INT_MAX) {
        lm_uv_error(UV_EBADF);
        return NULL;
    }
    int copy = fcntl((int)fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) {
        lm_uv_error(uv_translate_sys_error(errno));
        return NULL;
    }
    return adopt(kind, NULL, copy, ipc);
}
lm_IO *lm_tcp_from_fd(int64_t fd) { return duplicate_socket(fd, UV_TCP, false); }
lm_IO *lm_udp_from_fd(int64_t fd) { return duplicate_socket(fd, UV_UDP, false); }
lm_IO *lm_pipe_from_fd(int64_t fd, bool ipc) { return duplicate_socket(fd, UV_NAMED_PIPE, ipc); }
lm_IO *lm_file_from_fd(int64_t fd) {
    if (fd < 0 || fd > INT_MAX) {
        lm_uv_error(UV_EBADF);
        return NULL;
    }
    int copy = fcntl((int)fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) {
        lm_uv_error(uv_translate_sys_error(errno));
        return NULL;
    }
    lm_IO *io = object(lmk_task_current()->runtime);
    io->fd = copy;
    io->append = (fcntl(copy, F_GETFL) & O_APPEND) != 0;
    track(io);
    return io;
}

static uv_pipe_t *ipc_pipe(lm_IO *const *self) {
    uv_pipe_t *h = (uv_pipe_t *)lm_io_handle(self);
    if (h && !h->ipc) {
        lm_uv_error(UV_EINVAL);
        return NULL;
    }
    return h;
}
int64_t lm_pipe_pending(lm_IO *const *self) {
    uv_pipe_t *pipe = ipc_pipe(self);
    return pipe ? uv_pipe_pending_count(pipe) : 0;
}
bool lm_pipe_pending_tcp(lm_IO *const *self) {
    uv_pipe_t *pipe = ipc_pipe(self);
    return pipe && uv_pipe_pending_type(pipe) == UV_TCP;
}

lm_IO *lm_pipe_take_tcp(lm_IO *const *self) {
    uv_pipe_t *pipe = ipc_pipe(self);
    return pipe ? adopt(UV_TCP, pipe, -1, false) : NULL;
}
lm_IO *lm_pipe_take_pipe(lm_IO *const *self, bool ipc) {
    uv_pipe_t *pipe = ipc_pipe(self);
    return pipe ? adopt(UV_NAMED_PIPE, pipe, -1, ipc) : NULL;
}

lm_Task *lm_pipe_pass_async(lm_IO *const *self, lm_IO *other, lmk_String data) {
    return schedule((Operation){.kind = PIPE_PASS, .object = checked(self), .second = other, .data = data},
                    sizeof(int64_t));
}

/* Transfer synchronously so libuv cannot retain an aliased handle across a
 * close. A nonempty payload carries the ancillary data on Unix sockets. */
int64_t lm_pipe_pass(lm_IO *const *self, lm_IO *other, lmk_String data) {
    uv_pipe_t *pipe = ipc_pipe(self);
    if (!pipe)
        return 0;
    if (!data.length || data.length > INT_MAX || !other || other == *self) {
        lm_uv_error(UV_EINVAL);
        return 0;
    }
    uv_stream_t *stream = (uv_stream_t *)lm_io_handle(&other);
    if (!stream)
        return 0;
    uv_buf_t buf = uv_buf_init((char *)data.data, (unsigned)data.length);
    int n = uv_try_write2((uv_stream_t *)pipe, &buf, 1, stream);
    if (n < 0) {
        lm_uv_error(n);
        return 0;
    }
    return n;
}

lmk_Array lm_pipe_pair(void) { return make_pair(false, true); }
lmk_Array lm_ipc_pair(void) { return make_pair(true, true); }
lmk_Array lm_pipe_one_way(void) { return make_pair(false, false); }
