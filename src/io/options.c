/* Nonblocking handle queries and controls execute on the owning loop.
 * Handle validation happens before every access, including aliased closes. */
#include "../task/result.h"
#include <limits.h>
#include <string.h>

void lm_tcp_no_delay(lm_IO *const *self, bool enabled) {
    uv_tcp_t *tcp = (uv_tcp_t *)lm_io_handle(self);
    if (tcp)
        lm_uv_error(uv_tcp_nodelay(tcp, enabled));
}

void lm_tcp_keepalive(lm_IO *const *self, bool enabled, int64_t seconds) {
    uv_tcp_t *tcp = (uv_tcp_t *)lm_io_handle(self);
    if (tcp)
        lm_uv_error(seconds < (enabled ? 1 : 0) || seconds > INT_MAX / 1000
                        ? UV_EINVAL
                        : uv_tcp_keepalive(tcp, enabled, (unsigned)seconds));
}

void lm_tcp_accepts(lm_IO *const *self, bool enabled) {
    uv_tcp_t *tcp = (uv_tcp_t *)lm_io_handle(self);
    if (tcp)
        lm_uv_error(uv_tcp_simultaneous_accepts(tcp, enabled));
}

/* libuv interprets zero as a query. A setter must supply a positive size. */
static int64_t buffer_size(lm_IO *const *self, int64_t bytes, bool send) {
    uv_handle_t *h = lm_io_handle(self);
    if (!h)
        return 0;
    if (bytes < 0 || bytes > INT_MAX) {
        lm_uv_error(UV_EINVAL);
        return 0;
    }
    int value = (int)bytes;
    lm_uv_error(send ? uv_send_buffer_size(h, &value) : uv_recv_buffer_size(h, &value));
    return value;
}

int64_t lm_socket_send_size(lm_IO *const *self) { return buffer_size(self, 0, true); }
int64_t lm_socket_receive_size(lm_IO *const *self) { return buffer_size(self, 0, false); }
void lm_socket_send_buffer(lm_IO *const *self, int64_t bytes) {
    if (bytes <= 0)
        lm_uv_error(UV_EINVAL);
    else
        buffer_size(self, bytes, true);
}
void lm_socket_receive_buffer(lm_IO *const *self, int64_t bytes) {
    if (bytes <= 0)
        lm_uv_error(UV_EINVAL);
    else
        buffer_size(self, bytes, false);
}

bool lm_stream_readable(lm_IO *const *self) {
    uv_stream_t *h = (uv_stream_t *)lm_io_handle(self);
    return h && uv_is_readable(h);
}
bool lm_stream_writable(lm_IO *const *self) {
    uv_stream_t *h = (uv_stream_t *)lm_io_handle(self);
    return h && uv_is_writable(h);
}
int64_t lm_stream_queued(lm_IO *const *self) {
    uv_stream_t *h = (uv_stream_t *)lm_io_handle(self);
    return h ? (int64_t)uv_stream_get_write_queue_size(h) : 0;
}

/* Try APIs borrow a single buffer only for the duration of this call. */
int64_t lm_stream_try_write(lm_IO *const *self, lmk_String data) {
    uv_stream_t *h = (uv_stream_t *)lm_io_handle(self);
    if (!h || !data.length)
        return 0;
    if (data.length > INT_MAX) {
        lm_uv_error(UV_EINVAL);
        return 0;
    }
    uv_buf_t buf = uv_buf_init((char *)data.data, (unsigned)data.length);
    int n = uv_try_write(h, &buf, 1);
    if (n < 0) {
        lm_uv_error(n);
        return 0;
    }
    return n;
}

void lm_udp_disconnect(lm_IO *const *self) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    if (udp)
        lm_uv_error(uv_udp_connect(udp, NULL));
}
int64_t lm_udp_queued(lm_IO *const *self) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    return udp ? (int64_t)uv_udp_get_send_queue_size(udp) : 0;
}
int64_t lm_udp_pending(lm_IO *const *self) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    return udp ? (int64_t)uv_udp_get_send_queue_count(udp) : 0;
}
void lm_udp_broadcast(lm_IO *const *self, bool enabled) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    if (udp)
        lm_uv_error(uv_udp_set_broadcast(udp, enabled));
}
void lm_udp_ttl(lm_IO *const *self, int64_t hops) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    if (udp)
        lm_uv_error(hops < 1 || hops > 255 ? UV_EINVAL : uv_udp_set_ttl(udp, (int)hops));
}
void lm_udp_loop(lm_IO *const *self, bool enabled) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    if (udp)
        lm_uv_error(uv_udp_set_multicast_loop(udp, enabled));
}
void lm_udp_multicast_ttl(lm_IO *const *self, int64_t hops) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    if (udp)
        lm_uv_error(hops < 0 || hops > 255 ? UV_EINVAL : uv_udp_set_multicast_ttl(udp, (int)hops));
}

/* Numeric literals may include a scope suffix. Never silently truncate an
 * address at a NUL or reinterpret malformed input as the default interface. */
static bool literal(lmk_String input, char out[256]) {
    if (!input.length || input.length >= 256 || memchr(input.data, 0, input.length)) {
        lm_uv_error(UV_EINVAL);
        return false;
    }
    memcpy(out, input.data, input.length);
    out[input.length] = 0;
    return true;
}

void lm_udp_interface(lm_IO *const *self, lmk_String address) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    char local[256];
    if (udp && (!address.length || literal(address, local)))
        lm_uv_error(uv_udp_set_multicast_interface(udp, address.length ? local : NULL));
}

void lm_udp_membership(lm_IO *const *self, lmk_String group, lmk_String address, lmk_String source,
                       bool join) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    char multicast[256], local[256], sender[256];
    if (!udp || !literal(group, multicast) || (address.length && !literal(address, local)))
        return;
    const char *iface = address.length ? local : NULL;
    uv_membership action = join ? UV_JOIN_GROUP : UV_LEAVE_GROUP;
    if (!source.length)
        lm_uv_error(uv_udp_set_membership(udp, multicast, iface, action));
    else if (literal(source, sender))
        lm_uv_error(uv_udp_set_source_membership(udp, multicast, iface, sender, action));
}

static int64_t try_send(uv_udp_t *udp, lmk_String data, struct sockaddr *address) {
    if (data.length > INT_MAX) {
        lm_uv_error(UV_EINVAL);
        return 0;
    }
    uv_buf_t buf = uv_buf_init(data.length ? (char *)data.data : "", (unsigned)data.length);
    int n = uv_udp_try_send(udp, &buf, 1, address);
    if (n < 0) {
        lm_uv_error(n);
        return 0;
    }
    return n;
}
int64_t lm_udp_try_send(lm_IO *const *self, lmk_String data) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    return udp ? try_send(udp, data, NULL) : 0;
}
int64_t lm_udp_try_send_to(lm_IO *const *self, lmk_String data, lmk_String address, int64_t port) {
    uv_udp_t *udp = (uv_udp_t *)lm_io_handle(self);
    char ip[256];
    struct sockaddr_storage dest;
    if (!udp || !literal(address, ip))
        return 0;
    if (port < 1 || port > 65535 || lmk_io_parse_ip_address(ip, (int)port, &dest)) {
        lm_uv_error(UV_EINVAL);
        return 0;
    }
    return try_send(udp, data, (struct sockaddr *)&dest);
}

static lmk_String pipe_name(lm_IO *const *self, bool peer) {
    uv_pipe_t *pipe = (uv_pipe_t *)lm_io_handle(self);
    if (!pipe)
        return (lmk_String){0};
    char path[4096];
    size_t size = sizeof path;
    int rc = peer ? uv_pipe_getpeername(pipe, path, &size) : uv_pipe_getsockname(pipe, path, &size);
    if (rc) {
        lm_uv_error(rc);
        return (lmk_String){0};
    }
    return lm_text(path, size);
}
lmk_String lm_pipe_local(lm_IO *const *self) { return pipe_name(self, false); }
lmk_String lm_pipe_peer(lm_IO *const *self) { return pipe_name(self, true); }
void lm_pipe_permissions(lm_IO *const *self, bool read, bool write) {
    uv_pipe_t *pipe = (uv_pipe_t *)lm_io_handle(self);
    int flags = (read ? UV_READABLE : 0) | (write ? UV_WRITABLE : 0);
    if (pipe)
        lm_uv_error(flags ? uv_pipe_chmod(pipe, flags) : UV_EINVAL);
}

static int terminal_size(lm_IO *const *self, bool width) {
    uv_tty_t *tty = (uv_tty_t *)lm_io_handle(self);
    int columns = 0, rows = 0;
    if (tty)
        lm_uv_error(uv_tty_get_winsize(tty, &columns, &rows));
    return width ? columns : rows;
}
int64_t lm_tty_columns(lm_IO *const *self) { return terminal_size(self, true); }
int64_t lm_tty_rows(lm_IO *const *self) { return terminal_size(self, false); }
