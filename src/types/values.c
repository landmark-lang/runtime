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
lmk_String lm_float(double x) {
  char s[64];
  int n = snprintf(s, sizeof s, "%.17g", x);
  if (n < 0 || (size_t)n >= sizeof s)
    lm_fail("Number formatting failed");
  return lm_text(s, n);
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
