/* Model repeated writes to a few active object fields among unrelated
 * live arenas. Also measure a sequential scan and a cold randomized pass. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <lmk/values.h>
#include <assert.h>
#include <stdio.h>

void lmk_main(lmk_Environment *env) {
    (void)env;
    enum { arenas = 256, fields = 64, count = arenas * fields, iterations = 1000000 };
    static lmk_Lifetime *owner[arenas];
    static char *values[count];
    for (unsigned i = 0; i < arenas; ++i) {
        owner[i] = lm_region_new();
        for (unsigned j = 0; j < fields; ++j)
            values[i * fields + j] = lmk_chunk_alloc(owner[i], 32, 0);
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        uint64_t start = uv_hrtime();
        for (unsigned i = 0; i < iterations; ++i) {
            unsigned slot = mode == 0 ? (i & 3) * fields + 31 :
                            mode == 1 ? i % count : (i * 7919u) % count;
            lmk_Chunk *c = lmk_alloc_resolve_storage(values[slot] + (i & 31));
            assert(c && c->lifetime == owner[slot / fields]);
        }
        printf("%s_ns=%.2f ", mode == 0 ? "hot" : mode == 1 ? "scan" : "scattered",
               (double)(uv_hrtime() - start) / iterations);
    }
    puts("");
    for (unsigned i = 0; i < arenas; ++i) lm_region_release(owner[i]);
}
