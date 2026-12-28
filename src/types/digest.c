/* Use operating system or OpenSSL providers. This object is optional and
 * independent of the entropy API, which needs only the existing libuv. */
#include <lmk/values.h>
#include <limits.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#else
#include <openssl/evp.h>
#include <openssl/hmac.h>
#endif

static const unsigned char *bytes(lmk_Array data) {
    if (data.length && (data.width != 1 || !data.data))
        lm_fail("Digest input must be a byte array");
    return data.length ? data.data : (const unsigned char *)"";
}

static lmk_Array failure(void) {
    lm_raise(lm_text("Digest provider failure", 23), (lmk_String){0},
             lm_text("ECRYPTO", 7));
    return (lmk_Array){0};
}

lmk_Array lm_crypto_sha256(lmk_Array data) {
    lmk_Array out = lm_array(NULL, 32, 1);
#ifdef __APPLE__
    // CommonCrypto takes a 32-bit update length, even on 64-bit targets.
    const unsigned char *p = bytes(data);
    CC_SHA256_CTX state;
    if (!CC_SHA256_Init(&state)) return failure();
    while (data.length) {
        CC_LONG count = data.length > UINT32_MAX ? UINT32_MAX : (CC_LONG)data.length;
        if (!CC_SHA256_Update(&state, p, count)) return failure();
        data.length -= count;
        p += count;
    }
    if (!CC_SHA256_Final(out.data, &state)) return failure();
#else
    unsigned int length;
    if (!EVP_Digest(bytes(data), data.length, out.data, &length, EVP_sha256(), NULL) ||
        length != 32) return failure();
#endif
    return out;
}

/* Keep the provider and failure path identical for public tags and map
 * buckets. The caller chooses either arena storage or stack scratch. */
static bool authenticate(lmk_Array key, const unsigned char *data, size_t size,
                         unsigned char out[32]) {
#ifdef __APPLE__
    CCHmac(kCCHmacAlgSHA256, bytes(key), key.length, data, size, out);
    return true;
#else
    unsigned int length;
    return key.length <= INT_MAX &&
           HMAC(EVP_sha256(), bytes(key), (int)key.length, data, size, out,
                &length) && length == 32;
#endif
}

lmk_Array lm_crypto_hmac256(lmk_Array key, lmk_Array data) {
    lmk_Array out = lm_array(NULL, 32, 1);
    if (!authenticate(key, bytes(data), data.length, out.data)) return failure();
    return out;
}

/* Match the original map's first seven digest bytes in big-endian
 * order. No buffer is shared across tasks or kept by the table. */
static int64_t bucket(lmk_Array seed, const unsigned char *data, size_t size) {
    unsigned char tag[32];
    if (!authenticate(seed, data, size, tag)) {
        failure();
        return 0;
    }
    int64_t code = 0;
    for (size_t i = 0; i < 7; ++i) code = (code << 8) | tag[i];
    return code;
}

int64_t lm_bucket_bytes(lmk_Array seed, lmk_Array data) {
    return bucket(seed, bytes(data), data.length);
}

int64_t lm_bucket_string(lmk_Array seed, lmk_String key) {
    return bucket(seed, key.length ? key.data : (const unsigned char *)"", key.length);
}

int64_t lm_bucket_int(lmk_Array seed, int64_t key) {
    unsigned char data[8];
    for (size_t i = 0; i < sizeof data; ++i)
        data[i] = (unsigned char)((uint64_t)key >> (i * 8));
    return bucket(seed, data, sizeof data);
}
