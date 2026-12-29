#include <lmk/const.h>
#include <sys/un.h>
/* The system provider may predate libuv 1.46. Reject long local socket
 * paths explicitly when the no-truncation flag is unavailable. */
#if !defined(__APPLE__) && defined(__GNUC__)
#pragma weak uv_pipe_bind2
#pragma weak uv_pipe_connect2
#define PIPE_API(fn) ((fn) != NULL)
#else
#define PIPE_API(fn) true
#endif
#include <string.h>

static char* __lmk_uv_copy_text(lmk_Lifetime* lifetime, const char* text) {
    if (is_undefined(text)) {
        return null;
    }

    size_t length = strlen(text);
    char* copy = (char*)lmk_chunk_alloc(lifetime, length + 1, lmk_TypeString);
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

static size_t __lmk_uv_buffer_clamp_length(const lmk_IoBuffer* buffer, ssize_t requested) {
    if (is_undefined(buffer) || requested <= 0) {
        return 0;
    }

    size_t length = (size_t)requested;
    return length < buffer->capacity ? length : buffer->capacity;
}

static void __lmk_uv_buffer_prepare_read(lmk_IoBuffer* buffer, size_t suggestedSize) {
    if (is_undefined(buffer)) {
        return;
    }

    size_t length = buffer->capacity;
    if (suggestedSize < length) {
        length = suggestedSize;
    }

    buffer->length = 0;
    buffer->uv = uv_buf_init(buffer->data, (unsigned int)length);
}

static void __lmk_uv_buffer_prepare_write(lmk_IoBuffer* buffer) {
    if (is_undefined(buffer)) {
        return;
    }

    size_t length = buffer->length < buffer->capacity ? buffer->length : buffer->capacity;
    buffer->length = length;
    buffer->uv = uv_buf_init(buffer->data, (unsigned int)length);
}

static void __lmk_uv_buffer_commit_read(lmk_IoBuffer* buffer, const uv_buf_t* source, ssize_t nread) {
    if (is_undefined(buffer)) {
        return;
    }

    size_t length = __lmk_uv_buffer_clamp_length(buffer, nread);
    if (length > 0 &&
        is_not_undefined(source) &&
        is_not_undefined(source->base) &&
        source->base != buffer->data) {
        memcpy(buffer->data, source->base, length);
    }

    buffer->length = length;
    buffer->uv = uv_buf_init(buffer->data, (unsigned int)length);
}

static void __lmk_uv_pin_context(lmk_Lifetime* lifetime, lmk_Context parentContext, lmk_Lifetime** staticLifetime, lmk_Lifetime** localLifetime, lmk_Lifetime** objectLifetime) {
    *staticLifetime = parentContext.staticLifetime;
    *localLifetime = parentContext.localLifetime;
    *objectLifetime = parentContext.objectLifetime;

    lmk_lifetime_pin(lifetime);
    lmk_lifetime_pin(*staticLifetime);
    lmk_lifetime_pin(*localLifetime);
    lmk_lifetime_pin(*objectLifetime);
}

static void __lmk_uv_unpin_context(lmk_Lifetime* lifetime, lmk_Lifetime* staticLifetime, lmk_Lifetime* localLifetime, lmk_Lifetime* objectLifetime) {
    lmk_lifetime_unpin(objectLifetime);
    lmk_lifetime_unpin(localLifetime);
    lmk_lifetime_unpin(staticLifetime);
    lmk_lifetime_unpin(lifetime);
}

static lmk_UvRequest* __lmk_uv_request_new(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvRequestKind kind) {
    lmk_UvRequest* request = (lmk_UvRequest*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvRequest), lmk_TypeRunnable);
    memset(request, 0, sizeof(lmk_UvRequest));
    request->kind = kind;
    request->runtime = is_not_undefined(runtime) ? runtime : (is_not_undefined(task) ? task->runtime : null);
    request->task = task;
    request->context = parentContext;
    request->lifetime = lifetime;
    atomic_init(&request->completed, false);
    __lmk_uv_pin_context(lifetime, parentContext, &request->staticLifetime, &request->localLifetime, &request->objectLifetime);
    return request;
}

static void __lmk_uv_request_finish(lmk_UvRequest* request, int status, ssize_t result) {
    if (is_undefined(request)) {
        return;
    }

    uint8_t expected = false;
    if (!atomic_compare_exchange_strong_explicit(
            &request->completed,
            &expected,
            true,
            memory_order_acq_rel,
            memory_order_relaxed)) {
        return;
    }

    request->status = status;
    request->result = result;

    if (is_not_undefined(request->ttyStream)) {
        lmk_tty_stream_release(request->ttyStream);
        request->ttyStream = null;
    }

    if (is_not_undefined(request->handleOwner)) {
        if (request->handleOwner->pendingRead == request) {
            request->handleOwner->pendingRead = null;
        }
        if (request->handleOwner->pendingAccept == request) {
            request->handleOwner->pendingAccept = null;
        }
        if (request->handleOwner->pendingEvent == request) {
            request->handleOwner->pendingEvent = null;
        }
    }

    // The last pin may destroy the entire request arena. The scheduler
    // owns the waiter independently, so snapshot both pointers first.
    lmk_Task *waiter = request->task;
    lmk_Runtime *runtime = request->runtime;
    __lmk_uv_unpin_context(request->lifetime, request->staticLifetime, request->localLifetime, request->objectLifetime);
    if (waiter) lmk_runtime_enqueue(runtime, waiter);
}

static void __lmk_uv_handle_init_base(lmk_UvHandleBase* base, lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext, uv_handle_t* handle) {
    memset(base, 0, sizeof(lmk_UvHandleBase));
    base->thread = thread;
    base->runtime = is_not_undefined(thread) ? thread->runtime : null;
    base->context = parentContext;
    base->lifetime = lifetime;
    base->handle = handle;
    atomic_init(&base->open, true);
    atomic_init(&base->closing, false);
    __lmk_uv_pin_context(lifetime, parentContext, &base->staticLifetime, &base->localLifetime, &base->objectLifetime);
    handle->data = base;
}

static void __lmk_uv_on_handle_closed(uv_handle_t* handle) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)handle->data;
    if (is_undefined(base)) {
        return;
    }

    atomic_store_explicit(&base->open, false, memory_order_release);
    lmk_Lifetime *owner = base->lifetime;
    // Only a retired native owner needs explicit deallocation after unpin.
    // A managed owner may already have disappeared by then.
    bool retired = owner->retired;
    __lmk_uv_unpin_context(owner, base->staticLifetime, base->localLifetime, base->objectLifetime);
    if (retired && lmk_lifetime_canRelease(owner)) lmk_lifetime_dealloc(owner);
}

static void __lmk_uv_cancel_pending(lmk_UvRequest* request) {
    lmk_uv_request_cancel(request);
}

static size_t __lmk_uv_sockaddr_size(const struct sockaddr* address) {
    if (is_undefined(address)) {
        return 0;
    }
    return address->sa_family == AF_INET6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
}

static lmk_LandmarkTTYStream** __lmk_uv_thread_tty_slot(lmk_Thread* thread, uv_file fd) {
    if (is_undefined(thread)) {
        return null;
    }
    if (fd == LMK_IO_STDIN) {
        return &thread->stdIn;
    }
    if (fd == LMK_IO_STDOUT) {
        return &thread->stdOut;
    }
    if (fd == LMK_IO_STDERR) {
        return &thread->stdErr;
    }
    return null;
}

static void __lmk_uv_on_tty_closed(uv_handle_t* handle) {
    lmk_LandmarkTTYStream* stream = (lmk_LandmarkTTYStream*)handle->data;
    if (is_undefined(stream)) {
        return;
    }

    atomic_store_explicit(&stream->open, false, memory_order_release);
    atomic_store_explicit(&stream->closing, false, memory_order_release);
    lmk_LandmarkTTYStream** slot = __lmk_uv_thread_tty_slot(stream->thread, stream->fd);
    if (is_not_undefined(slot) && *slot == stream) {
        *slot = null;
    }
    __lmk_chunk_dealloc(stream);
}

static void __lmk_uv_on_write(uv_write_t* req, int status) {
    lmk_UvRequest* request = (lmk_UvRequest*)req->data;
    ssize_t written = status < 0 || is_undefined(request->buffer) ? 0 : (ssize_t)request->buffer->length;
    __lmk_uv_request_finish(request, status, written);
}

static void __lmk_uv_on_connect(uv_connect_t* req, int status) {
    lmk_UvRequest* request = (lmk_UvRequest*)req->data;
    __lmk_uv_request_finish(request, status, status < 0 ? 0 : 1);
}

static void __lmk_uv_on_shutdown(uv_shutdown_t* req, int status) {
    lmk_UvRequest* request = (lmk_UvRequest*)req->data;
    __lmk_uv_request_finish(request, status, status < 0 ? 0 : 1);
}

static void __lmk_uv_on_stream_alloc(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)handle->data;
    if (is_undefined(base) || is_undefined(base->pendingRead) || is_undefined(base->pendingRead->buffer)) {
        *buf = uv_buf_init(null, 0);
        return;
    }

    lmk_IoBuffer* buffer = base->pendingRead->buffer;
    __lmk_uv_buffer_prepare_read(buffer, suggested_size);
    *buf = buffer->uv;
}

static void __lmk_uv_on_stream_read(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)stream->data;
    if (is_undefined(base) || is_undefined(base->pendingRead)) {
        return;
    }

    lmk_UvRequest* request = base->pendingRead;
    if (!nread) return; /* libuv reports EAGAIN as a zero-byte read. */
    uv_read_stop(stream);
    if (is_not_undefined(request->buffer)) {
        __lmk_uv_buffer_commit_read(request->buffer, buf, nread);
    }
    if (is_not_undefined(request->ttyStream)) {
        stream->data = request->ttyStream;
    }
    __lmk_uv_request_finish(request, nread < 0 ? (int)nread : 0, nread > 0 ? nread : 0);
}

static void __lmk_uv_on_connection(uv_stream_t* server, int status) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)server->data;
    if (!base) return;
    if (!base->pendingAccept) {
        /* libuv retains the accepted descriptor until uv_accept consumes it.
         * A connection can arrive between two Landmark accept calls. */
        if (status >= 0) base->connectionReady = true;
        return;
    }
    base->connectionReady = false;

    lmk_UvRequest* request = base->pendingAccept;
    if (status >= 0 && is_not_undefined(request->pointerResult)) {
        status = uv_accept(server, (uv_stream_t*)request->pointerResult);
    }
    __lmk_uv_request_finish(request, status, status < 0 ? 0 : 1);
}

int lmk_uv_listen(lmk_UvHandleBase *base, int backlog) {
    if (!base || !atomic_load(&base->open) || atomic_load(&base->closing) || backlog < 1)
        return UV_EINVAL;
    if (base->listening) return 0;
    int status = uv_listen((uv_stream_t *)base->handle, backlog, __lmk_uv_on_connection);
    if (!status) base->listening = true;
    return status;
}

static void __lmk_uv_on_udp_send(uv_udp_send_t* req, int status) {
    lmk_UvRequest* request = (lmk_UvRequest*)req->data;
    ssize_t written = status < 0 || is_undefined(request->buffer) ? 0 : (ssize_t)request->buffer->length;
    __lmk_uv_request_finish(request, status, written);
}

static void __lmk_uv_on_udp_recv(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const struct sockaddr* address, unsigned int flags) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)handle->data;
    if (is_undefined(base) || is_undefined(base->pendingRead)) {
        return;
    }

    lmk_UvRequest* request = base->pendingRead;
    if (!nread && !address) return; /* An empty datagram has an address. */
    uv_udp_recv_stop(handle);
    request->flags = flags;
    if (is_not_undefined(address)) {
        memcpy(&request->address, address, __lmk_uv_sockaddr_size(address));
    }
    if (is_not_undefined(request->buffer)) {
        __lmk_uv_buffer_commit_read(request->buffer, buf, nread);
    }
    __lmk_uv_request_finish(request, nread < 0 ? (int)nread : 0, nread > 0 ? nread : 0);
}

/* Extended filesystem operations copy results on their parked producer
 * before cleaning this request. Reuse the normal scheduler/cancellation path. */
void lmk_uv_fs_ready(uv_fs_t *req) {
    __lmk_uv_request_finish(req->data, req->result < 0 ? (int)req->result : 0, req->result);
}

lmk_UvRequest *lmk_uv_fs_begin(lmk_TaskScope scope) {
    lmk_UvRequest *request = __lmk_uv_request_new(scope.lifetime, scope.thread->runtime,
        NULL, scope.context, lmk_UvRequestFs);
    request->req.fs.data = request;
    return request;
}

void lmk_uv_fs_submitted(lmk_UvRequest *request, int status) {
    if (status < 0) __lmk_uv_request_finish(request, status, 0);
}

static void __lmk_uv_on_fs(uv_fs_t* req) {
    lmk_UvRequest* request = (lmk_UvRequest*)req->data;
    if (req->fs_type == UV_FS_STAT || req->fs_type == UV_FS_LSTAT || req->fs_type == UV_FS_FSTAT) {
        request->currentStat = req->statbuf;
        request->pointerResult = &request->currentStat;
    }
    if (req->fs_type == UV_FS_READ && is_not_undefined(request->buffer)) {
        __lmk_uv_buffer_commit_read(request->buffer, &request->buffer->uv, req->result);
    } else if (req->fs_type == UV_FS_WRITE && is_not_undefined(request->buffer)) {
        __lmk_uv_buffer_prepare_write(request->buffer);
    }
    ssize_t result = req->result;
    if (req->fs_type == UV_FS_SCANDIR && result > 0) {
        if ((size_t)result > SIZE_MAX / sizeof(uv_dirent_t)) result = UV_EOVERFLOW;
        else {
            request->entries = lmk_chunk_alloc(request->lifetime, result * sizeof(uv_dirent_t), lmk_TypeStream);
            while (request->entryCount < (size_t)result) {
                uv_dirent_t *entry = &request->entries[request->entryCount];
                int status = uv_fs_scandir_next(req, entry);
                if (status < 0) { result = status; break; }
                entry->name = __lmk_uv_copy_text(request->lifetime, entry->name);
                request->entryCount++;
            }
            // Unix libuv releases the previous dirent on the next call.
            // Consume EOF too, otherwise the last dirent can leak on Linux.
            if (result > 0) {
                uv_dirent_t end;
                int status = uv_fs_scandir_next(req, &end);
                if (status != UV_EOF) result = status < 0 ? status : UV_EIO;
            }
        }
    }
    uv_fs_req_cleanup(req);
    __lmk_uv_request_finish(request, result < 0 ? (int)result : 0, result < 0 ? 0 : result);
}

/* A reusable timer is referenced only while a Landmark producer waits.
 * An idle subscriber never strands shutdown. Slow readers observe the
 * latest sequence number without allocating a request per elapsed tick. */
static void on_tick(uv_timer_t *handle) {
    lmk_UvTimer *timer = handle->data;
    if (timer->ticks < INT64_MAX) ++timer->ticks;
    if (timer->base.pendingEvent) {
        uv_unref(timer->base.handle);
        timer->delivered = timer->ticks;
        __lmk_uv_request_finish(timer->base.pendingEvent, 0, timer->ticks);
    }
}

int lmk_uv_timer_start(lmk_UvTimer *timer, uint64_t delay, uint64_t repeat) {
    if (!timer || !atomic_load(&timer->base.open) || atomic_load(&timer->base.closing))
        return UV_EBADF;
    /* A sleep owns its auto-closing handle until the callback completes. */
    if (timer->base.pendingEvent && timer->base.pendingEvent->kind == lmk_UvRequestTimer)
        return UV_EBUSY;
    lmk_uv_timer_stop(timer);
    timer->ticks = timer->delivered = 0;
    uv_update_time(timer->base.runtime->loop);
    int status = uv_timer_start(&timer->handle, on_tick, delay, repeat);
    uv_unref(timer->base.handle);
    return status;
}

lmk_UvRequest *lmk_uv_timer_next(lmk_TaskScope scope, lmk_UvTimer *timer) {
    lmk_UvRequest *req = __lmk_uv_request_new(scope.lifetime, scope.thread->runtime,
        scope.task, scope.context, lmk_UvRequestTick);
    if (!timer || !atomic_load(&timer->base.open) || atomic_load(&timer->base.closing)) {
        __lmk_uv_request_finish(req, UV_EBADF, 0);
    } else if (timer->base.pendingEvent) {
        __lmk_uv_request_finish(req, UV_EBUSY, 0);
    } else if (timer->delivered != timer->ticks) {
        timer->delivered = timer->ticks;
        __lmk_uv_request_finish(req, 0, timer->ticks);
    } else if (!uv_is_active(timer->base.handle)) {
        __lmk_uv_request_finish(req, UV_EOF, 0);
    } else {
        req->handleOwner = &timer->base;
        timer->base.pendingEvent = req;
        uv_ref(timer->base.handle);
    }
    return req;
}

static void __lmk_uv_on_timer(uv_timer_t* handle) {
    lmk_UvHandleBase* base = handle->data;
    if (is_undefined(base) || is_undefined(base->pendingEvent)) {
        return;
    }
    uv_timer_stop(handle);
    __lmk_uv_request_finish(base->pendingEvent, 0, 1);

    /* libuv owns the handle through the close callback. */
    lmk_uv_handle_close(base);
}

static void __lmk_uv_on_signal(uv_signal_t* handle, int signum) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)handle->data;
    if (is_undefined(base) || is_undefined(base->pendingEvent)) {
        return;
    }
    uv_signal_stop(handle);
    __lmk_uv_request_finish(base->pendingEvent, 0, signum);
}

static void __lmk_uv_on_fs_event(uv_fs_event_t* handle, const char* filename, int events, int status) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)handle->data;
    if (is_undefined(base) || is_undefined(base->pendingEvent)) {
        return;
    }

    lmk_UvRequest* request = base->pendingEvent;
    request->events = (unsigned int)events;
    request->primaryText = __lmk_uv_copy_text(request->lifetime, filename);
    uv_fs_event_stop(handle);
    __lmk_uv_request_finish(request, status, events);
}

static void __lmk_uv_on_fs_poll(uv_fs_poll_t* handle, int status, const uv_stat_t* previous, const uv_stat_t* current) {
    lmk_UvHandleBase* base = (lmk_UvHandleBase*)handle->data;
    if (is_undefined(base) || is_undefined(base->pendingEvent)) {
        return;
    }

    lmk_UvRequest* request = base->pendingEvent;
    if (is_not_undefined(previous)) {
        request->previousStat = *previous;
    }
    if (is_not_undefined(current)) {
        request->currentStat = *current;
        request->pointerResult = &request->currentStat;
    }
    uv_fs_poll_stop(handle);
    __lmk_uv_request_finish(request, status, status < 0 ? 0 : 1);
}

static void __lmk_uv_on_getaddrinfo(uv_getaddrinfo_t* req, int status, struct addrinfo* result) {
    lmk_UvRequest* request = (lmk_UvRequest*)req->data;
    request->pointerResult = result;
    __lmk_uv_request_finish(request, status, status < 0 ? 0 : 1);
}

static void __lmk_uv_on_getnameinfo(uv_getnameinfo_t* req, int status, const char* hostname, const char* service) {
    lmk_UvRequest* request = (lmk_UvRequest*)req->data;
    if (status >= 0) {
        request->primaryText = __lmk_uv_copy_text(request->lifetime, hostname);
        request->secondaryText = __lmk_uv_copy_text(request->lifetime, service);
        request->pointerResult = request->primaryText;
    }
    __lmk_uv_request_finish(request, status, status < 0 ? 0 : 1);
}

lmk_IoBuffer* lmk_io_buffer_new(lmk_Lifetime* lifetime, size_t capacity) {
    lmk_IoBuffer* buffer = (lmk_IoBuffer*)lmk_chunk_alloc(lifetime, sizeof(lmk_IoBuffer), lmk_TypeStream);
    buffer->capacity = capacity;
    buffer->length = 0;
    buffer->data = (char*)lmk_chunk_alloc(lifetime, capacity == 0 ? 1 : capacity, lmk_TypeByte);
    buffer->uv = uv_buf_init(buffer->data, (unsigned int)capacity);
    return buffer;
}

void lmk_io_buffer_reset(lmk_IoBuffer* buffer) {
    if (is_undefined(buffer)) {
        return;
    }
    buffer->length = 0;
    buffer->uv = uv_buf_init(buffer->data, (unsigned int)buffer->capacity);
}

void lmk_io_buffer_prepare_uv(lmk_IoBuffer* buffer) {
    if (is_undefined(buffer)) {
        return;
    }

    size_t length = buffer->length;
    if (length > buffer->capacity) {
        length = buffer->capacity;
    }

    buffer->uv = uv_buf_init(buffer->data, (unsigned int)length);
}

int lmk_io_parse_ip_address(const char* ip, int port, struct sockaddr_storage* outAddr) {
    if (is_undefined(ip) || is_undefined(outAddr) || port < 0 || port > 65535) {
        return UV_EINVAL;
    }

    memset(outAddr, 0, sizeof(*outAddr));

    int status = uv_ip4_addr(ip, port, (struct sockaddr_in*)outAddr);
    if (status == 0) {
        return 0;
    }

    return uv_ip6_addr(ip, port, (struct sockaddr_in6*)outAddr);
}

lmk_Completer* lmk_uv_request_completer(lmk_Lifetime* lifetime, lmk_UvRequest* request) {
    return lmk_completer_new(lifetime, lmk_uv_request_poll, request);
}

uint8_t lmk_uv_request_poll(lmk_Completer* completer, lmk_Task* task) {
    lmk_UvRequest* request = (lmk_UvRequest*)completer->userData;
    if (is_undefined(request)) {
        lmk_completer_resolve(completer, null);
        return true;
    }

    if (is_undefined(request->task) && is_not_undefined(task)) {
        request->task = task;
        request->runtime = task->runtime;
    }

    if (atomic_load_explicit(&request->completed, memory_order_acquire)) {
        lmk_completer_resolve(completer, request);
        return true;
    }

    lmk_completer_yield(completer, request);
    return false;
}

uint8_t lmk_uv_request_is_complete(lmk_UvRequest* request) {
    return is_not_undefined(request) && atomic_load_explicit(&request->completed, memory_order_acquire);
}

int lmk_uv_request_status(lmk_UvRequest* request) {
    return is_undefined(request) ? UV_EINVAL : request->status;
}

ssize_t lmk_uv_request_result(lmk_UvRequest* request) {
    return is_undefined(request) ? 0 : request->result;
}

void* lmk_uv_request_pointer(lmk_UvRequest* request) {
    return is_undefined(request) ? null : request->pointerResult;
}

lmk_UvTcp* lmk_uv_tcp_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext) {
    lmk_UvTcp* tcp = lmk_chunk_alloc(lifetime, sizeof(lmk_UvTcp), lmk_TypeStream);
    memset(tcp, 0, sizeof(lmk_UvTcp));
    __lmk_uv_handle_init_base(&tcp->base, lifetime, thread, parentContext, (uv_handle_t*)&tcp->handle);
    if (uv_tcp_init(thread->eventLoop, &tcp->handle) < 0) {
        atomic_store_explicit(&tcp->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return tcp;
}

int lmk_uv_tcp_bind(lmk_UvTcp* tcp, const struct sockaddr* address, unsigned int flags) {
    return uv_tcp_bind(&tcp->handle, address, flags);
}

lmk_UvRequest* lmk_uv_tcp_connect(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvTcp* tcp, const struct sockaddr* address) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestConnect);
    request->handleOwner = &tcp->base;
    request->req.connect.data = request;
    int status = uv_tcp_connect(&request->req.connect, &tcp->handle, address, __lmk_uv_on_connect);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_tcp_accept(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvTcp* server, lmk_UvTcp* client, int backlog) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestStreamAccept);
    request->handleOwner = &server->base;
    request->pointerResult = &client->handle;
    int status = server->base.pendingAccept ? UV_EBUSY : lmk_uv_listen(&server->base, backlog);
    if (status < 0) __lmk_uv_request_finish(request, status, 0);
    else {
        server->base.pendingAccept = request;
        if (server->base.connectionReady)
            __lmk_uv_on_connection((uv_stream_t *)&server->handle, 0);
    }
    return request;
}

lmk_UvUdp* lmk_uv_udp_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext) {
    int status;
    return lmk_uv_udp_new_ex(lifetime, thread, parentContext, AF_UNSPEC, &status);
}

/* Eager creation for pre-bind UDP options avoids uv_udp_open, which can
 * implicitly request address reuse even when only port sharing was selected. */
lmk_UvUdp* lmk_uv_udp_new_ex(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext,
                             unsigned family, int *status) {
    lmk_UvUdp* udp = (lmk_UvUdp*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvUdp), lmk_TypeStream);
    memset(udp, 0, sizeof(lmk_UvUdp));
    __lmk_uv_handle_init_base(&udp->base, lifetime, thread, parentContext, (uv_handle_t*)&udp->handle);
    *status = uv_udp_init_ex(thread->eventLoop, &udp->handle, family);
    if (*status < 0) {
        atomic_store_explicit(&udp->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return udp;
}

int lmk_uv_udp_bind(lmk_UvUdp* udp, const struct sockaddr* address, unsigned int flags) {
    return uv_udp_bind(&udp->handle, address, flags);
}

int lmk_uv_udp_connect(lmk_UvUdp* udp, const struct sockaddr* address) {
    return uv_udp_connect(&udp->handle, address);
}

lmk_UvRequest* lmk_uv_udp_send(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvUdp* udp, lmk_IoBuffer* buffer, const struct sockaddr* address) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestUdpSend);
    request->buffer = buffer;
    __lmk_uv_buffer_prepare_write(buffer);
    request->req.udpSend.data = request;
    int status = uv_udp_send(&request->req.udpSend, &udp->handle, &buffer->uv, 1, address, __lmk_uv_on_udp_send);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_udp_recv(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvUdp* udp, lmk_IoBuffer* buffer, unsigned int flags) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestUdpRecv);
    request->buffer = buffer;
    request->flags = flags;
    request->handleOwner = &udp->base;
    if (udp->base.pendingRead) {
        __lmk_uv_request_finish(request, UV_EBUSY, 0);
        return request;
    }
    udp->base.pendingRead = request;
    int status = uv_udp_recv_start(&udp->handle, __lmk_uv_on_stream_alloc, __lmk_uv_on_udp_recv);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvPipe* lmk_uv_pipe_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext, int ipc) {
    lmk_UvPipe* pipe = (lmk_UvPipe*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvPipe), lmk_TypeStream);
    memset(pipe, 0, sizeof(lmk_UvPipe));
    __lmk_uv_handle_init_base(&pipe->base, lifetime, thread, parentContext, (uv_handle_t*)&pipe->handle);
    if (uv_pipe_init(thread->eventLoop, &pipe->handle, ipc) < 0) {
        atomic_store_explicit(&pipe->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return pipe;
}

int lmk_uv_pipe_bind(lmk_UvPipe* pipe, const char* name) {
    if (PIPE_API(uv_pipe_bind2))
        return uv_pipe_bind2(&pipe->handle, name, strlen(name), UV_PIPE_NO_TRUNCATE);
    if (strlen(name) >= sizeof(((struct sockaddr_un *)0)->sun_path)) return UV_ENAMETOOLONG;
    return uv_pipe_bind(&pipe->handle, name);
}

int lmk_uv_pipe_open(lmk_UvPipe* pipe, int fd) {
    return uv_pipe_open(&pipe->handle, fd);
}

lmk_UvRequest* lmk_uv_pipe_connect(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvPipe* pipe, const char* name) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestConnect);
    request->handleOwner = &pipe->base;
    request->req.connect.data = request;
    if (PIPE_API(uv_pipe_connect2)) {
        int rc = uv_pipe_connect2(&request->req.connect, &pipe->handle, name, strlen(name),
                                  UV_PIPE_NO_TRUNCATE, __lmk_uv_on_connect);
        if (rc < 0) __lmk_uv_request_finish(request, rc, 0);
    } else if (strlen(name) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
        __lmk_uv_request_finish(request, UV_ENAMETOOLONG, 0);
    } else uv_pipe_connect(&request->req.connect, &pipe->handle, name, __lmk_uv_on_connect);
    return request;
}

lmk_UvRequest* lmk_uv_pipe_accept(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvPipe* server, lmk_UvPipe* client, int backlog) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestStreamAccept);
    request->handleOwner = &server->base;
    request->pointerResult = &client->handle;
    int status = server->base.pendingAccept ? UV_EBUSY : lmk_uv_listen(&server->base, backlog);
    if (status < 0) __lmk_uv_request_finish(request, status, 0);
    else {
        server->base.pendingAccept = request;
        if (server->base.connectionReady)
            __lmk_uv_on_connection((uv_stream_t *)&server->handle, 0);
    }
    return request;
}

lmk_UvTty* lmk_uv_tty_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext, uv_file fd, int readable) {
    lmk_UvTty* tty = (lmk_UvTty*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvTty), lmk_TypeStream);
    memset(tty, 0, sizeof(lmk_UvTty));
    __lmk_uv_handle_init_base(&tty->base, lifetime, thread, parentContext, (uv_handle_t*)&tty->handle);
    if (uv_tty_init(thread->eventLoop, &tty->handle, fd, readable) < 0) {
        atomic_store_explicit(&tty->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return tty;
}

int lmk_uv_tty_set_mode(lmk_UvTty* tty, uv_tty_mode_t mode) {
    return uv_tty_set_mode(&tty->handle, mode);
}

int lmk_uv_tty_reset_mode(void) {
    return uv_tty_reset_mode();
}

uv_stream_t* lmk_tty_stream_uv(lmk_LandmarkTTYStream* stream) {
    return is_undefined(stream) ? null : (uv_stream_t*)&stream->handle;
}

lmk_LandmarkTTYStream* lmk_tty_stream_acquire(lmk_Thread* thread, uv_file fd, int readable, uint8_t exclusiveAccess, int* outStatus) {
    if (is_not_undefined(outStatus)) {
        *outStatus = UV_EINVAL;
    }
    if (is_undefined(thread) || is_undefined(thread->eventLoop)) {
        return null;
    }

    lmk_LandmarkTTYStream** slot = __lmk_uv_thread_tty_slot(thread, fd);
    if (is_undefined(slot)) {
        return null;
    }

    lmk_LandmarkTTYStream* existing = *slot;
    if (is_not_undefined(existing) &&
        atomic_load_explicit(&existing->open, memory_order_acquire) &&
        !atomic_load_explicit(&existing->closing, memory_order_acquire)) {
        if (exclusiveAccess && atomic_load_explicit(&existing->refCount, memory_order_acquire) > 0) {
            if (is_not_undefined(outStatus)) {
                *outStatus = UV_EBUSY;
            }
            return null;
        }
        atomic_fetch_add_explicit(&existing->refCount, 1, memory_order_acq_rel);
        if (is_not_undefined(outStatus)) {
            *outStatus = 0;
        }
        return existing;
    }

    lmk_LandmarkTTYStream* stream =
        (lmk_LandmarkTTYStream*)__lmk_chunk_alloc(sizeof(lmk_LandmarkTTYStream));
    memset(stream, 0, sizeof(lmk_LandmarkTTYStream));
    stream->thread = thread;
    stream->fd = fd;
    stream->readable = readable;
    stream->exclusiveAccess = exclusiveAccess;
    atomic_init(&stream->refCount, 1);
    atomic_init(&stream->open, false);
    atomic_init(&stream->closing, false);

    int status = uv_tty_init(thread->eventLoop, &stream->handle, fd, readable);
    if (status < 0) {
        __lmk_chunk_dealloc(stream);
        if (is_not_undefined(outStatus)) {
            *outStatus = status;
        }
        return null;
    }

    stream->handle.data = stream;
    atomic_store_explicit(&stream->open, true, memory_order_release);
    *slot = stream;
    if (is_not_undefined(outStatus)) {
        *outStatus = 0;
    }
    return stream;
}

void lmk_tty_stream_release(lmk_LandmarkTTYStream* stream) {
    if (is_undefined(stream)) {
        return;
    }

    size_t previous = atomic_fetch_sub_explicit(&stream->refCount, 1, memory_order_acq_rel);
    if (previous > 1) {
        return;
    }

    atomic_store_explicit(&stream->refCount, 0, memory_order_release);
    uint8_t expected = false;
    if (atomic_compare_exchange_strong_explicit(
            &stream->closing,
            &expected,
            true,
            memory_order_acq_rel,
            memory_order_relaxed) &&
        atomic_load_explicit(&stream->open, memory_order_acquire)) {
        stream->handle.data = stream;
        uv_close((uv_handle_t*)&stream->handle, __lmk_uv_on_tty_closed);
    }
}

/* A queued descriptor transfer follows the same cancellation and buffer
 * lifetime rules as a write. Only the completion callback releases the task. */
lmk_UvRequest *lmk_uv_stream_pass(lmk_TaskScope scope, uv_stream_t *stream,
                                  lmk_IoBuffer *buffer, uv_stream_t *transfer) {
    lmk_UvRequest *request = __lmk_uv_request_new(scope.lifetime, scope.thread->runtime,
        scope.task, scope.context, lmk_UvRequestWrite);
    request->buffer = buffer;
    __lmk_uv_buffer_prepare_write(buffer);
    request->req.write.data = request;
    int status = uv_write2(&request->req.write, stream, &buffer->uv, 1, transfer, __lmk_uv_on_write);
    if (status < 0) __lmk_uv_request_finish(request, status, 0);
    return request;
}

lmk_UvRequest* lmk_uv_stream_write(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_stream_t* stream, lmk_IoBuffer* buffer) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestWrite);
    request->buffer = buffer;
    __lmk_uv_buffer_prepare_write(buffer);
    request->req.write.data = request;
    int status = uv_write(&request->req.write, stream, &buffer->uv, 1, __lmk_uv_on_write);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_stream_read(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_stream_t* stream, lmk_IoBuffer* buffer) {
    lmk_UvHandleBase* base = stream->data;
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestStreamRead);
    request->buffer = buffer;
    request->handleOwner = base;
    if (base->pendingRead) {
        __lmk_uv_request_finish(request, UV_EBUSY, 0);
        return request;
    }
    base->pendingRead = request;
    int status = uv_read_start(stream, __lmk_uv_on_stream_alloc, __lmk_uv_on_stream_read);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_stream_shutdown(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_stream_t* stream) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestShutdown);
    request->req.shutdown.data = request;
    int status = uv_shutdown(&request->req.shutdown, stream, __lmk_uv_on_shutdown);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_fs_open(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* path, int flags, int mode) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFs);
    request->req.fs.data = request;
    int status = uv_fs_open(loop, &request->req.fs, path, flags, mode, __lmk_uv_on_fs);
    if (status < 0) {
        uv_fs_req_cleanup(&request->req.fs);
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_fs_read(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, uv_file file, lmk_IoBuffer* buffer, int64_t offset) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFs);
    request->buffer = buffer;
    __lmk_uv_buffer_prepare_read(buffer, buffer->capacity);
    request->req.fs.data = request;
    int status = uv_fs_read(loop, &request->req.fs, file, &buffer->uv, 1, offset, __lmk_uv_on_fs);
    if (status < 0) {
        uv_fs_req_cleanup(&request->req.fs);
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_fs_write(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, uv_file file, lmk_IoBuffer* buffer, int64_t offset) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFs);
    request->buffer = buffer;
    __lmk_uv_buffer_prepare_write(buffer);
    request->req.fs.data = request;
    int status = uv_fs_write(loop, &request->req.fs, file, &buffer->uv, 1, offset, __lmk_uv_on_fs);
    if (status < 0) {
        uv_fs_req_cleanup(&request->req.fs);
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_fs_close(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, uv_file file) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFs);
    request->req.fs.data = request;
    int status = uv_fs_close(loop, &request->req.fs, file, __lmk_uv_on_fs);
    if (status < 0) {
        uv_fs_req_cleanup(&request->req.fs);
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_fs_stat(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* path) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFs);
    request->req.fs.data = request;
    int status = uv_fs_stat(loop, &request->req.fs, path, __lmk_uv_on_fs);
    if (status < 0) {
        uv_fs_req_cleanup(&request->req.fs);
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_fs_scandir(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* path, int flags) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFs);
    request->req.fs.data = request;
    int status = uv_fs_scandir(loop, &request->req.fs, path, flags, __lmk_uv_on_fs);
    if (status < 0) {
        uv_fs_req_cleanup(&request->req.fs);
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

/* Metadata mutations share the same completion and cleanup as reads. */
lmk_UvRequest *lmk_uv_fs_change(lmk_TaskScope scope, uv_fs_type kind, uv_file fd,
                                 const char *path, const char *destination, int64_t length) {
    uv_loop_t *loop = scope.thread->eventLoop;
    lmk_UvRequest *request = __lmk_uv_request_new(scope.lifetime, scope.thread->runtime,
                                                  scope.task, scope.context, lmk_UvRequestFs);
    uv_fs_t *req = &request->req.fs;
    req->data = request;
    int status;
    switch (kind) {
    case UV_FS_FSYNC: status = uv_fs_fsync(loop, req, fd, __lmk_uv_on_fs); break;
    case UV_FS_FTRUNCATE: status = uv_fs_ftruncate(loop, req, fd, length, __lmk_uv_on_fs); break;
    case UV_FS_MKDIR: status = uv_fs_mkdir(loop, req, path, 0777, __lmk_uv_on_fs); break;
    case UV_FS_RMDIR: status = uv_fs_rmdir(loop, req, path, __lmk_uv_on_fs); break;
    case UV_FS_UNLINK: status = uv_fs_unlink(loop, req, path, __lmk_uv_on_fs); break;
    case UV_FS_RENAME: status = uv_fs_rename(loop, req, path, destination, __lmk_uv_on_fs); break;
    case UV_FS_COPYFILE: status = uv_fs_copyfile(loop, req, path, destination, 0, __lmk_uv_on_fs); break;
    default: __lmk_uv_request_finish(request, UV_EINVAL, 0); return request;
    }
    if (status < 0) {
        uv_fs_req_cleanup(req);
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

int lmk_uv_fs_scandir_next(lmk_UvRequest* request, uv_dirent_t* entry) {
    if (is_undefined(request)) {
        return UV_EINVAL;
    }
    if (!entry || request->kind != lmk_UvRequestFs || !atomic_load(&request->completed))
        return UV_EINVAL;
    if (request->status < 0) return request->status;
    if (request->entryIndex == request->entryCount) return UV_EOF;
    *entry = request->entries[request->entryIndex++];
    return 0;
}

lmk_UvTimer* lmk_uv_timer_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext) {
    lmk_UvTimer* timer = (lmk_UvTimer*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvTimer), lmk_TypeRunnable);
    memset(timer, 0, sizeof(lmk_UvTimer));
    __lmk_uv_handle_init_base(&timer->base, lifetime, thread, parentContext, (uv_handle_t*)&timer->handle);
    if (uv_timer_init(thread->eventLoop, &timer->handle) < 0) {
        atomic_store_explicit(&timer->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return timer;
}

lmk_UvRequest* lmk_uv_timer_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvTimer* timer, uint64_t timeout, uint64_t repeat) {
    /* Never overwrite a parked waiter or rearm a closing sleep handle. */
    int status = !timer || !atomic_load(&timer->base.open) || atomic_load(&timer->base.closing)
        ? UV_EBADF : timer->base.pendingEvent ? UV_EBUSY : 0;
    if (!status && repeat) status = lmk_uv_timer_start(timer, timeout, repeat);
    if (status) {
        lmk_UvRequest *failed = __lmk_uv_request_new(lifetime, runtime, task, parentContext,
            repeat ? lmk_UvRequestTick : lmk_UvRequestTimer);
        __lmk_uv_request_finish(failed, status, 0);
        return failed;
    }
    if (repeat) {
        return lmk_uv_timer_next(lmk_task_scope(lifetime, timer->base.thread, parentContext, task), timer);
    }
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestTimer);
    request->handleOwner = &timer->base;
    timer->base.pendingEvent = request;
    /* Account for time spent running the submitting task before arming. */
    uv_update_time(timer->base.runtime->loop);
    uv_ref(timer->base.handle);
    status = uv_timer_start(&timer->handle, __lmk_uv_on_timer, timeout, 0);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
        lmk_uv_handle_close(&timer->base);
    }
    return request;
}

int lmk_uv_timer_stop(lmk_UvTimer* timer) {
    if (is_undefined(timer)) {
        return UV_EINVAL;
    }
    if (!atomic_load(&timer->base.open) || atomic_load(&timer->base.closing))
        return UV_EBADF;
    ++timer->generation;
    timer->delivered = timer->ticks;
    __lmk_uv_cancel_pending(timer->base.pendingEvent);
    return uv_timer_stop(&timer->handle);
}

lmk_UvRequest* landmark_task_sleep(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Task* task, lmk_Context ctx, uint64_t ms) {
    lmk_UvTimer* timer = lmk_uv_timer_new(lifetime, thread, ctx);
    if (!timer || !atomic_load(&timer->base.open)) {
        return null;
    }
    return lmk_uv_timer_wait(lifetime, thread->runtime, task, ctx, timer, ms, 0);
}

lmk_UvRequest* landmark_task_sleep_scope(lmk_TaskScope scope, uint64_t ms) {
    return landmark_task_sleep(scope.lifetime, scope.thread, scope.task, scope.context, ms);
}

lmk_UvSignal* lmk_uv_signal_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext) {
    lmk_UvSignal* signalHandle = lmk_chunk_alloc(lifetime, sizeof(lmk_UvSignal), lmk_TypeRunnable);
    memset(signalHandle, 0, sizeof(lmk_UvSignal));
    __lmk_uv_handle_init_base(&signalHandle->base, lifetime, thread, parentContext, (uv_handle_t*)&signalHandle->handle);
    if (uv_signal_init(thread->eventLoop, &signalHandle->handle) < 0) {
        atomic_store_explicit(&signalHandle->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return signalHandle;
}

lmk_UvRequest* lmk_uv_signal_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvSignal* signalHandle, int signum) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestSignal);
    request->handleOwner = &signalHandle->base;
    signalHandle->base.pendingEvent = request;
    int status = uv_signal_start_oneshot(&signalHandle->handle, __lmk_uv_on_signal, signum);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

int lmk_uv_signal_stop(lmk_UvSignal* signalHandle) {
    if (is_undefined(signalHandle)) {
        return UV_EINVAL;
    }
    __lmk_uv_cancel_pending(signalHandle->base.pendingEvent);
    return uv_signal_stop(&signalHandle->handle);
}

lmk_UvFsEvent* lmk_uv_fs_event_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext) {
    lmk_UvFsEvent* eventHandle = (lmk_UvFsEvent*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvFsEvent), lmk_TypeRunnable);
    memset(eventHandle, 0, sizeof(lmk_UvFsEvent));
    __lmk_uv_handle_init_base(&eventHandle->base, lifetime, thread, parentContext, (uv_handle_t*)&eventHandle->handle);
    if (uv_fs_event_init(thread->eventLoop, &eventHandle->handle) < 0) {
        atomic_store_explicit(&eventHandle->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return eventHandle;
}

lmk_UvRequest* lmk_uv_fs_event_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvFsEvent* eventHandle, const char* path, unsigned int flags) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFsEvent);
    request->handleOwner = &eventHandle->base;
    eventHandle->base.pendingEvent = request;
    int status = uv_fs_event_start(&eventHandle->handle, __lmk_uv_on_fs_event, path, flags);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

int lmk_uv_fs_event_stop(lmk_UvFsEvent* eventHandle) {
    if (is_undefined(eventHandle)) {
        return UV_EINVAL;
    }
    __lmk_uv_cancel_pending(eventHandle->base.pendingEvent);
    return uv_fs_event_stop(&eventHandle->handle);
}

lmk_UvFsPoll* lmk_uv_fs_poll_new(lmk_Lifetime* lifetime, lmk_Thread* thread, lmk_Context parentContext) {
    lmk_UvFsPoll* pollHandle = (lmk_UvFsPoll*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvFsPoll), lmk_TypeRunnable);
    memset(pollHandle, 0, sizeof(lmk_UvFsPoll));
    __lmk_uv_handle_init_base(&pollHandle->base, lifetime, thread, parentContext, (uv_handle_t*)&pollHandle->handle);
    if (uv_fs_poll_init(thread->eventLoop, &pollHandle->handle) < 0) {
        atomic_store_explicit(&pollHandle->base.open, false, memory_order_release);
        __lmk_uv_unpin_context(lifetime, parentContext.staticLifetime, parentContext.localLifetime, parentContext.objectLifetime);
    }
    return pollHandle;
}

lmk_UvRequest* lmk_uv_fs_poll_wait(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, lmk_UvFsPoll* pollHandle, const char* path, unsigned int interval) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestFsPoll);
    request->handleOwner = &pollHandle->base;
    pollHandle->base.pendingEvent = request;
    int status = uv_fs_poll_start(&pollHandle->handle, __lmk_uv_on_fs_poll, path, interval);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

int lmk_uv_fs_poll_stop(lmk_UvFsPoll* pollHandle) {
    if (is_undefined(pollHandle)) {
        return UV_EINVAL;
    }
    __lmk_uv_cancel_pending(pollHandle->base.pendingEvent);
    return uv_fs_poll_stop(&pollHandle->handle);
}

lmk_UvRequest* lmk_uv_getaddrinfo(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const char* node, const char* service, const struct addrinfo* hints) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestGetAddrInfo);
    request->req.addrinfo.data = request;
    int status = uv_getaddrinfo(loop, &request->req.addrinfo, __lmk_uv_on_getaddrinfo, node, service, hints);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

lmk_UvRequest* lmk_uv_getnameinfo(lmk_Lifetime* lifetime, lmk_Runtime* runtime, lmk_Task* task, lmk_Context parentContext, uv_loop_t* loop, const struct sockaddr* address, int flags) {
    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task, parentContext, lmk_UvRequestGetNameInfo);
    request->req.nameinfo.data = request;
    int status = uv_getnameinfo(loop, &request->req.nameinfo, __lmk_uv_on_getnameinfo, address, flags);
    if (status < 0) {
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

void lmk_uv_freeaddrinfo(struct addrinfo* addressInfo) {
    uv_freeaddrinfo(addressInfo);
}

/*
 * lmk_uv_stdin_read — async read from a raw stdin TTY handle.
 *
 * Unlike lmk_uv_stream_read, this function works with streams that do NOT
 * have a pre-existing lmk_UvHandleBase attached to their ->data field (e.g.
 * the thread's raw uv_tty_t* stdIn set up during lmk_thread_setup).  It
 * creates a temporary lmk_UvHandleBase in `lifetime`, attaches it to the
 * stream, and issues uv_read_start using the standard internal callbacks.
 *
 * After the single-shot read completes the base remains in the arena until
 * `lifetime` is released; subsequent reads will replace ->data with a fresh
 * base, so concurrent re-use of the same handle is safe as long as only one
 * read is in flight at a time.
 *
 * Parameters
 *   lifetime      — arena lifetime that owns the request and temp base.
 *   runtime       — scheduler to re-enqueue the task on completion.
 *   task          — task to resume; may be null for fire-and-check usage.
 *   parentContext — context whose lifetimes are pinned during the read.
 *   stdin_handle  — the raw uv_tty_t* from lmk_Thread->stdIn.
 *   buffer        — pre-allocated IoBuffer (capacity bytes available).
 *
 * Returns a lmk_UvRequest* that can be polled via lmk_uv_request_completer.
 */
lmk_UvRequest* lmk_uv_stdin_read(lmk_Lifetime* lifetime, lmk_Runtime* runtime,
                                   lmk_Task* task, lmk_Context parentContext,
                                   lmk_Thread* thread, lmk_IoBuffer* buffer) {
    /* At least one of runtime or task must be non-null so the request can
     * be re-enqueued when the read completes. */
    if (is_undefined(runtime) && is_undefined(task)) {
        return null;
    }

    lmk_UvRequest* request = __lmk_uv_request_new(lifetime, runtime, task,
                                                    parentContext,
                                                    lmk_UvRequestStreamRead);
    request->buffer = buffer;
    lmk_Thread* owner = is_not_undefined(thread) ? thread
                      : (is_not_undefined(runtime) ? runtime->owner
                         : (is_not_undefined(task) && is_not_undefined(task->runtime) ? task->runtime->owner : null));
    int acquireStatus = 0;
    lmk_LandmarkTTYStream* stdinStream = lmk_tty_stream_acquire(owner, LMK_IO_STDIN, 1, true, &acquireStatus);
    if (is_undefined(stdinStream)) {
        if (acquireStatus == UV_EBUSY && is_not_undefined(task)) {
            lmk_task_raise_error(task,
                                 parentContext.localLifetime,
                                 "ERR_STREAM_BUSY",
                                 "Standard Input is already open on this thread",
                                 "stdin is exclusive per thread; close the active stdin stream before opening another read.");
        }
        __lmk_uv_request_finish(request, acquireStatus < 0 ? acquireStatus : UV_EIO, 0);
        return request;
    }
    request->ttyStream = stdinStream;
    uv_tty_t* stdin_handle = &stdinStream->handle;

    /* Allocate a temporary UvHandleBase so the standard stream callbacks
     * can track pendingRead without requiring the handle to be permanently
     * registered as a lmk_UvHandleBase-owned handle. */
    lmk_UvHandleBase* base =
        (lmk_UvHandleBase*)lmk_chunk_alloc(lifetime, sizeof(lmk_UvHandleBase),
                                             lmk_TypeStream);
    memset(base, 0, sizeof(lmk_UvHandleBase));
    base->runtime = is_not_undefined(runtime) ? runtime
                    : (is_not_undefined(task) ? task->runtime : null);
    base->thread   = owner;
    base->context  = parentContext;
    base->lifetime = lifetime;
    base->handle   = (uv_handle_t*)stdin_handle;
    atomic_init(&base->open, true);
    atomic_init(&base->closing, false);
    base->staticLifetime = null;
    base->localLifetime = null;
    base->objectLifetime = null;

    /* Build the request. */
    request->handleOwner = base;
    base->pendingRead    = request;

    /* Attach our base to the handle and start reading. */
    stdin_handle->data = base;
    int status = uv_read_start((uv_stream_t*)stdin_handle,
                                __lmk_uv_on_stream_alloc,
                                __lmk_uv_on_stream_read);
    if (status < 0) {
        stdin_handle->data = stdinStream;
        __lmk_uv_request_finish(request, status, 0);
    }
    return request;
}

/* Reset uses libuv's own close operation. Never issue a second uv_close.
 * A pending read needs ordinary cancellation before the reset. */
int lmk_uv_tcp_reset(lmk_UvHandleBase *base) {
    if (base->pendingRead) return UV_EBUSY;
    int status = uv_tcp_close_reset((uv_tcp_t *)base->handle, __lmk_uv_on_handle_closed);
    if (!status) atomic_store(&base->closing, true);
    return status;
}

int lmk_uv_handle_close(lmk_UvHandleBase* handle) {
    if (is_undefined(handle) || is_undefined(handle->handle)) {
        return UV_EINVAL;
    }

    uint8_t expected = false;
    if (!atomic_compare_exchange_strong_explicit(
            &handle->closing,
            &expected,
            true,
            memory_order_acq_rel,
            memory_order_relaxed)) {
        return 0;
    }

    __lmk_uv_cancel_pending(handle->pendingRead);
    __lmk_uv_cancel_pending(handle->pendingAccept);
    __lmk_uv_cancel_pending(handle->pendingEvent);
    uv_close(handle->handle, __lmk_uv_on_handle_closed);
    return 0;
}

/* Owner-loop only. Stop subscriptions before unlinking their single waiter.
 * Pool requests, writes and connects retain their buffers and wakeup until
 * the real callback, including when uv_cancel reports UV_EBUSY. */
void lmk_uv_request_cancel(lmk_UvRequest* request) {
    if (!request || atomic_load(&request->completed)) return;
    lmk_UvHandleBase *base = request->handleOwner;
    uv_handle_t *handle = base ? base->handle : NULL;
    switch (request->kind) {
    case lmk_UvRequestFs:
        if (request->req.fs.fs_type != UV_FS_CLOSE && request->req.fs.fs_type != UV_FS_CLOSEDIR)
            (void)uv_cancel((uv_req_t *)&request->req.fs);
        return;
    case lmk_UvRequestGetAddrInfo:
        (void)uv_cancel((uv_req_t *)&request->req.addrinfo);
        return;
    case lmk_UvRequestGetNameInfo:
        (void)uv_cancel((uv_req_t *)&request->req.nameinfo);
        return;
    case lmk_UvRequestConnect:
        if (base) lmk_uv_handle_close(base);
        return;
    case lmk_UvRequestWrite:
    case lmk_UvRequestShutdown:
        /* The actual completion still owns the borrowed bytes and wakeup. */
        if (request->abortStream) request->abortStream(request->userData);
        return;
    case lmk_UvRequestUdpSend:
        return;
    case lmk_UvRequestStreamRead:
        uv_read_stop((uv_stream_t *)handle);
        if (request->ttyStream) handle->data = request->ttyStream;
        break;
    case lmk_UvRequestUdpRecv: uv_udp_recv_stop((uv_udp_t *)handle); break;
    case lmk_UvRequestTick:
        // Cancelling a subscription leaves other and future ticks intact.
        uv_unref(handle);
        break;
    case lmk_UvRequestTimer: uv_timer_stop((uv_timer_t *)handle); break;
    case lmk_UvRequestSignal: uv_signal_stop((uv_signal_t *)handle); break;
    case lmk_UvRequestFsEvent: uv_fs_event_stop((uv_fs_event_t *)handle); break;
    case lmk_UvRequestFsPoll: uv_fs_poll_stop((uv_fs_poll_t *)handle); break;
    default: break;
    }
    bool close_timer = request->kind == lmk_UvRequestTimer;
    __lmk_uv_request_finish(request, UV_ECANCELED, 0);
    if (close_timer) lmk_uv_handle_close(base);
}
