/* Landmark I/O bridge. Each call captures values before enqueueing. Native
 * requests use a temporary lifetime, while handles and returned values live
 * as long as their Landmark aliases. Only the owning loop mutates them. */
#include "../task/result.h"
#include <lmk/landmark_tcp.h>
#include <lmk/landmark_udp.h>
#include <lmk/landmark_fs.h>
#include <lmk/landmark_dns.h>
#include <lmk/landmark_console.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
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
    TCP_LISTEN,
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
    FS_STAT,
    FS_LIST,
    FS_MKDIR,
    FS_RMDIR,
    FS_REMOVE,
    FS_RENAME,
    FS_COPY,
    FS_WATCH,
    FS_POLL,
    SIGNAL_WAIT,
    TERMINAL_OPEN,
    TERMINAL_MODE,
    CONSOLE_READ,
    CONSOLE_WRITE,
    CONSOLE_ERROR
} OperationKind;

typedef struct {
    OperationKind kind;
    lm_IO *object;
    lmk_String address, host, path, destination, data;
    bool enabled;
    int64_t port, backlog, capacity, offset, length, interval, number;
} Operation;

/* Only live resources join the owner list. Immutable metadata and packet
 * snapshots need no shutdown hook. */
struct lm_IO {
    lmk_Runtime *owner;
    lm_IO *next, **link;
    lmk_UvHandleBase *base;
    uv_file fd;
    lm_Task *active;
    bool closed, eof, append;
    int64_t localPort, peerPort;
    lmk_String peer, text;
    unsigned flags;
    uv_stat_t stat;
};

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
    if(io->base)lmk_uv_handle_close(io->base);
    else if(io->fd>=0)close(io->fd);
}

/* Idle listeners are unreferenced. An outstanding accept holds a loop
 * reference until it completes, so an unused listener cannot strand main. */
void lm_io_shutdown(lmk_Runtime *runtime) {
    while (runtime->ioObjects) {
        dispose(runtime->ioObjects);
    }
}

/* Keep each pipe in an independent native arena through uv_close. The
 * Landmark object, outstanding reads and writes use the usual I/O ledger. */
lm_IO *lm_process_pipe(uv_stream_t **stream) {
    lmk_Runtime *rt = lmk_task_current()->runtime;
    lm_IO *io = object(rt);
    lmk_Lifetime *resource = lmk_lifetime_new(rt->owner);
    lmk_Context ctx = {.staticLifetime = __static};
    io->base = &lmk_uv_pipe_new(resource, rt->owner, ctx, 0)->base;
    bool opened = atomic_load(&io->base->open);
    lmk_lifetime_retire(resource);
    if (!opened) return NULL;
    track(io);
    *stream = (uv_stream_t *)io->base->handle;
    return io;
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
    if (!status) status = endpoint(address, &io->localPort, NULL);
    if (status || !peer) return status;
    size = sizeof(storage);
    status = uv_tcp_getpeername((uv_tcp_t *)handle, address, &size);
    return status ? status : endpoint(address, &io->peerPort, &io->peer);
}

/* The candidate belongs to this operation until publication. In particular,
 * cancellation after a successful connect/accept must close the candidate,
 * never the listening socket or an unrelated connection. */
static int open_socket(Operation *op, lmk_TaskScope scope, void *out) {
    lmk_Thread *thread = scope.thread;
    lmk_Runtime *rt = thread->runtime;
    lmk_Context ctx = scope.context;
    bool pipe = op->kind == PIPE_CONNECT || op->kind == PIPE_LISTEN || op->kind == PIPE_ACCEPT;
    bool listener = op->kind == TCP_LISTEN || op->kind == PIPE_LISTEN;
    bool accept = op->kind == TCP_ACCEPT || op->kind == PIPE_ACCEPT;
    if (listener && (op->backlog < 1 || op->backlog > INT_MAX)) return UV_EINVAL;
    char *name = accept ? NULL : cstring(scope, pipe ? op->path : op->address);
    if (!accept && !name) return UV_EINVAL;
    struct sockaddr_storage address;
    if (!accept && !pipe && (op->port < (op->kind == TCP_CONNECT) || op->port > 65535 ||
            lmk_io_parse_ip_address(name, (int)op->port, &address))) return UV_EINVAL;

    lm_IO *io = object(rt);
    // Requests are shorter-lived than a connected socket. Retire this
    // separate arena once its handle holds the pin. Closing releases it.
    lmk_Lifetime *resource=lmk_lifetime_new(thread);
    if (pipe) io->base = &lmk_uv_pipe_new(resource, thread, ctx, 0)->base;
    else if (op->kind == UDP_BIND) io->base = &lmk_udp_new(resource, thread, ctx)->base;
    else io->base = &lmk_tcp_new(resource, thread, ctx)->base;
    bool opened=atomic_load(&io->base->open);
    lmk_lifetime_retire(resource);
    if (!opened) return UV_EIO;
    int status = 0;
    if (accept) {
        lmk_UvHandleBase *server = op->object->base;
        if (server->pendingAccept) status = UV_EBUSY;
        else {
            uv_ref(server->handle);
            lmk_UvRequest *request = pipe
                ? lmk_uv_pipe_accept(scope.lifetime, rt, NULL, ctx, (lmk_UvPipe *)server, (lmk_UvPipe *)io->base, 1)
                : lmk_tcp_accept(scope, (lmk_UvTcp *)server, (lmk_UvTcp *)io->base, 1);
            status = lm_wait_request(request);
            if (!server->pendingAccept && !atomic_load(&server->closing)) uv_unref(server->handle);
        }
    } else if (listener) {
        status = pipe ? lmk_uv_pipe_bind((lmk_UvPipe *)io->base, name)
                      : lmk_uv_tcp_bind((lmk_UvTcp *)io->base, (struct sockaddr *)&address, 0);
        if (!status) status = lmk_uv_listen(io->base, (int)op->backlog);
        if (!status) uv_unref(io->base->handle);
    } else if (op->kind == UDP_BIND) {
        status = lmk_uv_udp_bind((lmk_UvUdp *)io->base, (struct sockaddr *)&address, 0);
    } else {
        status = lm_wait_request(pipe
            ? lmk_uv_pipe_connect(scope.lifetime, rt, NULL, ctx, (lmk_UvPipe *)io->base, name)
            : lmk_tcp_connect(scope, (lmk_UvTcp *)io->base, name, (int)op->port));
    }
    if (!status && !pipe) status = socket_names(io, !listener && op->kind != UDP_BIND);
    if (status || lm_task_should_cancel()) {
        lmk_uv_handle_close(io->base);
        return status;
    }
    track(io);
    *(lm_IO **)out = io;
    return 0;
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
        if (op->kind == UDP_CONNECT) return lmk_udp_connect(udp, name, (int)op->port);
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

static int execute(Operation *op, lmk_TaskScope scope, void *out) {
    lm_IO *io = op->object;
    lmk_Runtime *rt = scope.thread->runtime;
    lmk_IoBuffer *buffer = NULL;
    if (io && (io->owner != rt || (io->closed && op->kind != FILE_CLOSE))) return UV_EBADF;
    switch (op->kind) {
    case FILE_READ: case FILE_READ_AT: case STREAM_READ: case UDP_RECEIVE: case CONSOLE_READ:
        if (op->capacity < 1 || op->capacity > INT_MAX) return UV_EINVAL;
        buffer = lmk_io_buffer_new(scope.lifetime, (size_t)op->capacity);
        break;
    case FILE_WRITE: case FILE_WRITE_AT: case STREAM_WRITE: case UDP_SEND: case UDP_SEND_TO:
    case CONSOLE_WRITE: case CONSOLE_ERROR:
        if (op->data.length > INT_MAX) return UV_EINVAL;
        buffer = lmk_io_buffer_new(scope.lifetime, op->data.length);
        buffer->length = op->data.length;
        if (buffer->length) memcpy(buffer->data, op->data.data, buffer->length);
        break;
    default: break;
    }

    switch (op->kind) {
    case TCP_LISTEN: case TCP_CONNECT: case TCP_ACCEPT: case UDP_BIND:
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

/* The scheduler publishes errors through TaskOutcome.Failed and catch.
 * Release scratch storage only after the callback has relinquished all pins. */
static void perform(void *capture, void *out) {
    lmk_Task *task = lmk_task_current();
    lmk_Thread *thread = task->runtime->owner;
    lmk_Lifetime *scratch = lmk_lifetime_new(thread);
    lmk_Context ctx = {.staticLifetime = __static};
    lmk_TaskScope scope = lmk_task_scope(scratch, thread, ctx, NULL);
    /* Unit occupies one byte. Other operations overwrite the full result. */
    *(uint8_t *)out = 0;
    // Another task can close the handle while this operation is parked.
    // Keep the native owner alive through post-callback status handling.
    lm_IO *io=((Operation *)capture)->object;
    lmk_Lifetime *handle=io && !io->closed && io->base ? io->base->lifetime : NULL;
    lmk_lifetime_pin(handle);
    int status = execute(capture, scope, out);
    lmk_lifetime_unpin(handle);
    if (handle && handle->retired && lmk_lifetime_canRelease(handle)) lmk_lifetime_dealloc(handle);
    lmk_lifetime_retire(scratch);
    if (status < 0 && !lm_task_should_cancel())
        lmk_task_raise_error(task, __static, uv_err_name(status), "I/O operation", uv_strerror(status));
}

static lm_Task *schedule(Operation operation, size_t width) {
    Operation *capture = lm_new_block(sizeof(*capture));
    *capture = operation;
    lmk_Lifetime *owner=lm_destination();
    lm_region_hold(owner,operation.object);
    lm_region_hold(owner,operation.data.data);
    lm_region_hold(owner,operation.path.data);
    lm_region_hold(owner,operation.destination.data);
    lm_region_hold(owner,operation.host.data);
    lm_region_hold(owner,operation.address.data);
    return lm_spawn(perform, capture, width);
}

lm_Task *lm_tcp_listen(lmk_String address, int64_t port, int64_t backlog) {
    return schedule((Operation){.kind = TCP_LISTEN, .address = address, .port = port, .backlog = backlog}, sizeof(lm_IO *));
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
    return schedule((Operation){.kind = UDP_BIND, .address = address, .port = port}, sizeof(lm_IO *));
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
