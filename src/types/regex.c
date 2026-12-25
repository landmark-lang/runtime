#include <lmk/values.h>
#include <regex.h>
#include <string.h>
struct lm_Regex {
  regex_t pattern;
};
static char *terminated(lmk_String s) {
  if (s.length == SIZE_MAX ||
      (s.length && (!s.data || memchr(s.data, 0, s.length))))
    return NULL;
  char *p = lmk_libc_malloc(s.length + 1);
  if (s.length)
    memcpy(p, s.data, s.length);
  return p;
}
lm_Regex *lm_regex_compile(lmk_String s) {
  char *text = terminated(s);
  if (!text)
    return NULL;
  lm_Regex *r = lmk_libc_malloc(sizeof *r);
  int status = regcomp(&r->pattern, text, REG_EXTENDED | REG_NOSUB);
  free(text);
  if (status) {
    free(r);
    return NULL;
  }
  return r;
}
void lm_regex_free(lm_Regex *re) {
  if (re) {
    regfree(&re->pattern);
    free(re);
  }
}
int lm_regex_test(const lm_Regex *re, lmk_String s) {
  if (!re)
    return -1;
  char *text = terminated(s);
  if (!text)
    return -1;
  int status = regexec(&re->pattern, text, 0, NULL, 0);
  free(text);
  return status == REG_NOMATCH ? 0 : status ? -1 : 1;
}
bool lm_pattern_valid(lmk_String pattern) {
  lm_Regex *re = lm_regex_compile(pattern);
  if (!re)
    return false;
  lm_regex_free(re);
  return true;
}
bool lm_matches(lmk_String pattern, lmk_String input) {
  lm_Regex *re = lm_regex_compile(pattern);
  int result = lm_regex_test(re, input);
  lm_regex_free(re);
  if (result < 0)
    lm_fail("Invalid regular expression or input");
  return result != 0;
}
