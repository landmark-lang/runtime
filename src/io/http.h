#ifndef LMK_HTTP_INTERNAL_H
#define LMK_HTTP_INTERNAL_H
#include <lmk/values.h>

/* Request storage lives in one Landmark arena. Arrays contain alternating
 * normalized names and original values, including repeats in received order.
 * No pointer into a reusable transport or nghttp2 buffer may escape. */
enum { HTTP_FIELDS = 100, HTTP_HEAD = 8192, HTTP_BODY = 8388608 };
typedef struct {
    lmk_String method, target, body;
    lmk_Array fields, trailers;
    int32_t stream;
    int version;
    bool keep, expect, done;
    size_t remaining, limit, overhead;
    enum { FIXED, SIZE_LINE, DATA, DATA_END, TRAILERS } phase;
} HttpMessage;

void http_append(HttpMessage *m, const uint8_t *p, size_t n);
void http_error(const char *code);
bool http_forbidden_trailer(lmk_String name);
bool http_valid_target(lmk_String method, lmk_String target);
bool http_valid_host(lmk_String host);
bool http_valid_reply(int64_t status, lmk_String type, lmk_Array fields);
const char *http_date(void);
#endif
