#include <assert.h>
#include <lmk/values.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* End each range at the allocation boundary so ASan can detect an overread,
 * even if the extra bytes would have been ignored by the final mask. */
static void check_ranges(void) {
  assert(lm_ascii_bytes((lmk_Array){0}, 0, 0) == 0);
  for (int64_t n = 1; n <= 145; ++n) {
    uint8_t *bytes = calloc((size_t)n, 1);
    assert(bytes);
    lmk_Array input = {bytes, (size_t)n, 1};
    lmk_String text = {(size_t)n, (size_t)n, bytes};
    for (int64_t first = 0; first <= n; ++first) {
      if (first < n)
        bytes[first] = 128;
      for (int64_t start = 0; start <= n && start < 16; ++start) {
        int64_t expected = (first < start ? n : first) - start;
        assert(lm_ascii_bytes(input, start, n) == expected);
        assert(lm_ascii_text(text, start, n) == expected);
      }
      if (first < n)
        bytes[first] = 0;
    }
    free(bytes);
  }
}

/* Compare every byte pair against scalar arithmetic. Rotate the right
 * operand across lanes to catch cross-lane carries and reversed bit order. */
static void check_bytes(void) {
  uint8_t values[16];
  lmk_Array input = {values, 16, 1};
  for (unsigned x = 0; x < 256; ++x) {
    lm_V128 a = lm_u8x16_splat((uint8_t)x);
    for (unsigned y = 0; y < 256; y += 16) {
      for (unsigned i = 0; i < 16; ++i)
        values[i] = (uint8_t)(y + i);
      lm_V128 b = lm_u8x16_load(input, 0);
      lm_V128 sum = lm_u8x16_add(a, b);
      lm_V128 diff = lm_u8x16_sub(a, b);
      lm_V128 product = lm_u8x16_mul(a, b);
      int64_t lt = lm_simd_bitmask(lm_u8x16_lt(a, b), 16);
      int64_t eq = lm_simd_bitmask(lm_u8x16_eq(a, b), 16);
      for (unsigned i = 0; i < 16; ++i) {
        assert(lm_u8x16_lane(sum, i) == (uint8_t)(x + values[i]));
        assert(lm_u8x16_lane(diff, i) == (uint8_t)(x - values[i]));
        assert(lm_u8x16_lane(product, i) == (uint8_t)(x * values[i]));
        assert(((lt >> i) & 1) == (x < values[i]));
        assert(((eq >> i) & 1) == (x == values[i]));
      }
    }
  }
}

/* Time the same cache-resident input in either build without asserting a
 * hardware-dependent threshold. Include a checksum to keep every scan live. */
static void benchmark(void) {
  static uint8_t data[65536];
  memset(data, 'a', sizeof data);
  lmk_Array input = {data, sizeof data, 1};
  int64_t total = 0;
  uint64_t start = uv_hrtime();
  for (int i = 0; i < 16384; ++i)
    total += lm_ascii_bytes(input, 0, sizeof data);
  double ms = (uv_hrtime() - start) * 1e-6;
  printf("%s ASCII scan, %lld bytes in %.2f ms\n",
         lm_simd_enabled() ? "SIMD" : "scalar", (long long)total, ms);
}

void lmk_main(lmk_Environment *env) {
  if (env->argc == 2 && !strcmp(env->argv[1], "--benchmark")) {
    benchmark();
    return;
  }
  check_ranges();
  check_bytes();
}
