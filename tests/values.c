#include <assert.h>
#include <lmk/values.h>
#include <string.h>

void lmk_main(lmk_Environment *env) {
  assert(env && env->argc && env->argv[env->argc] == NULL);
  assert(((uintptr_t)env->thread->runtime % _Alignof(lmk_Runtime)) == 0);
  // An incomplete delimiter must never match outside the requested span.
  char raw[] = "HoSt\r\n\r\nnext";
  lmk_Array bytes = {.data = raw, .length = sizeof raw - 1, .width = 1};
  lmk_String marker = lm_text("\r\n\r\n", 4);
  assert(lm_bytes_find(bytes, 0, 7, marker) == -1);
  assert(lm_bytes_find(bytes, 2, 8, marker) == 4);
  assert(lm_bytes_find(bytes, 5, 12, marker) == -1);
  assert(lm_bytes_equal_ascii(bytes, 0, 4, lm_text("host", 4)));
  assert(!lm_bytes_equal_ascii(bytes, 0, 4, lm_text("post", 4)));
  lm_bytes_compact(bytes, 4, 12);
  assert(!memcmp(raw, "\r\n\r\nnext", 8));
  assert(!lm_valid(NULL, 1));
  assert(lmk_table_typeOf(NULL).id == lmk_TypeUnsafeAny);
  lmk_table_init(72);
  lmk_table_set(71, lmk_table_initType("int", 3, 71, sizeof(int)));
  int x = 7;
  assert(!lm_valid(&x, sizeof x));
  int *ptr = lm_box(&x, sizeof x, 71);
  assert(lm_valid(ptr, sizeof x) && !lm_valid(ptr, sizeof x + 1));
  assert(lmk_table_typeOf(ptr).id == 71);
  assert(lm_recover(ptr, 71) == ptr && !lm_recover(ptr, 72));
  assert(lm_valid((char *)ptr + 1, sizeof x - 1));
  assert(!lm_valid((char *)ptr + 1, sizeof x));
  lm_lock(ptr);
  lm_unlock(ptr);
  lmk_Lifetime *local = lmk_lifetime_new(env->thread);
  int *other = lm_move(ptr, local);
  assert(!lm_valid(ptr, sizeof x) && *other == 7);
  lm_delete(other);
  assert(!lm_valid(other, sizeof x));
  lmk_lifetime_dealloc(local);
  lm_Regex *re = lm_regex_compile(lm_text("^[a-z]+$", 8));
  assert(re);
  assert(lm_regex_test(re, lm_text("ok", 2)) == 1);
  assert(lm_regex_test(re, lm_text("123", 3)) == 0);
  assert(lm_regex_test(re, lm_text("a\0b", 3)) < 0);
  lm_regex_free(re);
  assert(!lm_pattern_valid(lm_text("[", 1)));
  lmk_String s = lm_text("", 0);
  lm_append_code(&s, 0x1f5fa);
  assert(s.length == 4 && !memcmp(s.data, "🗺", 4));
}
