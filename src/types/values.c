#include <ctype.h>
#include <limits.h>
#include <lmk/values.h>
#include <stdio.h>
#include <string.h>

_Noreturn void lm_fail(const char *message) {
  lm_worker_trap(message);
  lmk_LandmarkError *err =
      lmk_runtime_error_new(__static, "ERR_LANDMARK", "Landmark trap", message);
  err->reason=lm_stack_trace(err->reason);
  __lmk_runtime_invoke_on_panic($mainThread, err);
  lmk_runtime_log_error(err);
  exit(EXIT_FAILURE);
}
_Noreturn void lm_panic(lmk_String s) {
  lmk_String text = lm_text((const char *)s.data, s.length);
  lm_fail((const char *)text.data);
}

static lmk_String buffer(size_t n) {
  if (n == SIZE_MAX)
    lm_fail("String too long");
  uint8_t *data = lmk_chunk_alloc(lm_destination(),n+1,lmk_TypeByte);
  data[n] = 0;
  return (lmk_String){n + 1, n, data};
}
lmk_String lm_text(const char *p, size_t n) {
  lmk_String s = buffer(n);
  if (n)
    memcpy(s.data, p, n);
  return s;
}
void lm_print(lmk_String s) {
  // This path must also work for pipes and regular files, where uv_tty_init
  // fails.
  if (s.length && fwrite(s.data, 1, s.length, stdout) != s.length)
    lm_fail("stdout write failed");
}
void lm_println(lmk_String s) {
  lm_print(s);
  if (fputc('\n', stdout) == EOF)
    lm_fail("stdout write failed");
}
bool lm_equal(lmk_String a, lmk_String b) {
  return a.length == b.length &&
         (!a.length || !memcmp(a.data, b.data, a.length));
}

/* Measure before allocating. No intermediate prefix survives in the arena,
 * and embedded zero bytes are data throughout both passes. */
lmk_String lm_join_text(const lmk_String *separator, lmk_Array parts) {
  if (!parts.length) return (lmk_String){0};
  if (parts.width != sizeof(lmk_String) || !parts.data)
    lm_fail("Expected an array of strings");
  const lmk_String *strings = parts.data;
  size_t length;
  if (__builtin_mul_overflow(parts.length - 1, separator->length, &length))
    lm_fail("String overflow");
  for (size_t i = 0; i < parts.length; i++)
    if (__builtin_add_overflow(length, strings[i].length, &length))
      lm_fail("String overflow");
  lmk_String out = buffer(length);
  uint8_t *cursor = out.data;
  for (size_t i = 0; i < parts.length; i++) {
    if (i && separator->length) {
      memcpy(cursor, separator->data, separator->length);
      cursor += separator->length;
    }
    if (strings[i].length) {
      memcpy(cursor, strings[i].data, strings[i].length);
      cursor += strings[i].length;
    }
  }
  return out;
}

void lm_append(lmk_String *s, lmk_String other) {
  if (other.length > SIZE_MAX - s->length)
    lm_fail("String overflow");
  lmk_String out = buffer(s->length + other.length);
  if (s->length)
    memcpy(out.data, s->data, s->length);
  if (other.length)
    memcpy(out.data + s->length, other.data, other.length);
  *s = out;
}
void lm_append_code(lmk_String *s, int64_t code) {
  if (code < 0 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
    lm_fail("Invalid Unicode scalar");
  uint8_t data[4];
  size_t n = code < 128 ? 1 : code < 2048 ? 2 : code < 65536 ? 3 : 4;
  for (size_t i = n - 1; i > 0; i--) {
    data[i] = 0x80 | (code & 63);
    code >>= 6;
  }
  data[0] = (n == 1 ? 0 : n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | code;
  lm_append(s, (lmk_String){n, n, data});
}
lmk_String lm_trim(const lmk_String *s) {
  size_t start = 0, end = s->length;
  while (start < end && isspace(s->data[start]))
    start++;
  while (end > start && isspace(s->data[end - 1]))
    end--;
  return start == end ? (lmk_String){0}
                      : lm_text((const char *)s->data + start, end - start);
}
lmk_String lm_remove(const lmk_String *s, lmk_String p) {
  if (!p.length)
    return *s;
  lmk_String out = buffer(s->length);
  size_t i = 0, j = 0;
  while (i < s->length) {
    if (p.length <= s->length - i && !memcmp(s->data + i, p.data, p.length))
      i += p.length;
    else
      out.data[j++] = s->data[i++];
  }
  out.length = j;
  out.data[j] = 0;
  return out;
}
lmk_String lm_unsigned(unsigned __int128 x) {
  char data[40];
  size_t i = sizeof data;
  do {
    data[--i] = '0' + x % 10;
    x /= 10;
  } while (x);
  return lm_text(data + i, sizeof data - i);
}
lmk_String lm_decimal(__int128 x) {
  if (x >= 0)
    return lm_unsigned(x);
  lmk_String s = lm_text("-", 1);
  lm_append(&s, lm_unsigned(0 - (unsigned __int128)x));
  return s;
}
lmk_Array lm_array(const void *src, size_t count, size_t width) {
  if (!width || count > SIZE_MAX / width || count > INT64_MAX)
    lm_fail("Invalid array size");
  size_t n = count * width;
  void *data = n ? lm_new_block(n) : NULL;
  if (src && n)
    memcpy(data, src, n);
  return (lmk_Array){data, count, width};
}
void *lm_at(lmk_Array a, int64_t i, size_t width) {
  if (i < 0 || (uint64_t)i >= a.length || width != a.width || !a.data)
    lm_fail("Array index out of bounds");
  return (uint8_t *)a.data + width * (size_t)i;
}
int64_t lm_count(const lmk_Array *a) { return a->length; }
int64_t lm_byte_length(const lmk_String *s) {
  if (s->length > INT64_MAX) lm_fail("String too long");
  return (int64_t)s->length;
}
uint8_t lm_byte_at(const lmk_String *s, int64_t index) {
  if (index < 0 || (uint64_t)index >= s->length)
    lm_fail("String byte index out of bounds");
  return s->data[index];
}
lmk_Array lm_args(const lmk_Environment *env) {
  lmk_Array a = lm_array(NULL, env->argc, sizeof(lmk_String));
  for (size_t i = 0; i < a.length; i++)
    ((lmk_String *)a.data)[i] = lm_text(env->argv[i], strlen(env->argv[i]));
  return a;
}

// Cells never move. A deleted address stays reserved until its entire
// arena retires, including when a stale alias escapes through a field.
void *lm_cell(size_t size, int type, bool writable) {
  void *cell = lmk_chunk_alloc(lm_destination(),size,type);
  lmk_alloc_getChunk(cell)->readOnly = !writable;
  return cell;
}
bool lm_writable(void *ptr, size_t size) {
  if (!lm_valid(ptr, size))
    return false;
  lmk_Chunk *c = lmk_alloc_getChunk(ptr);
  return !c->readOnly && !c->refLocks;
}
void *lm_box(const void *src, size_t n, int type) {
  void *ptr = lmk_chunk_alloc(lm_destination(),n,type);
  lmk_alloc_getChunk(ptr)->ownedRef = true;
  if (src)
    memcpy(ptr, src, n);
  return ptr;
}
void *lm_box_owned(const void *src,size_t width,int type,lmk_destructor drop) {
  void *ptr=lm_box(src,width,type);
  lmk_alloc_getChunk(ptr)->valueDrop=drop;
  return ptr;
}
bool lm_valid(const void *ptr, size_t n) {
  lmk_Chunk *c = lmk_alloc_resolve_chunk(ptr);
  if (!c)
    return false;
  size_t offset = (uintptr_t)ptr - (uintptr_t)lmk_chunk_data(c);
  return offset <= c->$size && n <= c->$size - offset;
}
void *lm_recover(void *ptr, int type) {
  lmk_Chunk *c = lmk_alloc_resolve_chunk(ptr);
  return c && lmk_chunk_data(c) == ptr && c->$type == (size_t)type ? ptr : NULL;
}
static lmk_Chunk *owned(void *ptr) {
  lmk_Chunk *c = lmk_alloc_resolve_chunk(ptr);
  if (!c || lmk_chunk_data(c) != ptr || !c->ownedRef)
    lm_fail("Expected a live owned reference");
  return c;
}
void lm_delete(void *ptr) {
  if (!ptr)
    return;
  lmk_Chunk *c = owned(ptr);
  if (c->refLocks)
    lm_fail("Cannot delete a locked reference");
  if (c->valueDrop) {
    lmk_destructor drop=c->valueDrop;
    c->valueDrop=NULL;
    c->ownedRef=false;
    drop(ptr);
  }
  // Keep the range for ownership barriers while hiding the address
  // from all reads, writes, reflection and erased-pointer recovery.
  c->ownedRef=false;
  c->invalidated=true;
  c->lifetime->length--;
  c->lifetime->size-=c->$size;
}
void *lm_move(void *ptr, lmk_Lifetime *target) {
  lmk_Chunk *c = owned(ptr);
  if (c->refLocks)
    lm_fail("Cannot move a locked reference");
  void *out = lmk_chunk_alloc(target, c->$size, c->$type);
  memcpy(out, ptr, c->$size);
  lmk_Chunk *moved=lmk_alloc_getChunk(out);
  moved->ownedRef = true;
  moved->valueDrop=c->valueDrop;
  c->valueDrop=NULL;
  lm_delete(ptr);
  return out;
}
void lm_lock(void *ptr) {
  lmk_Chunk *c = owned(ptr);
  if (c->refLocks == UINT_MAX)
    lm_fail("Reference lock overflow");
  c->refLocks++;
  lmk_lifetime_pin(c->lifetime);
}
void lm_unlock(void *ptr) {
  lmk_Chunk *c = owned(ptr);
  if (!c->refLocks)
    lm_fail("Reference is not locked");
  c->refLocks--;
  lmk_lifetime_unpin(c->lifetime);
}
uint8_t *lmk_getRawOf(void *p) { return lm_valid(p, 1) ? p : NULL; }
uint64_t lmk_getReference(void *p) { return (uintptr_t)p; }
void *lmk_checkValidPointer(uint64_t p) {
  return lmk_getRawOf((void *)(uintptr_t)p);
}
int lmk_ptr_size(void *p) {
  lmk_Chunk *c = lmk_alloc_resolve_chunk(p);
  if (!c)
    return 0;
  size_t n = c->$size - ((uintptr_t)p - (uintptr_t)lmk_chunk_data(c));
  return n > INT_MAX ? INT_MAX : (int)n;
}
void *lmk_ptr_getValueAtOffset(void *p, int i, int n, uint8_t unchecked) {
  (void)unchecked;
  if (i < 0 || n < 0 || !lm_valid(p, (size_t)i + n))
    lm_fail("Invalid pointer offset");
  return (uint8_t *)p + i;
}
void lmk_ptr_setValueAtOffset(void *p, int i, int n, void *v,
                              uint8_t unchecked) {
  if (n < 0 || !lm_writable(p, 1))
    lm_fail("Invalid pointer write");
  if (!lm_valid(v, n))
    lm_fail("Invalid source pointer");
  memmove(lmk_ptr_getValueAtOffset(p, i, n, unchecked), v, n);
}
uint8_t lmk_ptr_getByteAt(void *p, int i) {
  return *(uint8_t *)lmk_ptr_getValueAtOffset(p, i, 1, 0);
}
void lmk_ptr_setByteAt(void *p, int i, uint8_t v) {
  if (!lm_writable(p, 1))
    lm_fail("Invalid pointer write");
  *(uint8_t *)lmk_ptr_getValueAtOffset(p, i, 1, 0) = v;
}

// Reverse UTF-8 code points while preserving byte order within a code point.
lmk_String lm_reverse(const lmk_String *s) {
  lmk_String out = buffer(s->length);
  size_t end = s->length;
  while (end) {
    size_t start = end - 1;
    while (start && (s->data[start] & 0xc0) == 0x80)
      start--;
    memcpy(out.data + s->length - end, s->data + start, end - start);
    end = start;
  }
  return out;
}

// Bound synchronous entropy requests to keep large transfers off the loop.
// Never substitute a predictable generator when the OS reports failure.
lmk_Array lm_random_bytes(int64_t count) {
  if (count < 0 || count > 1048576) {
    lm_raise(lm_text("Invalid random byte count", 25), (lmk_String){0},
             lm_text("EINVAL", 6));
    return (lmk_Array){0};
  }
  lmk_Array out = lm_array(NULL, (size_t)count, 1);
  if (count && uv_random(NULL, NULL, out.data, out.length, 0, NULL)) {
    lm_raise(lm_text("OS randomness unavailable", 25), (lmk_String){0},
             lm_text("ERANDOM", 7));
    return (lmk_Array){0};
  }
  return out;
}

lmk_String lm_string_bytes(lmk_Array data) {
  if (data.length && (data.width != 1 || !data.data))
    lm_fail("Expected UTF-8 bytes");
  return lm_text(data.data, data.length);
}

/* All byte spans are half-open. Check before pointer arithmetic, including
 * when a caller supplies a zero-initialized empty array. */
static void check_bytes(lmk_Array data, int64_t start, int64_t end) {
  if (start < 0 || start > end || (uint64_t)end > data.length ||
      (end && (data.width != 1 || !data.data)))
    lm_fail("Byte range out of bounds");
}

/* Look for a short delimiter. Bound the first-byte search so the following
 * comparison can never cross end, even on a partial match at a refill. */
int64_t lm_bytes_find(lmk_Array data, int64_t start, int64_t end, lmk_String pattern) {
  check_bytes(data, start, end);
  if (!pattern.length) return start;
  if (pattern.length > (size_t)(end - start)) return -1;
  const uint8_t *base = data.data, *p = base + start;
  const uint8_t *last = base + end - pattern.length;
  while (p <= last) {
    p = memchr(p, pattern.data[0], (size_t)(last - p) + 1);
    if (!p) break;
    if (!memcmp(p, pattern.data, pattern.length)) return p - base;
    p++;
  }
  return -1;
}

/* ASCII-only folding leaves punctuation and non-ASCII bytes unchanged. */
static uint8_t ascii_lower(uint8_t c) {
  return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

bool lm_bytes_equal_ascii(lmk_Array data, int64_t start, int64_t end, lmk_String token) {
  check_bytes(data, start, end);
  if ((size_t)(end - start) != token.length) return false;
  const uint8_t *base = data.data;
  for (size_t i = 0; i < token.length; i++)
    if (ascii_lower(base[start + i]) != ascii_lower(token.data[i])) return false;
  return true;
}

/* Fill an existing transport buffer without a per-byte language loop. */
int64_t lm_bytes_store(lmk_Array data, int64_t start, lmk_String text) {
  check_bytes(data, start, start);
  if (text.length > data.length - (size_t)start ||
      (text.length && (data.width != 1 || !data.data)))
    lm_fail("Byte range out of bounds");
  if (text.length)
    memmove((uint8_t *)data.data + start, text.data, text.length);
  return (int64_t)text.length;
}

/* Moving an unread suffix to the front can overlap the original bytes. */
void lm_bytes_compact(lmk_Array data, int64_t start, int64_t end) {
  check_bytes(data, start, end);
  if (start && start < end)
    memmove(data.data, (uint8_t *)data.data + start, (size_t)(end - start));
}

lmk_String lm_bytes_range(lmk_Array data, int64_t start, int64_t end) {
  check_bytes(data, start, end);
  if (start == end) return (lmk_String){0};
  return lm_text((const char *)data.data + start, (size_t)(end - start));
}

lmk_String lm_text_range(lmk_String data, int64_t start, int64_t end) {
  if (start < 0 || start > end || (uint64_t)end > data.length)
    lm_fail("String range out of bounds");
  if (start == end) return (lmk_String){0};
  return lm_text((const char *)data.data + start, (size_t)(end - start));
}

/* Convert synchronous libuv failures into recoverable Landmark errors. */
void lm_uv_error(int status) {
  if (status >= 0) return;
  const char *code = uv_err_name(status), *message = uv_strerror(status);
  lm_raise(lm_text(message, strlen(message)), (lmk_String){0},
           lm_text(code, strlen(code)));
}

int64_t lm_unix_ms(void) {
  uv_timeval64_t time;
  int status = uv_gettimeofday(&time);
  if (status < 0) {
    lm_uv_error(status);
    return 0;
  }
  int64_t result;
  if (__builtin_mul_overflow(time.tv_sec, 1000, &result) ||
      __builtin_add_overflow(result, time.tv_usec / 1000, &result)) {
    lm_uv_error(UV_ERANGE);
    return 0;
  }
  return result;
}

/* All event loops share the process environment. Guard enumeration and
 * subprocess inheritance against concurrent Landmark setters as well. */
static uv_once_t environmentOnce = UV_ONCE_INIT;
static uv_mutex_t environmentLock;
static void initialize_environment_lock(void) {
  if (uv_mutex_init(&environmentLock)) abort();
}
void lm_environment_lock(void) {
  uv_once(&environmentOnce, initialize_environment_lock);
  uv_mutex_lock(&environmentLock);
}
void lm_environment_unlock(void) { uv_mutex_unlock(&environmentLock); }

/* Validate the entire byte range before passing a C string to libuv. */
static const char *environment_text(lmk_String text, bool name) {
  if ((name && (!text.length || memchr(text.data, '=', text.length))) ||
      (text.length && memchr(text.data, 0, text.length))) {
    lm_uv_error(UV_EINVAL);
    return NULL;
  }
  if (!text.length) return "";
  if (text.capacity <= text.length || text.data[text.length])
    text = lm_text((const char *)text.data, text.length);
  return (const char *)text.data;
}

bool lm_environment_set(lmk_String name, lmk_String value) {
  const char *key = environment_text(name, true);
  if (!key) return false;
  const char *data = environment_text(value, false);
  if (!data) return false;
  lm_environment_lock();
  int status = uv_os_setenv(key, data);
  lm_environment_unlock();
  if (status) lm_uv_error(status);
  return status == 0;
}

bool lm_environment_unset(lmk_String name) {
  const char *key = environment_text(name, true);
  if (!key) return false;
  lm_environment_lock();
  int status = uv_os_unsetenv(key);
  lm_environment_unlock();
  if (!status || status == UV_ENOENT) return true;
  lm_uv_error(status);
  return false;
}

lmk_String lm_environment_lookup(lmk_String name) {
  const char *key = environment_text(name, true);
  if (!key) return (lmk_String){0};
  char small[256];
  size_t size = sizeof small;
  lm_environment_lock();
  int status = uv_os_getenv(key, small, &size);
  lm_environment_unlock();
  if (!status) return lm_text(small, size);
  if (status == UV_ENOBUFS && size) {
    // On ENOBUFS the returned size includes space for the terminator.
    lmk_String result = buffer(size - 1);
    lm_environment_lock();
    status = uv_os_getenv(key, (char *)result.data, &size);
    lm_environment_unlock();
    if (!status) {
      result.length = size;
      return result;
    }
  }
  lm_uv_error(status);
  return (lmk_String){0};
}
