/* OpenSSL 3 adapter for std:net/tls. Only memory BIOs cross this boundary.
 * No socket descriptor, callback into Landmark or blocking network operation
 * is involved. Each entry finishes on the calling event-loop thread. */
#include <lmk/values.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <string.h>

#if OPENSSL_VERSION_NUMBER < 0x30000000L || defined(LIBRESSL_VERSION_NUMBER)
#error "Landmark TLS requires OpenSSL 3 or later"
#endif

typedef struct {
    SSL_CTX *ctx;
    bool server;
    lmk_String protocols;
} Profile;

typedef struct {
    SSL *ssl;
} Session;

static lmk_String text(const char *s) { return lm_text(s, strlen(s)); }

/* Copy the provider's reason before yielding. All tasks on the loop share
 * one OpenSSL thread-local error queue, so each operation starts clean. */
static void failure(const char *code, const char *message) {
    const char *reason = ERR_reason_error_string(ERR_peek_last_error());
    lm_raise(text(reason ? reason : message), (lmk_String){0}, text(code));
    ERR_clear_error();
}

static void release_profile(void *ptr) {
    Profile *profile = ptr;
    SSL_CTX_free(profile->ctx);
    profile->ctx = NULL;
}

void lm_tls_close(void *ptr) {
    Session *session = ptr;
    if (session && session->ssl) {
        SSL_free(session->ssl);
        session->ssl = NULL;
    }
}

static SSL *live(void *ptr) {
    ERR_clear_error();
    Session *session = ptr;
    if (session && session->ssl)
        return session->ssl;
    failure("EBADF", "Closed TLS connection");
    return NULL;
}

/* File loading must never prompt for passwords on the scheduler thread. */
static int no_password(char *buf, int size, int writing, void *user) {
    (void)buf;
    (void)size;
    (void)writing;
    (void)user;
    return 0;
}

/* The session holds the profile arena, including the length-prefixed
 * protocol list. Server preference wins. Never accept a non-overlap fallback. */
static int choose_protocol(SSL *ssl, const unsigned char **out, unsigned char *length,
                           const unsigned char *offered, unsigned int size, void *arg) {
    (void)ssl;
    Profile *profile = arg;
    unsigned char *selected = NULL;
    if (SSL_select_next_proto(&selected, length, profile->protocols.data, (unsigned)profile->protocols.length,
                              offered, size) != OPENSSL_NPN_NEGOTIATED)
        return SSL_TLSEXT_ERR_ALERT_FATAL;
    *out = selected;
    return SSL_TLSEXT_ERR_OK;
}

/* File names and reference identities are C strings. Never let a NUL
 * truncate the identity that the Landmark caller asked us to verify. */
static const char *c_string(lmk_String value) {
    if (!value.length)
        return "";
    if (memchr(value.data, 0, value.length))
        return NULL;
    return (const char *)lm_text((const char *)value.data, value.length).data;
}

void *lm_tls_profile(bool server, int64_t version, lmk_String trust, lmk_String chain, lmk_String key,
                     lmk_String protocols) {
    ERR_clear_error();
    const char *ca = c_string(trust), *cert = c_string(chain), *secret = c_string(key);
    if (!ca || !cert || !secret || (version != 0 && version != 12 && version != 13) ||
        protocols.length > 65533 || (server && !chain.length) || (!!chain.length != !!key.length)) {
        failure("TLS_CONFIG", "Invalid TLS configuration");
        return NULL;
    }
    Profile *profile = lm_new_block(sizeof(*profile));
    SSL_CTX *ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
    *profile = (Profile){.ctx = ctx, .server = server};
    if (!ctx)
        goto invalid;
    /* Preserve stricter site policy and reject weak certificate keys even
     * when the local OpenSSL build defaults to security level 0 or 1. */
    if (SSL_CTX_get_security_level(ctx) < 2)
        SSL_CTX_set_security_level(ctx, 2);
    SSL_CTX_set_default_passwd_cb(ctx, no_password);
    SSL_CTX_set_options(ctx, SSL_OP_NO_COMPRESSION | SSL_OP_NO_RENEGOTIATION);
    if (!SSL_CTX_set_min_proto_version(ctx, version == 13 ? TLS1_3_VERSION : TLS1_2_VERSION) ||
        !SSL_CTX_set_max_proto_version(ctx, version == 12 ? TLS1_2_VERSION : TLS1_3_VERSION) ||
        !SSL_CTX_set_cipher_list(ctx, "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
                                      "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
                                      "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305"))
        goto invalid;
    if (chain.length && (SSL_CTX_use_certificate_chain_file(ctx, cert) != 1 ||
                         SSL_CTX_use_PrivateKey_file(ctx, secret, SSL_FILETYPE_PEM) != 1 ||
                         SSL_CTX_check_private_key(ctx) != 1))
        goto invalid;
    if (!server || trust.length) {
        if (!(trust.length ? SSL_CTX_load_verify_file(ctx, ca) : SSL_CTX_set_default_verify_paths(ctx)))
            goto invalid;
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | (server ? SSL_VERIFY_FAIL_IF_NO_PEER_CERT : 0), NULL);
    }
    if (protocols.length) {
        /* OpenSSL validates the wire encoding and returns zero on success. */
        if (SSL_CTX_set_alpn_protos(ctx, protocols.data, (unsigned)protocols.length) != 0)
            goto invalid;
        if (server) {
            profile->protocols = lm_text((const char *)protocols.data, protocols.length);
            SSL_CTX_set_alpn_select_cb(ctx, choose_protocol, profile);
        }
    }
    lmk_alloc_getChunk(profile)->deallocator = release_profile;
    return profile;
invalid:
    failure("TLS_CONFIG", "Could not initialize TLS context");
    release_profile(profile);
    return NULL;
}

/* Each SSL owns its input and output queues. IP literals are checked
 * against IP subjectAltNames and never sent as DNS server names. */
void *lm_tls_session(void *ptr, lmk_String name, bool numeric) {
    ERR_clear_error();
    Profile *profile = ptr;
    const char *host = c_string(name);
    if (!profile || !profile->ctx || !host || profile->server != (name.length == 0)) {
        failure("TLS_CONFIG", "Wrong TLS role or missing reference name");
        return NULL;
    }
    SSL *ssl = SSL_new(profile->ctx);
    if (!ssl)
        goto invalid;
    BIO *input = BIO_new(BIO_s_mem()), *output = BIO_new(BIO_s_mem());
    if (!input || !output) {
        BIO_free(input);
        BIO_free(output);
        goto invalid;
    }
    BIO_set_mem_eof_return(input, -1);
    SSL_set_bio(ssl, input, output);
    if (profile->server) {
        SSL_set_accept_state(ssl);
    } else {
        SSL_set_connect_state(ssl);
        SSL_set_hostflags(ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS | X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
        if (numeric) {
            if (!X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host))
                goto invalid;
        } else if (!SSL_set1_host(ssl, host) || !SSL_set_tlsext_host_name(ssl, host))
            goto invalid;
    }
    Session *session = lm_new_block(sizeof(*session));
    session->ssl = ssl;
    lm_region_hold(lm_destination(), profile);
    lmk_alloc_getChunk(session)->deallocator = lm_tls_close;
    return session;
invalid:
    failure("TLS_CONFIG", "Could not initialize TLS session");
    SSL_free(ssl);
    return NULL;
}

/* Must run immediately after SSL I/O, without any intervening provider call.
 * Memory BIOs cannot block on write. A read retry needs more TCP input.
 * No legacy renegotiation or asynchronous certificate callbacks are enabled. */
static void check_io(SSL *ssl, int result, bool reading, bool wants_input) {
    int error = SSL_get_error(ssl, result);
    if ((wants_input && error == SSL_ERROR_WANT_READ) || (reading && error == SSL_ERROR_ZERO_RETURN))
        return;
    long verify = SSL_get_verify_result(ssl);
    if (verify != X509_V_OK) {
        ERR_clear_error();
        failure("TLS_VERIFY", X509_verify_cert_error_string(verify));
    } else {
        failure("TLS_PROTOCOL", "TLS operation failed");
    }
}

bool lm_tls_handshake(void *ptr) {
    SSL *ssl = live(ptr);
    if (!ssl)
        return false;
    int rc = SSL_do_handshake(ssl);
    if (rc != 1)
        check_io(ssl, rc, false, true);
    return rc == 1;
}

void lm_tls_feed(void *ptr, lmk_String input) {
    SSL *ssl = live(ptr);
    if (!ssl)
        return;
    size_t n = 0;
    if (!BIO_write_ex(SSL_get_rbio(ssl), input.data, input.length, &n) || n != input.length)
        failure("TLS_PROTOCOL", "Cannot buffer TLS records");
}

lmk_String lm_tls_drain(void *ptr) {
    SSL *ssl = live(ptr);
    if (!ssl)
        return (lmk_String){0};
    BIO *out = SSL_get_wbio(ssl);
    char *bytes = NULL;
    long n = BIO_get_mem_data(out, &bytes);
    if (n <= 0)
        return (lmk_String){0};
    lmk_String result = lm_text(bytes, (size_t)n);
    if (BIO_reset(out) != 1)
        failure("TLS_PROTOCOL", "Cannot drain TLS records");
    return result;
}

/* Publish at most one plaintext fragment. Landmark distinguishes a read
 * retry from an authenticated end of stream through lm_tls_eof. */
lmk_String lm_tls_read(void *ptr, int64_t capacity) {
    SSL *ssl = live(ptr);
    if (!ssl)
        return (lmk_String){0};
    if (capacity < 1) {
        lm_uv_error(UV_EINVAL);
        return (lmk_String){0};
    }
    unsigned char bytes[16384];
    size_t n = 0;
    int rc = SSL_read_ex(ssl, bytes, capacity > 16384 ? sizeof bytes : (size_t)capacity, &n);
    if (rc != 1) {
        check_io(ssl, rc, true, true);
        return (lmk_String){0};
    }
    return lm_text((const char *)bytes, n);
}

bool lm_tls_eof(void *ptr) {
    SSL *ssl = live(ptr);
    return ssl && (SSL_get_shutdown(ssl) & SSL_RECEIVED_SHUTDOWN);
}

/* Limit outstanding ciphertext to one application fragment per write. */
int64_t lm_tls_write(void *ptr, lmk_String data, int64_t offset) {
    SSL *ssl = live(ptr);
    if (!ssl)
        return 0;
    if (offset < 0 || (uint64_t)offset >= data.length) {
        lm_uv_error(UV_EINVAL);
        return 0;
    }
    size_t length = data.length - (size_t)offset, n = 0;
    int rc = SSL_write_ex(ssl, data.data + offset, length > 16384 ? 16384 : length, &n);
    if (rc != 1)
        check_io(ssl, rc, false, false);
    return (int64_t)n;
}

void lm_tls_shutdown(void *ptr) {
    SSL *ssl = live(ptr);
    if (!ssl || (SSL_get_shutdown(ssl) & SSL_SENT_SHUTDOWN))
        return;
    int rc = SSL_shutdown(ssl);
    /* Zero means our alert was sent. The reader can await the peer's alert. */
    if (rc < 0)
        check_io(ssl, rc, false, false);
}

lmk_String lm_tls_version(void *ptr) {
    SSL *ssl = live(ptr);
    return ssl ? text(SSL_get_version(ssl)) : (lmk_String){0};
}

lmk_String lm_tls_cipher(void *ptr) {
    SSL *ssl = live(ptr);
    return ssl ? text(SSL_get_cipher_name(ssl)) : (lmk_String){0};
}

lmk_String lm_tls_protocol(void *ptr) {
    SSL *ssl = live(ptr);
    if (!ssl)
        return (lmk_String){0};
    const unsigned char *value = NULL;
    unsigned int length = 0;
    SSL_get0_alpn_selected(ssl, &value, &length);
    return lm_text((const char *)value, length);
}
