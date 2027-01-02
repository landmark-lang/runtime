/* Memory-only HTTP/2 adapter. nghttp2 owns framing, HPACK, stream state,
 * flow control, validation of pseudo-fields and SETTINGS. None of its
 * callbacks can park or call an application handler. The owning Landmark
 * loop delivers completed requests and serializes transport writes. */
/* Include before Landmark's legacy "exclusive" macro. */
#include <nghttp2/nghttp2.h>

#include "http.h"
#include <stdio.h>
#include <string.h>

#if NGHTTP2_VERSION_NUM < 0x014000
#error "Landmark HTTP/2 requires libnghttp2 >= 1.64"
#endif

enum { STREAMS = 16, TOTAL_BODY = 8388608 };
typedef struct {
    lmk_Lifetime *arena;
    HttpMessage *message;
    lm_Cancellation *cancel;
    lmk_String host, authority, output;
    size_t offset, metadata;
    int64_t deadline;
    /* Stream identity and interim replies belong to the protocol driver. */
    int32_t id;
    bool ready, answered, rejected, trailers, expect;
} Stream;
typedef struct {
    nghttp2_session *wire;
    Stream streams[STREAMS];
    size_t limit, incoming, outgoing;
    int64_t remaining, idle;
} Session;

static bool same(const uint8_t *p, size_t n, const char *s) {
    return n == strlen(s) && !memcmp(p, s, n);
}
static Stream *lookup(nghttp2_session *wire, int32_t id) {
    return nghttp2_session_get_stream_user_data(wire, id);
}

/* A reset cancels only this stream. A handler that was already runnable
 * still owns a region edge until it unwinds, even if the slot is reused. */
static void release_stream(Session *session, Stream *s) {
    if (!s || !s->arena)
        return;
    if (!s->answered)
        lm_cancel_request(&s->cancel);
    session->incoming -= s->message->body.length;
    session->outgoing -= s->output.length;
    lm_region_release(s->arena);
    *s = (Stream){0};
}

static int closed(nghttp2_session *wire, int32_t id, uint32_t reason, void *user) {
    (void)reason;
    ((Session *)user)->idle = lm_monotonic_ms() + 10000;
    release_stream(user, lookup(wire, id));
    return 0;
}

void lm_h2_close(void *ptr) {
    Session *session = ptr;
    if (!session || !session->wire)
        return;
    nghttp2_session_del(session->wire);
    session->wire = NULL;
    for (size_t i = 0; i < STREAMS; i++)
        release_stream(session, &session->streams[i]);
}

static int reset(nghttp2_session *wire, int32_t id, uint32_t code) {
    Stream *s = lookup(wire, id);
    if (s) {
        s->ready = false;
        s->rejected = true;
    }
    return nghttp2_submit_rst_stream(wire, NGHTTP2_FLAG_NONE, id, code) ? NGHTTP2_ERR_CALLBACK_FAILURE
                                                                        : 0;
}

static int begin(nghttp2_session *wire, const nghttp2_frame *frame, void *user) {
    Session *session = user;
    int32_t id = frame->hd.stream_id;
    if (frame->headers.cat != NGHTTP2_HCAT_REQUEST) {
        Stream *s = lookup(wire, id);
        if (!s || s->trailers || !(frame->hd.flags & NGHTTP2_FLAG_END_STREAM))
            return reset(wire, id, NGHTTP2_PROTOCOL_ERROR);
        s->trailers = true;
        return 0;
    }
    if (!session->remaining)
        return reset(wire, id, NGHTTP2_REFUSED_STREAM);
    for (size_t i = 0; i < STREAMS; i++) {
        Stream *s = &session->streams[i];
        if (s->arena)
            continue;
        s->arena = lm_region_new();
        LM_FRAME(NULL, s->arena);
        s->message = lm_new_block(sizeof(HttpMessage));
        s->id = id;
        *s->message = (HttpMessage){.version = 20};
        s->cancel = lm_cancel_source();
        s->deadline = lm_monotonic_ms() + 10000;
        if (nghttp2_session_set_stream_user_data(wire, id, s))
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        if (!--session->remaining && nghttp2_submit_goaway(wire, 0, id, NGHTTP2_NO_ERROR, NULL, 0))
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        return 0;
    }
    return reset(wire, id, NGHTTP2_REFUSED_STREAM);
}

/* Store decoded fields separately from trailers. The expanded header list
 * is bounded independently of the compressed frame and HPACK table sizes. */
static void add_field(lmk_Array *pairs, lmk_String key, lmk_String value) {
    if (!pairs->data) {
        *pairs = lm_array(NULL, 2 * HTTP_FIELDS, sizeof(lmk_String));
        pairs->length = 0;
    }
    lmk_String *fields = pairs->data;
    fields[pairs->length++] = key;
    fields[pairs->length++] = value;
}

static int header(nghttp2_session *wire, const nghttp2_frame *frame, const uint8_t *name, size_t n,
                  const uint8_t *value, size_t length, uint8_t flags, void *user) {
    (void)flags;
    Session *session = user;
    int32_t id = frame->hd.stream_id;
    Stream *s = lookup(wire, id);
    if (!s || s->rejected)
        return 0;
    HttpMessage *m = s->message;
    if (!n || (s->metadata += n + length + 32) > HTTP_HEAD ||
        m->fields.length + m->trailers.length >= 2 * HTTP_FIELDS)
        return reset(wire, id, NGHTTP2_ENHANCE_YOUR_CALM);
    LM_FRAME(NULL, s->arena);
    lmk_String v = lm_text((const char *)value, length);
    if (*name == ':') {
        if (s->trailers)
            return reset(wire, id, NGHTTP2_PROTOCOL_ERROR);
        if (same(name, n, ":method"))
            m->method = v;
        else if (same(name, n, ":path"))
            m->target = v;
        else if (same(name, n, ":authority"))
            s->authority = v;
        return 0;
    }
    lmk_String key = lm_text((const char *)name, n);
    if (s->trailers) {
        if (http_forbidden_trailer(key))
            return reset(wire, id, NGHTTP2_PROTOCOL_ERROR);
        add_field(&m->trailers, key, v);
    } else {
        if (same(name, n, "host")) {
            if (s->host.data)
                return reset(wire, id, NGHTTP2_PROTOCOL_ERROR);
            s->host = v;
        }
        if (same(name, n, "expect")) {
            if (!same(value, length, "100-continue"))
                return reset(wire, id, NGHTTP2_PROTOCOL_ERROR);
            s->expect = true;
        }
        if (same(name, n, "content-length")) {
            size_t count = 0;
            for (size_t i = 0; i < length; i++) {
                unsigned d = value[i] - '0';
                if (d > 9 || (count = count * 10 + d) > session->limit)
                    return reset(wire, id, NGHTTP2_CANCEL);
            }
        }
        add_field(&m->fields, key, v);
    }
    return 0;
}

static int data_chunk(nghttp2_session *wire, uint8_t flags, int32_t id, const uint8_t *data, size_t n,
                      void *user) {
    (void)flags;
    Stream *s = lookup(wire, id);
    Session *session = user;
    if (!s || s->rejected || !n)
        return 0;
    HttpMessage *m = s->message;
    if (n > session->limit - m->body.length || n > TOTAL_BODY - session->incoming)
        return reset(wire, id, NGHTTP2_CANCEL);
    LM_FRAME(NULL, s->arena);
    http_append(m, data, n, session->limit);
    session->incoming += n;
    return 0;
}

static nghttp2_nv nv(const char *name, lmk_String value) {
    return (nghttp2_nv){(uint8_t *)name, value.data, strlen(name), value.length, NGHTTP2_NV_FLAG_NONE};
}

static int received(nghttp2_session *wire, const nghttp2_frame *frame, void *user) {
    Session *session = user;
    if (frame->hd.type != NGHTTP2_HEADERS && frame->hd.type != NGHTTP2_DATA)
        return 0;
    int32_t id = frame->hd.stream_id;
    Stream *s = lookup(wire, id);
    if (!s || s->rejected)
        return 0;
    HttpMessage *m = s->message;
    if (frame->hd.type == NGHTTP2_HEADERS && !s->trailers) {
        lmk_String host = s->authority.data ? s->authority : s->host;
        if (!http_valid_host(host) || (s->host.data && !lm_equal(s->host, host)) ||
            !http_valid_target(m->method, m->target))
            return reset(wire, id, NGHTTP2_PROTOCOL_ERROR);
        if (!s->host.data) {
            if (m->fields.length >= 2 * HTTP_FIELDS)
                return reset(wire, id, NGHTTP2_ENHANCE_YOUR_CALM);
            LM_FRAME(NULL, s->arena);
            add_field(&m->fields, lm_text("host", 4), host);
        }
        if (s->expect && !(frame->hd.flags & NGHTTP2_FLAG_END_STREAM)) {
            nghttp2_nv cont = nv(":status", (lmk_String){0, 3, (uint8_t *)"100"});
            if (nghttp2_submit_headers(wire, 0, id, NULL, &cont, 1, NULL) < 0)
                return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        s->deadline = lm_monotonic_ms() + 30000;
    }
    if (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) {
        s->ready = true;
        session->idle = lm_monotonic_ms() + 10000;
    }
    return 0;
}

void *lm_h2_open(int64_t requests, int64_t limit) {
    Session *session = lm_new_block(sizeof(*session));
    *session =
        (Session){.remaining = requests, .idle = lm_monotonic_ms() + 10000, .limit = (size_t)limit};
    nghttp2_session_callbacks *callbacks = NULL;
    nghttp2_option *options = NULL;
    if (requests <= 0 || limit < 0 || limit > HTTP_BODY || nghttp2_session_callbacks_new(&callbacks) ||
        nghttp2_option_new(&options))
        goto bad;
    nghttp2_session_callbacks_set_on_begin_headers_callback(callbacks, begin);
    nghttp2_session_callbacks_set_on_header_callback(callbacks, header);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks, data_chunk);
    nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, received);
    nghttp2_session_callbacks_set_on_stream_close_callback(callbacks, closed);
    nghttp2_option_set_max_continuations(options, 8);
    nghttp2_option_set_max_outbound_ack(options, 128);
    if (nghttp2_session_server_new2(&session->wire, callbacks, session, options))
        goto bad;
    nghttp2_settings_entry settings[] = {{NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, STREAMS},
                                         {NGHTTP2_SETTINGS_MAX_HEADER_LIST_SIZE, HTTP_HEAD}};
    if (nghttp2_submit_settings(session->wire, 0, settings, 2))
        goto bad;
    nghttp2_session_callbacks_del(callbacks);
    nghttp2_option_del(options);
    lmk_alloc_getChunk(session)->deallocator = lm_h2_close;
    return session;
bad:
    nghttp2_session_callbacks_del(callbacks);
    nghttp2_option_del(options);
    lm_h2_close(session);
    http_error("HTTP2");
    return NULL;
}

void lm_h2_feed(void *ptr, lmk_Array input, int64_t count) {
    Session *session = ptr;
    if (!session->wire || count < 0 || (uint64_t)count > input.length || input.width != 1 ||
        nghttp2_session_mem_recv2(session->wire, input.data, (size_t)count) != count)
        http_error("HTTP2");
}

int64_t lm_h2_ready(void *ptr) {
    Session *session = ptr;
    for (size_t i = 0; i < STREAMS; i++) {
        Stream *s = &session->streams[i];
        if (s->ready)
            return s->id;
    }
    return 0;
}

void *lm_h2_take(void *ptr, int64_t id) {
    Session *session = ptr;
    Stream *s = session->wire ? lookup(session->wire, (int32_t)id) : NULL;
    if (!s || !s->ready) {
        http_error("HTTP2");
        return NULL;
    }
    s->ready = false;
    lm_region_depend(lm_destination(), s->arena);
    return s->message;
}

lm_Cancellation *lm_h2_token(void *ptr, int64_t id) {
    Session *session = ptr;
    Stream *s = session->wire ? lookup(session->wire, (int32_t)id) : NULL;
    if (!s) {
        http_error("HTTP2");
        return NULL;
    }
    return s->cancel;
}

/* Copy only the amount granted by the peer's current flow-control windows.
 * The representation lives in the stream arena until the last frame or reset. */
static nghttp2_ssize read_data(nghttp2_session *wire, int32_t id, uint8_t *buf, size_t length,
                               uint32_t *flags, nghttp2_data_source *source, void *user) {
    (void)wire;
    (void)id;
    (void)user;
    Stream *s = source->ptr;
    size_t n = s->output.length - s->offset;
    if (n > length)
        n = length;
    memcpy(buf, s->output.data + s->offset, n);
    s->offset += n;
    if (s->offset == s->output.length)
        *flags |= NGHTTP2_DATA_FLAG_EOF;
    return (nghttp2_ssize)n;
}

void lm_h2_reply(void *ptr, int64_t id, int64_t status, lmk_String type, lmk_Array fields,
                 lmk_String body) {
    Session *session = ptr;
    Stream *s = session->wire ? lookup(session->wire, (int32_t)id) : NULL;
    if (!s || s->rejected || s->answered)
        return;
    if (!http_valid_reply(status, type, fields)) {
        status = 500;
        type = (lmk_String){0};
        fields = (lmk_Array){0};
        body = (lmk_String){0};
    }
    bool omit = status == 204 || status == 304;
    size_t length = status == 205 ? 0 : body.length;
    size_t sent = omit || same(s->message->method.data, s->message->method.length, "HEAD") ? 0 : length;
    if (sent > TOTAL_BODY - session->outgoing) {
        if (reset(session->wire, (int32_t)id, NGHTTP2_CANCEL))
            http_error("HTTP2");
        return;
    }
    nghttp2_nv headers[HTTP_FIELDS + 4];
    size_t count = 0;
    char code[4], size[24];
    snprintf(code, sizeof code, "%d", (int)status);
    headers[count++] = nv(":status", (lmk_String){0, 3, (uint8_t *)code});
    const char *date = http_date();
    headers[count++] = nv("date", (lmk_String){0, strlen(date), (uint8_t *)date});
    if (type.length)
        headers[count++] = nv("content-type", type);
    if (!omit) {
        int n = snprintf(size, sizeof size, "%zu", length);
        headers[count++] = nv("content-length", (lmk_String){0, (size_t)n, (uint8_t *)size});
    }
    lmk_String *f = fields.data;
    for (size_t i = 0; i < fields.length; i += 2) {
        headers[count++] = (nghttp2_nv){f[i].data, f[i + 1].data, f[i].length, f[i + 1].length,
                                        NGHTTP2_NV_FLAG_NO_INDEX};
    }
    nghttp2_data_provider2 provider = {.source.ptr = s, .read_callback = read_data};
    if (sent) {
        LM_FRAME(NULL, s->arena);
        s->output = lm_text((const char *)body.data, sent);
        session->outgoing += sent;
    }
    s->answered = true;
    s->deadline = lm_monotonic_ms() + 30000;
    if (nghttp2_submit_response2(session->wire, (int32_t)id, headers, count, sent ? &provider : NULL))
        http_error("HTTP2");
}

/* Copy small control and HEADERS frames before the next provider call
 * invalidates its pointer. Coalesce them with the first DATA frame in one
 * transport write without reserving a large buffer per parked task. */
lmk_String lm_h2_drain(void *ptr) {
    Session *session = ptr;
    const uint8_t *data;
    uint8_t prefix[2048];
    size_t used = 0;
    for (unsigned i = 0; i < 16; i++) {
        nghttp2_ssize n = nghttp2_session_mem_send2(session->wire, &data);
        if (n < 0) {
            http_error("HTTP2");
            return (lmk_String){0};
        }
        if (!n)
            break;
        if ((size_t)n > sizeof(prefix) - used) {
            size_t len = used + (size_t)n;
            uint8_t *out = lmk_chunk_alloc(lm_destination(), len + 1, lmk_TypeByte);
            memcpy(out, prefix, used);
            memcpy(out + used, data, (size_t)n);
            out[len] = 0;
            return (lmk_String){len + 1, len, out};
        }
        memcpy(prefix + used, data, (size_t)n);
        used += (size_t)n;
    }
    return used ? lm_text((const char *)prefix, used) : (lmk_String){0};
}

bool lm_h2_live(void *ptr) {
    Session *session = ptr;
    return session->wire &&
           (nghttp2_session_want_read(session->wire) || nghttp2_session_want_write(session->wire));
}

int64_t lm_h2_deadline(void *ptr) {
    Session *session = ptr;
    int64_t deadline = INT64_MAX;
    for (size_t i = 0; i < STREAMS; i++) {
        Stream *s = &session->streams[i];
        if (s->arena && s->deadline < deadline)
            deadline = s->deadline;
    }
    return deadline == INT64_MAX ? session->idle : deadline;
}
