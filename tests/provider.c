#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
/* Measure the actual seeded bucket path in isolation. Run as a separate
 * benchmark process so allocator hooks never affect a user's application. */
#include <inttypes.h>
#include <lmk/values.h>
#include <stdio.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#else
#include <openssl/crypto.h>

/* The benchmark is single-threaded. Count requested bytes, including each
 * successful resize, independently of the underlying malloc rounding. */
static size_t calls, requested;
static void *measured_alloc(size_t n, const char *file, int line) {
  (void)file;
  (void)line;
  void *p = malloc(n);
  if (p) {
    ++calls;
    requested += n;
  }
  return p;
}
static void *measured_resize(void *ptr, size_t n, const char *file, int line) {
  (void)file;
  (void)line;
  void *p = realloc(ptr, n);
  if (p) {
    ++calls;
    requested += n;
  }
  return p;
}
static void measured_free(void *p, const char *file, int line) {
  (void)file;
  (void)line;
  free(p);
}
#endif

void lmk_main(lmk_Environment *env) {
  (void)env;
  uint8_t key[32] = {0};
  lmk_Array seed = {key, sizeof(key), 1};
#ifndef __APPLE__
  if (!CRYPTO_set_mem_functions(measured_alloc, measured_resize, measured_free))
    lm_fail("Could not install OpenSSL benchmark hooks");
#endif
  (void)lm_bucket_int(seed, 0);
  int64_t arenas = lm_region_created();
#ifdef __APPLE__
  // CommonCrypto has no matching allocation hooks. Observe live process
  // heap changes. These snapshots cannot count transient allocations.
  malloc_statistics_t before, after;
  malloc_zone_statistics(NULL, &before);
#else
  calls = requested = 0;
#endif
  uint64_t checksum = 0;
  for (int64_t i = 0; i < 16384; i++)
    checksum ^= (uint64_t)lm_bucket_int(seed, i);
#ifdef __APPLE__
  malloc_zone_statistics(NULL, &after);
  printf("CommonCrypto process heap delta %" PRId64 " live bytes, %" PRId64
         " live blocks\n",
         (int64_t)after.size_in_use - (int64_t)before.size_in_use,
         (int64_t)after.blocks_in_use - (int64_t)before.blocks_in_use);
#else
  printf("OpenSSL requested %zu bytes in %zu allocations or resizes\n",
         requested, calls);
#endif
  printf("16384 queries, %" PRId64 " Landmark arenas, checksum %" PRIu64 "\n",
         lm_region_created() - arenas, checksum);
}
