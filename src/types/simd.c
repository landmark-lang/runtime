#include <lmk/values.h>
#include <string.h>

/* Use only instructions guaranteed by the compilation target. Never assume
 * that a user's CPU supports extensions available on the build machine. */
#if !defined(LMK_NO_SIMD) && (defined(__GNUC__) || defined(__clang__))
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define LM_NEON 1
#elif defined(__SSE2__)
#include <emmintrin.h>
#define LM_SSE2 1
#endif
#endif

#if defined(LM_NEON) || defined(LM_SSE2)
#define LM_PACKED 1
#else
#define LM_PACKED 0
#endif

bool lm_simd_enabled(void) { return LM_PACKED; }

/* Check the entire transfer before touching storage. The width comes from
 * the typed binding, never from the caller's array descriptor. */
static uint8_t *block(lmk_Array a, int64_t offset, size_t width) {
  if (!a.data || a.width != width || offset < 0 ||
      (uint64_t)offset > a.length || a.length > SIZE_MAX / width ||
      a.length - (size_t)offset < 16 / width)
    lm_fail("SIMD array range out of bounds");
  return (uint8_t *)a.data + (size_t)offset * width;
}

/* memcpy preserves floating-point bits and lane order on unaligned input.
 * It also avoids accessing a scalar array through an incompatible vector type.
 */
#define LM_TRANSFERS(prefix, type, count)                                      \
  _Static_assert(count * sizeof(type) == sizeof(lm_V128), "SIMD width");       \
  lm_V128 prefix##_load(lmk_Array a, int64_t offset) {                         \
    lm_V128 bits;                                                              \
    memcpy(&bits, block(a, offset, sizeof(type)), sizeof bits);                \
    return bits;                                                               \
  }                                                                            \
  void prefix##_store(lm_V128 bits, lmk_Array a, int64_t offset) {             \
    memcpy(block(a, offset, sizeof(type)), &bits, sizeof bits);                \
  }                                                                            \
  type prefix##_lane(lm_V128 bits, int64_t index) {                            \
    if (index < 0 || index >= count)                                           \
      lm_fail("SIMD lane out of bounds");                                      \
    type lanes[count];                                                         \
    memcpy(lanes, &bits, sizeof bits);                                         \
    return lanes[index];                                                       \
  }                                                                            \
  lm_V128 prefix##_splat(type value) {                                         \
    type lanes[count];                                                         \
    for (size_t i = 0; i < count; ++i)                                         \
      lanes[i] = value;                                                        \
    lm_V128 bits;                                                              \
    memcpy(&bits, lanes, sizeof bits);                                         \
    return bits;                                                               \
  }

LM_TRANSFERS(lm_u8x16, uint8_t, 16)
LM_TRANSFERS(lm_i32x4, int32_t, 4)
LM_TRANSFERS(lm_f32x4, float, 4)
LM_TRANSFERS(lm_f64x2, double, 2)

/* GCC and Clang vector comparisons produce all-one or all-zero lanes.
 * The scalar path explicitly constructs the same mask, including for NaNs. */
#if LM_PACKED
#define LM_BINARY(name, type, op, comparison)                                  \
  lm_V128 name(lm_V128 a, lm_V128 b) {                                         \
    typedef type vector __attribute__((vector_size(16)));                      \
    vector x, y;                                                               \
    memcpy(&x, &a, sizeof x);                                                  \
    memcpy(&y, &b, sizeof y);                                                  \
    __typeof__(x op y) z = x op y;                                             \
    lm_V128 result;                                                            \
    memcpy(&result, &z, sizeof result);                                        \
    return result;                                                             \
  }
#else
#define LM_BINARY(name, type, op, comparison)                                  \
  lm_V128 name(lm_V128 a, lm_V128 b) {                                         \
    type x[16 / sizeof(type)], y[16 / sizeof(type)];                           \
    memcpy(x, &a, sizeof x);                                                   \
    memcpy(y, &b, sizeof y);                                                   \
    lm_V128 result;                                                            \
    for (size_t i = 0; i < 16 / sizeof(type); ++i) {                           \
      uint8_t *lane = (uint8_t *)&result + i * sizeof(type);                   \
      if (comparison)                                                          \
        memset(lane, (x[i] op y[i]) != 0 ? 255 : 0, sizeof(type));             \
      else {                                                                   \
        type value = (type)(x[i] op y[i]);                                     \
        memcpy(lane, &value, sizeof value);                                    \
      }                                                                        \
    }                                                                          \
    return result;                                                             \
  }
#endif

/* Signed integer arithmetic wraps through unsigned lanes. Signed comparisons
 * and widening sums interpret those same bits as two's-complement values. */
#define LM_OPERATIONS(prefix, arithmetic, ordered)                             \
  LM_BINARY(prefix##_add, arithmetic, +, false)                                \
  LM_BINARY(prefix##_sub, arithmetic, -, false)                                \
  LM_BINARY(prefix##_mul, arithmetic, *, false)                                \
  LM_BINARY(prefix##_eq, ordered, ==, true)                                    \
  LM_BINARY(prefix##_lt, ordered, <, true)

LM_OPERATIONS(lm_u8x16, uint8_t, uint8_t)
LM_OPERATIONS(lm_i32x4, uint32_t, int32_t)
LM_OPERATIONS(lm_f32x4, float, float)
LM_OPERATIONS(lm_f64x2, double, double)

/* Widen before summing integers. Keep the floating-point reduction tree
 * independent of the host's choice of horizontal-add instructions. */
int64_t lm_u8x16_sum(lm_V128 bits) {
  uint8_t values[16];
  memcpy(values, &bits, sizeof values);
  int64_t result = 0;
  for (size_t i = 0; i < 16; ++i)
    result += values[i];
  return result;
}

int64_t lm_i32x4_sum(lm_V128 bits) {
  int32_t values[4];
  memcpy(values, &bits, sizeof values);
  return (int64_t)values[0] + values[1] + values[2] + values[3];
}

float lm_f32x4_sum(lm_V128 bits) {
  float values[4];
  memcpy(values, &bits, sizeof values);
  return (values[0] + values[1]) + (values[2] + values[3]);
}

double lm_f64x2_sum(lm_V128 bits) {
  double values[2];
  memcpy(values, &bits, sizeof values);
  return values[0] + values[1];
}

/* A canonical comparison mask has identical bytes throughout each lane.
 * Reading the first byte works on both little- and big-endian targets. */
int64_t lm_simd_bitmask(lm_V128 mask, int64_t lanes) {
  if (lanes != 16 && lanes != 4 && lanes != 2)
    lm_fail("Invalid SIMD mask width");
  uint8_t bytes[16];
  memcpy(bytes, &mask, sizeof bytes);
  int64_t result = 0;
  for (int i = 0; i < lanes; ++i)
    result |= (int64_t)(bytes[i * (16 / lanes)] >> 7) << i;
  return result;
}

/* A high bit marks the end of the ASCII run. Reduce four vectors together
 * on long runs, then narrow the search to one block and finally one byte.
 * The scalar tail never reads padding or the next byte of a borrowed view. */
static size_t ascii_prefix(const uint8_t *p, size_t length) {
  size_t i = 0;
#if LM_PACKED
  typedef uint8_t bytes16 __attribute__((vector_size(16)));
  for (size_t stride = 64; stride >= 16; stride /= 4) {
    while (length - i >= stride) {
      bytes16 high;
      memcpy(&high, p + i, 16);
      for (size_t j = 16; j < stride; j += 16) {
        bytes16 next;
        memcpy(&next, p + i + j, 16);
        high |= next;
      }
#if defined(LM_NEON)
      if (vmaxvq_u8(high) >= 128)
#else
      if (_mm_movemask_epi8((__m128i)high))
#endif
        break;
      i += stride;
    }
  }
#endif
  while (i < length && p[i] < 128)
    ++i;
  return i;
}

static int64_t ascii_range(const uint8_t *data, size_t length, int64_t start,
                           int64_t end) {
  if (start < 0 || end < start || (uint64_t)end > length ||
      (start != end && !data))
    lm_fail("Invalid ASCII scan range");
  return start == end ? 0 : (int64_t)ascii_prefix(data + start, end - start);
}

int64_t lm_ascii_text(lmk_String text, int64_t start, int64_t end) {
  return ascii_range(text.data, text.length, start, end);
}

int64_t lm_ascii_bytes(lmk_Array bytes, int64_t start, int64_t end) {
  if (bytes.length && bytes.width != 1)
    lm_fail("Expected byte array");
  return ascii_range(bytes.data, bytes.length, start, end);
}
