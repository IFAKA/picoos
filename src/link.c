#include <stdlib.h>
#include <string.h>

#include "link.h"
#include "mbedtls/ssl.h"
#include "os.h"
#include "psa/crypto.h"

#define HANDSHAKE_MS 15000

static struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    int secure, wait;
    const struct root *roots;
    int n;
} ln;

size_t link_ram(void)
{
    return sizeof ln;
}

/* where the library gets every random number from */
psa_status_t mbedtls_psa_external_get_random(mbedtls_psa_external_random_context_t *ctx, uint8_t *out, size_t size, size_t *n)
{
    (void)ctx;
    *n = size;
    return plat_random(out, size) == PLAT_OK ? PSA_SUCCESS : PSA_ERROR_INSUFFICIENT_ENTROPY;
}

static int bio_send(void *ctx, const unsigned char *p, size_t n)
{
    (void)ctx;
    return plat_tcp_send(p, n) == PLAT_OK ? (int)n : -1;
}

static int bio_recv(void *ctx, unsigned char *p, size_t n)
{
    (void)ctx;
    long got = plat_tcp_recv(p, n, ln.wait);
    return got > 0 ? (int)got : got ? -1 : MBEDTLS_ERR_SSL_WANT_READ;
}

/* The roots that could have signed child: they stay in flash, only these few are opened. mbedTLS frees them. */
static int signer(void *ctx, const mbedtls_x509_crt *child, mbedtls_x509_crt **out)
{
    (void)ctx;
    *out = NULL;
    for (int i = 0; i < ln.n; i++) {
        mbedtls_x509_crt *c = calloc(1, sizeof *c);
        if (!c)
            return MBEDTLS_ERR_X509_ALLOC_FAILED;
        mbedtls_x509_crt_init(c);
        if (!mbedtls_x509_crt_parse_der_nocopy(c, ln.roots[i].der, ln.roots[i].len) &&
            c->subject_raw.len == child->issuer_raw.len &&
            !memcmp(c->subject_raw.p, child->issuer_raw.p, c->subject_raw.len)) {
            c->next = *out; /* two roots may share a name */
            *out = c;
            continue;
        }
        mbedtls_x509_crt_free(c);
        free(c);
    }
    return 0;
}

void link_close(void)
{
    if (ln.secure) {
        mbedtls_ssl_free(&ln.ssl);
        mbedtls_ssl_config_free(&ln.conf);
        ln.secure = 0;
    }
    plat_tcp_close();
}

int link_open(const char *host, int port, int secure, const struct root *roots, int n)
{
    link_close();
    int r = plat_tcp_open(host, port);
    return r != PLAT_OK || !secure ? r : link_secure(host, roots, n);
}

int link_secure(const char *host, const struct root *roots, int n)
{
    mbedtls_ssl_init(&ln.ssl);
    mbedtls_ssl_config_init(&ln.conf);
    ln.secure = 1;
    ln.wait = HANDSHAKE_MS;
    ln.roots = roots;
    ln.n = n;
    int r = psa_crypto_init() || mbedtls_ssl_config_defaults(&ln.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    // what is offered is all that is taken: the library's own list also holds RSA-PSS, which it takes without offering it
    static const uint16_t signs[] = {0x0603, 0x0601, 0x0503, 0x0501, 0x0403, 0x0401, 0};
    mbedtls_ssl_conf_sig_algs(&ln.conf, signs);
    mbedtls_ssl_conf_authmode(&ln.conf, roots ? MBEDTLS_SSL_VERIFY_REQUIRED : MBEDTLS_SSL_VERIFY_NONE);
    if (roots)
        mbedtls_ssl_conf_ca_cb(&ln.conf, signer, NULL);
    if (r || mbedtls_ssl_setup(&ln.ssl, &ln.conf) || mbedtls_ssl_set_hostname(&ln.ssl, host)) {
        link_close();
        return PLAT_EIO;
    }
    mbedtls_ssl_set_bio(&ln.ssl, NULL, bio_send, bio_recv, NULL);
    if (mbedtls_ssl_handshake(&ln.ssl)) {
        link_close();
        return PLAT_EIO;
    }
    return PLAT_OK;
}

int link_send(const void *p, size_t n)
{
    if (!ln.secure)
        return plat_tcp_send(p, n);
    while (n) {
        int w = mbedtls_ssl_write(&ln.ssl, p, n);
        if (w <= 0)
            return PLAT_EIO;
        p = (const unsigned char *)p + w;
        n -= (size_t)w;
    }
    return PLAT_OK;
}

long link_recv(void *p, size_t n, int ms)
{
    if (!ln.secure)
        return plat_tcp_recv(p, n, ms);
    ln.wait = ms;
    int got = mbedtls_ssl_read(&ln.ssl, p, n);
    return got > 0 ? got : got == MBEDTLS_ERR_SSL_WANT_READ ? 0 : -1;
}
