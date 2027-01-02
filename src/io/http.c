/* Bounded HTTP/1 framing and shared message operations. Keep the hot path
 * byte-oriented. In particular, never interpret arbitrary content as UTF-8
 * or use a NUL terminator to locate the next message on the wire. */
#include "http.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

void http_error(const char *code) {
    lm_raise(lm_text("Invalid HTTP message", 20), (lmk_String){0}, lm_text(code, strlen(code)));
}

static uint8_t lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static bool space(uint8_t c) { return c == ' ' || c == '\t'; }
static bool token(uint8_t c) {
    return (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'z') ||
           (c && strchr("!#$%&'*+-.^_`|~", c));
}
static bool equal(lmk_String s, const char *p) {
    return s.length == strlen(p) && !memcmp(s.data, p, s.length);
}
static bool ascii(lmk_String s, const char *p) {
    if (s.length != strlen(p))
        return false;
    for (size_t i = 0; i < s.length; ++i)
        if (lower(s.data[i]) != (uint8_t)p[i])
            return false;
    return true;
}
static bool valid_value(lmk_String s) {
    for (size_t i = 0; i < s.length; ++i)
        if ((s.data[i] < 32 && s.data[i] != '\t') || s.data[i] == 127)
            return false;
    return true;
}
lmk_String lm_http_lower(lmk_String name) {
    lmk_String s = lm_text((const char *)name.data, name.length);
    for (size_t i = 0; i < s.length; ++i)
        s.data[i] = lower(s.data[i]);
    return s;
}

/* HTTP/2 :path and the origin component of an HTTP/1 request. */
bool http_valid_target(lmk_String method, lmk_String target) {
    if (!method.length || !target.length)
        return false;
    for (size_t i = 0; i < method.length; ++i)
        if (!token(method.data[i]))
            return false;
    if (target.data[0] != '/')
        return equal(method, "OPTIONS") && equal(target, "*");
    for (size_t i = 0; i < target.length; ++i)
        if (target.data[i] <= 32 || target.data[i] == 127 || target.data[i] == '#')
            return false;
    return true;
}

bool http_valid_host(lmk_String s) {
    size_t i = 0;
    if (!s.length)
        return false;
    if (s.data[0] == '[') {
        while (i < s.length && s.data[i] != ']')
            ++i;
        if (i == s.length || i < 3 || i > INET6_ADDRSTRLEN)
            return false;
        char ip[INET6_ADDRSTRLEN];
        memcpy(ip, s.data + 1, i - 1);
        ip[i - 1] = 0;
        struct in6_addr parsed;
        if (memchr(ip, 0, i - 1) || uv_inet_pton(AF_INET6, ip, &parsed))
            return false;
        ++i;
    } else {
        while (i < s.length && s.data[i] != ':') {
            uint8_t c = s.data[i++];
            if (!((lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                  c == '.' || c == '_'))
                return false;
        }
        if (!i)
            return false;
    }
    if (i == s.length)
        return true;
    if (s.data[i++] != ':' || i == s.length)
        return false;
    unsigned port = 0;
    for (; i < s.length; ++i) {
        unsigned d = s.data[i] - '0';
        if (d > 9 || (port = port * 10 + d) > 65535)
            return false;
    }
    return true;
}

bool http_forbidden_trailer(lmk_String key) {
    return equal(key, "host") || equal(key, "content-length") || equal(key, "transfer-encoding") ||
           equal(key, "connection") || equal(key, "trailer") || equal(key, "upgrade") ||
           equal(key, "expect") || equal(key, "te") || equal(key, "authorization") ||
           equal(key, "cookie") || equal(key, "content-encoding") || equal(key, "content-type");
}

/* Split a private copy in place. Each resulting substring has a trailing
 * zero for native consumers, including an empty field value. */
static lmk_String cut(uint8_t *start, uint8_t *end) {
    *end = 0;
    return (lmk_String){end - start + 1, end - start, start};
}
static bool field(uint8_t *p, uint8_t *end, lmk_String *out) {
    uint8_t *name = p;
    while (p < end && token(*p)) {
        *p = lower(*p);
        ++p;
    }
    if (name == p || p == end || *p != ':')
        return false;
    out[0] = cut(name, p++);
    while (p < end && space(*p))
        ++p;
    while (end > p && space(end[-1]))
        --end;
    out[1] = cut(p, end);
    return valid_value(out[1]);
}

static bool closes(lmk_String value) {
    size_t i = 0;
    while (i < value.length) {
        while (i < value.length && space(value.data[i]))
            ++i;
        size_t begin = i;
        while (i < value.length && token(value.data[i]))
            ++i;
        if (i == begin || ascii((lmk_String){0, i - begin, value.data + begin}, "close"))
            return true;
        while (i < value.length && space(value.data[i]))
            ++i;
        if (i < value.length && value.data[i++] != ',')
            return true;
    }
    return !value.length;
}

static uint8_t *line_end(uint8_t *p, uint8_t *end) {
    uint8_t *cr = memchr(p, '\r', end - p);
    return cr && cr + 1 < end && cr[1] == '\n' ? cr : NULL;
}

/* Absolute-form is legal even at an origin server. Use its authority in
 * place of Host for routing. Never decode slashes or fragments in transit. */
static size_t authority_end(lmk_String target, size_t start) {
    while (start < target.length && target.data[start] != '/' && target.data[start] != '?')
        ++start;
    return start;
}

static bool request_target(HttpMessage *m, lmk_String *authority) {
    lmk_String t = m->target;
    if (!t.length || t.data[0] == '/' || t.data[0] == '*')
        return http_valid_target(m->method, t);
    size_t start = 0;
    if (t.length >= 7 && ascii((lmk_String){0, 7, t.data}, "http://"))
        start = 7;
    else if (t.length >= 8 && ascii((lmk_String){0, 8, t.data}, "https://"))
        start = 8;
    else
        return false;
    size_t end = authority_end(t, start);
    *authority = lm_text((const char *)t.data + start, end - start);
    if (!http_valid_host(*authority))
        return false;
    for (size_t i = 0; i < m->method.length; i++)
        if (!token(m->method.data[i]))
            return false;
    for (size_t i = end; i < t.length; i++)
        if (t.data[i] <= 32 || t.data[i] == 127 || t.data[i] == '#')
            return false;
    return m->method.length != 0;
}

/* Locate '?' by byte offset. A query can follow a multibyte path. Return
 * the original descriptor for the common case without any splitting. */
lmk_String lm_http_component(void *ptr, bool query) {
    if (!ptr)
        return (lmk_String){0};
    lmk_String t = ((HttpMessage *)ptr)->target;
    size_t begin = 0;
    if (t.length && t.data[0] != '/' && t.data[0] != '*')
        begin = authority_end(t, t.data[4] == ':' ? 7 : 8);
    uint8_t *split = memchr(t.data + begin, '?', t.length - begin);
    if (query) {
        if (!split)
            return (lmk_String){0};
        size_t offset = (size_t)(split + 1 - t.data);
        return (lmk_String){t.length - offset + 1, t.length - offset, split + 1};
    }
    if (!split && !begin)
        return t;
    size_t end = split ? (size_t)(split - t.data) : t.length;
    if (end == begin)
        return lm_text("/", 1);
    return lm_text((const char *)t.data + begin, end - begin);
}

/* HTTP/1 alone needs incremental framing state. Keep the decoded message
 * first so the existing opaque handle is also a valid HttpMessage pointer.
 * Only parse/feed/done/expect inspect the decoder tail. HTTP/2 hands off a
 * standalone HttpMessage and never allocates this state. */
typedef struct {
    HttpMessage message;
    size_t remaining, limit, overhead;
    enum { FIXED, SIZE_LINE, DATA, DATA_END, TRAILERS } phase;
    bool expect, done;
} HttpDecoder;

/* Reject ambiguous framing before passing even the first byte to a handler.
 * Preserve the complete, ordered field list for the lazy Landmark multimap. */
void *lm_http_parse(lmk_Array buf, int64_t start, int64_t end, int64_t limit) {
    const char *error = "HTTP_REQUEST";
    if (start < 0 || end <= start || (uint64_t)end > buf.length || buf.width != 1 ||
        end - start > HTTP_HEAD || limit < 0 || limit > HTTP_BODY)
        goto bad;
    lmk_String block = lm_bytes_range(buf, start, end);
    uint8_t *p = block.data, *stop = p + block.length, *line = line_end(p, stop);
    if (!line || line - p < 12)
        goto bad;
    uint8_t *sep = memchr(p, ' ', line - p);
    if (!sep || sep >= line - 9 || memcmp(line - 9, " HTTP/1.", 8) ||
        (line[-1] != '0' && line[-1] != '1'))
        goto bad;
    HttpDecoder *decoder = lm_new_block(sizeof(*decoder));
    *decoder = (HttpDecoder){.limit = (size_t)limit};
    HttpMessage *m = &decoder->message;
    m->version = line[-1] == '1' ? 11 : 10;
    m->method = cut(p, sep);
    m->target = cut(sep + 1, line - 9);
    if (equal(m->method, "CONNECT")) {
        error = "HTTP_TUNNEL";
        goto bad;
    }
    lmk_String authority = {0};
    if (!request_target(m, &authority))
        goto bad;
    m->keep = m->version == 11;
    bool host = false, length = false, chunked = false;
    lmk_String pairs[2 * HTTP_FIELDS];
    size_t count = 0;
    for (p = line + 2; p < stop; p = line + 2) {
        line = line_end(p, stop);
        if (!line)
            goto bad;
        if (p == line)
            break;
        if (count == 2 * HTTP_FIELDS) {
            error = "HTTP_HEADERS";
            goto bad;
        }
        if (!field(p, line, pairs + count))
            goto bad;
        lmk_String k = pairs[count++], v = pairs[count++];
        if (equal(k, "host")) {
            if (host || !http_valid_host(v))
                goto bad;
            if (authority.length)
                pairs[count - 1] = authority;
            host = true;
        } else if (equal(k, "connection")) {
            if (closes(v))
                m->keep = false;
        } else if (equal(k, "content-length")) {
            if (length || chunked || !v.length)
                goto bad;
            length = true;
            for (size_t i = 0; i < v.length; i++) {
                unsigned d = v.data[i] - '0';
                if (d > 9)
                    goto bad;
                if ((decoder->remaining = decoder->remaining * 10 + d) > decoder->limit) {
                    error = "HTTP_BODY";
                    goto bad;
                }
            }
        } else if (equal(k, "transfer-encoding")) {
            if (length || chunked || m->version != 11 || !ascii(v, "chunked"))
                goto bad;
            chunked = true;
            decoder->phase = SIZE_LINE;
        } else if (equal(k, "expect")) {
            if (decoder->expect || m->version != 11 || !ascii(v, "100-continue")) {
                error = "HTTP_EXPECT";
                goto bad;
            }
            decoder->expect = true;
        } else if (equal(k, "upgrade"))
            m->keep = false;
    }
    if (p == stop || p + 2 != stop || (m->version == 11 && !host))
        goto bad;
    if (!host && authority.length) {
        if (count == 2 * HTTP_FIELDS)
            goto bad;
        pairs[count++] = lm_text("host", 4);
        pairs[count++] = authority;
    }
    m->fields = lm_array(pairs, count, sizeof(lmk_String));
    decoder->done = !chunked && !decoder->remaining;
    return decoder;
bad:
    http_error(error);
    return NULL;
}

static int hex(uint8_t c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    c = lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Parse optional chunk extensions without interpreting them. Quoted strings
 * may contain escaped punctuation but never control bytes or a bare CR/LF. */
static bool extensions(uint8_t *p, uint8_t *end) {
    while (p < end) {
        while (p < end && space(*p))
            ++p;
        if (p == end || *p++ != ';')
            return false;
        while (p < end && space(*p))
            ++p;
        if (p == end || !token(*p))
            return false;
        while (p < end && token(*p))
            ++p;
        while (p < end && space(*p))
            ++p;
        if (p == end || *p != '=')
            continue;
        ++p;
        while (p < end && space(*p))
            ++p;
        if (p == end)
            return false;
        if (*p == '"') {
            ++p;
            while (p < end && *p != '"') {
                if (*p == '\\' && ++p == end)
                    return false;
                if ((*p < 32 && *p != '\t') || *p == 127)
                    return false;
                ++p;
            }
            if (p == end)
                return false;
            ++p;
        } else {
            if (!token(*p))
                return false;
            while (p < end && token(*p))
                ++p;
        }
    }
    return true;
}

/* Grow only in proportion to received bytes. A large advertised length
 * alone must not reserve that many bytes for every idle connection. */
void http_append(HttpMessage *m, const uint8_t *p, size_t n, size_t limit) {
    lmk_String *b = &m->body;
    size_t wanted = b->length + n;
    if (wanted >= b->capacity) {
        size_t cap = b->capacity ? b->capacity * 2 : 256;
        if (cap <= wanted)
            cap = wanted + 1;
        if (cap > limit + 1)
            cap = limit + 1;
        uint8_t *next = lmk_chunk_alloc(lm_destination(), cap, lmk_TypeByte);
        if (b->length)
            memcpy(next, b->data, b->length);
        b->capacity = cap;
        b->data = next;
    }
    memcpy(b->data + b->length, p, n);
    b->length = wanted;
    b->data[wanted] = 0;
}

/* Return the first unread offset. An incomplete framing line stays in the
 * input buffer across reads. Consume exactly the declared data and CRLF,
 * never a byte of the next pipelined request. */
int64_t lm_http_feed(void *ptr, lmk_Array buf, int64_t start, int64_t end) {
    HttpMessage *m = ptr;
    if (!m || m->version == 20 || !buf.data || start < 0 || end < start ||
        (uint64_t)end > buf.length || buf.width != 1)
        goto bad;
    HttpDecoder *decoder = ptr;
    uint8_t *base = buf.data, *p = base + start, *stop = base + end;
    while (p < stop && !decoder->done) {
        if (decoder->phase == DATA || decoder->phase == FIXED) {
            size_t n = (size_t)(stop - p);
            if (n > decoder->remaining)
                n = decoder->remaining;
            size_t bound = decoder->phase == FIXED ? m->body.length + decoder->remaining : decoder->limit;
            http_append(m, p, n, bound);
            p += n;
            if (!(decoder->remaining -= n)) {
                if (decoder->phase == FIXED)
                    decoder->done = true;
                else
                    decoder->phase = DATA_END;
            }
            continue;
        }
        if (decoder->phase == DATA_END) {
            if (stop - p < 2)
                break;
            if (*p != '\r' || p[1] != '\n')
                goto bad;
            p += 2;
            decoder->phase = SIZE_LINE;
            continue;
        }
        uint8_t *line = line_end(p, stop);
        if (!line) {
            if (stop - p >= HTTP_HEAD || memchr(p, '\n', stop - p))
                goto bad;
            break;
        }
        if ((decoder->overhead += line + 2 - p) > 65536)
            goto bad;
        if (decoder->phase == SIZE_LINE) {
            if (line == p || hex(*p) < 0)
                goto bad;
            while (p < line && hex(*p) >= 0) {
                decoder->remaining = decoder->remaining * 16 + hex(*p++);
                if (decoder->remaining > decoder->limit - m->body.length) {
                    http_error("HTTP_BODY");
                    return end;
                }
            }
            if (!extensions(p, line))
                goto bad;
            decoder->phase = decoder->remaining ? DATA : TRAILERS;
        } else if (line == p)
            decoder->done = true;
        else {
            if (!m->trailers.data) {
                m->trailers = lm_array(NULL, 2 * HTTP_FIELDS, sizeof(lmk_String));
                m->trailers.length = 0;
            }
            if (m->trailers.length == 2 * HTTP_FIELDS)
                goto bad;
            lmk_String copy = lm_text((const char *)p, line - p);
            lmk_String *pair = (lmk_String *)m->trailers.data + m->trailers.length;
            if (!field(copy.data, copy.data + copy.length, pair) || http_forbidden_trailer(*pair))
                goto bad;
            m->trailers.length += 2;
        }
        p = line + 2;
    }
    return p - base;
bad:
    http_error("HTTP_REQUEST");
    return end;
}

/* An HTTP/2 message can reach callers only after END_STREAM. Never
 * access an HTTP/1 decoder tail through a standalone stream message. */
bool lm_http_done(void *m) {
    return m && (((HttpMessage *)m)->version == 20 || ((HttpDecoder *)m)->done);
}
bool lm_http_expect(void *m) {
    return m && ((HttpMessage *)m)->version != 20 && ((HttpDecoder *)m)->expect;
}
bool lm_http_keep(void *m) { return m && ((HttpMessage *)m)->keep; }
int64_t lm_http_version(void *m) { return m ? ((HttpMessage *)m)->version : 0; }
lmk_String lm_http_method(void *m) { return m ? ((HttpMessage *)m)->method : (lmk_String){0}; }
lmk_String lm_http_target(void *m) { return m ? ((HttpMessage *)m)->target : (lmk_String){0}; }
lmk_String lm_http_body(void *m) { return m ? ((HttpMessage *)m)->body : (lmk_String){0}; }
lmk_Array lm_http_fields(void *m, bool trailers) {
    HttpMessage *msg = m;
    if (!msg)
        return (lmk_Array){0};
    return trailers ? msg->trailers : msg->fields;
}

/* Form data splits before decoding, so an escaped ampersand cannot create
 * a second key. Preserve duplicate keys, empty values and embedded zeros. */
static bool decode(uint8_t *a, uint8_t *end, lmk_String *result) {
    uint8_t *p = a, *out = a;
    while (p < end) {
        uint8_t c = *p++;
        if (c == '+')
            c = ' ';
        else if (c == '%') {
            if (end - p < 2 || hex(p[0]) < 0 || hex(p[1]) < 0)
                return false;
            c = hex(p[0]) * 16 + hex(p[1]);
            p += 2;
        }
        *out++ = c;
    }
    *result = cut(a, out);
    return true;
}

lmk_Array lm_http_params(lmk_String input) {
    if (!input.length)
        return (lmk_Array){0};
    lmk_String block = lm_text((const char *)input.data, input.length);
    uint8_t *p = block.data, *end = p + block.length;
    size_t count = 1;
    for (uint8_t *q = p; q < end; q++)
        if (*q == '&' && ++count > 1024)
            goto bad;
    lmk_Array fields = lm_array(NULL, count * 2, sizeof(lmk_String));
    lmk_String *out = fields.data;
    fields.length = 0;
    while (p < end) {
        uint8_t *last = memchr(p, '&', end - p);
        if (!last)
            last = end;
        if (last > p) {
            uint8_t *sep = memchr(p, '=', last - p);
            if (!sep)
                sep = last;
            if (!decode(p, sep, out++) || !decode(sep == last ? last : sep + 1, last, out++))
                goto bad;
            fields.length += 2;
        }
        if (last == end)
            break;
        p = last + 1;
    }
    return fields;
bad:
    http_error("HTTP_PARAMS");
    return (lmk_Array){0};
}

/* Application fields cannot override framing, hop-by-hop state, Date or
 * the representation type. Both protocol writers enforce the same rule. */
static bool valid_output(lmk_String v) {
    return !v.length || (!space(v.data[0]) && !space(v.data[v.length - 1]) && valid_value(v));
}

bool http_valid_reply(int64_t status, lmk_String type, lmk_Array fields) {
    if (status < 200 || status > 599 || type.length > HTTP_HEAD || !valid_output(type) ||
        fields.length % 2 || fields.length > HTTP_FIELDS * 2 ||
        (fields.length && (!fields.data || fields.width != sizeof(lmk_String))))
        return false;
    size_t total = type.length;
    lmk_String *f = fields.data;
    for (size_t i = 0; i < fields.length; i += 2) {
        lmk_String k = f[i], v = f[i + 1];
        if (!k.length || k.length > HTTP_HEAD || v.length > HTTP_HEAD ||
            (total += k.length + v.length + 4) > HTTP_HEAD || !valid_output(v))
            return false;
        for (size_t j = 0; j < k.length; j++)
            if (!token(k.data[j]) || lower(k.data[j]) != k.data[j])
                return false;
        if (equal(k, "content-length") || equal(k, "connection") || equal(k, "content-type") ||
            equal(k, "transfer-encoding") || equal(k, "trailer") || equal(k, "te") ||
            equal(k, "upgrade") || equal(k, "keep-alive") || equal(k, "proxy-connection") ||
            equal(k, "date"))
            return false;
    }
    return true;
}

/* IMF-fixdate is always English regardless of process locale. Reuse one
 * formatted second on this loop, copying into the outgoing wire buffer. */
const char *http_date(void) {
    static _Thread_local time_t previous;
    static _Thread_local char stamp[40];
    time_t now = time(NULL);
    if (!stamp[0] || now != previous) {
        static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        struct tm tm;
        if (!gmtime_r(&now, &tm))
            return "";
        snprintf(stamp, sizeof stamp, "%s, %02d %s %04d %02d:%02d:%02d GMT", days[tm.tm_wday],
                 tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
        previous = now;
    }
    return stamp;
}

static const char *phrase(int status) {
    switch (status) {
    case 200:
        return "OK";
    case 201:
        return "Created";
    case 202:
        return "Accepted";
    case 204:
        return "No Content";
    case 205:
        return "Reset Content";
    case 206:
        return "Partial Content";
    case 301:
        return "Moved Permanently";
    case 302:
        return "Found";
    case 303:
        return "See Other";
    case 304:
        return "Not Modified";
    case 307:
        return "Temporary Redirect";
    case 308:
        return "Permanent Redirect";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 408:
        return "Request Timeout";
    case 409:
        return "Conflict";
    case 413:
        return "Content Too Large";
    case 415:
        return "Unsupported Media Type";
    case 417:
        return "Expectation Failed";
    case 422:
        return "Unprocessable Content";
    case 429:
        return "Too Many Requests";
    case 431:
        return "Request Header Fields Too Large";
    case 500:
        return "Internal Server Error";
    case 501:
        return "Not Implemented";
    case 502:
        return "Bad Gateway";
    case 503:
        return "Service Unavailable";
    case 504:
        return "Gateway Timeout";
    default:
        return "";
    }
}

static uint8_t *put(uint8_t *p, const void *s, size_t n) {
    if (n)
        memcpy(p, s, n);
    return p + n;
}

/* Bound the fixed overhead and size the variable fields before allocating.
 * Build the response directly in one contiguous arena allocation for write. */
lmk_String lm_http_render(int64_t status, lmk_String type, lmk_Array fields, lmk_String body, bool head,
                          bool keep) {
    if (!http_valid_reply(status, type, fields)) {
        http_error("HTTP_RESPONSE");
        return (lmk_String){0};
    }
    bool omit = status == 204 || status == 304;
    size_t length = status == 205 ? 0 : body.length;
    size_t sent = (head || omit) ? 0 : length;
    if (sent > SIZE_MAX - HTTP_HEAD - 256)
        lm_fail("HTTP response overflow");
    lmk_String *f = fields.data;
    size_t capacity = 256 + type.length + sent;
    for (size_t i = 0; i < fields.length; i += 2)
        capacity += f[i].length + f[i + 1].length + 4;
    uint8_t *base = lmk_chunk_alloc(lm_destination(), capacity, lmk_TypeByte), *p = base;
    p = put(p, "HTTP/1.1 ", 9);
    *p++ = '0' + status / 100;
    *p++ = '0' + status / 10 % 10;
    *p++ = '0' + status % 10;
    *p++ = ' ';
    const char *reason = phrase((int)status), *date = http_date();
    p = put(p, reason, strlen(reason));
    p = put(p, "\r\nDate: ", 8);
    p = put(p, date, strlen(date));
    p = put(p, "\r\n", 2);
    if (type.length) {
        p = put(p, "Content-Type: ", 14);
        p = put(p, type.data, type.length);
        p = put(p, "\r\n", 2);
    }
    for (size_t i = 0; i < fields.length; i += 2) {
        p = put(p, f[i].data, f[i].length);
        p = put(p, ": ", 2);
        p = put(p, f[i + 1].data, f[i + 1].length);
        p = put(p, "\r\n", 2);
    }
    if (!omit) {
        char digits[24];
        size_t i = sizeof digits;
        do {
            digits[--i] = '0' + length % 10;
            length /= 10;
        } while (length);
        p = put(p, "Content-Length: ", 16);
        p = put(p, digits + i, sizeof digits - i);
        p = put(p, "\r\n", 2);
    }
    const char *ending = keep ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    p = put(p, ending, strlen(ending));
    p = put(p, body.data, sent);
    *p = 0;
    return (lmk_String){capacity, p - base, base};
}
