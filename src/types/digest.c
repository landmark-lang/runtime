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

lmk_Array lm_crypto_hmac256(lmk_Array key, lmk_Array data) {
    lmk_Array out = lm_array(NULL, 32, 1);
#ifdef __APPLE__
    CCHmac(kCCHmacAlgSHA256, bytes(key), key.length, bytes(data), data.length, out.data);
#else
    unsigned int length;
    if (key.length > INT_MAX ||
        !HMAC(EVP_sha256(), bytes(key), (int)key.length, bytes(data), data.length,
              out.data, &length) || length != 32) return failure();
#endif
    return out;
}
