/* A small SSH-2 client: one interactive shell. It speaks exactly one of each:
 * curve25519-sha256, ecdsa-sha2-nistp256 host keys, aes128-ctr, hmac-sha2-256
 * (OpenSSH has all four by default). Login with its own key, else a password.
 * A server's key is remembered the first time and checked ever after. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/private/aes.h"
#include "mbedtls/private/ecdsa.h"
#include "mbedtls/private/ecp.h"
#include "mbedtls/private/sha256.h"

#include "os.h"

#define KEY_FILE "/.ssh_key"     /* our private key, 64 hex digits */
#define HOSTS_FILE "/.ssh_hosts" /* "host:port fingerprint" lines */
#define ALGO "ecdsa-sha2-nistp256"
#define RX_DATA 8192             /* most data we let the server put in a packet */
#define RX_MAX (RX_DATA + 1024)
#define TX_MAX 1024
#define WINDOW 16384u
#define SLOW_MS 15000            /* longest wait inside the handshake */

enum {
    MSG_DISCONNECT = 1, MSG_IGNORE = 2, MSG_UNIMPLEMENTED = 3, MSG_DEBUG = 4,
    MSG_SERVICE_REQUEST = 5, MSG_SERVICE_ACCEPT = 6, MSG_EXT_INFO = 7,
    MSG_KEXINIT = 20, MSG_NEWKEYS = 21, MSG_ECDH_INIT = 30, MSG_ECDH_REPLY = 31,
    MSG_AUTH_REQUEST = 50, MSG_AUTH_FAILURE = 51, MSG_AUTH_SUCCESS = 52, MSG_AUTH_BANNER = 53,
    MSG_GLOBAL_REQUEST = 80, MSG_REQUEST_FAILURE = 82,
    MSG_OPEN = 90, MSG_OPEN_OK = 91, MSG_WINDOW = 93, MSG_DATA = 94, MSG_EXT_DATA = 95,
    MSG_EOF = 96, MSG_CLOSE = 97, MSG_REQUEST = 98, MSG_SUCCESS = 99, MSG_FAILURE = 100
};

typedef struct {
    mbedtls_aes_context aes;
    unsigned char counter[16], stream[16], mac[32];
    size_t used;
    uint32_t seq;
    int on;
} side;

static struct {
    side in, out;
    unsigned char rx[RX_MAX], tx[TX_MAX];
    size_t n;              /* bytes of the payload being built in tx + 5 */
    const unsigned char *p, *end; /* reading the payload in rx */
    unsigned char session[32], hostfp[32];
    char server[80], host[80], user[64], secret[128];
    int has_session, strict, port;
    const char *error;
} s;

size_t ssh_ram(void)
{
    return sizeof s;
}

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--)
        *v++ = 0;
}

static int rng(void *ctx, unsigned char *out, size_t n)
{
    (void)ctx;
    return plat_random(out, n) == PLAT_OK ? 0 : -1;
}

static int fail(const char *why)
{
    if (!s.error)
        s.error = why;
    return -1;
}

/* ---- building a payload ---- */

static void begin(int type)
{
    s.n = 5;
    s.tx[s.n++] = (unsigned char)type;
}

static void put(const void *p, size_t n)
{
    if (s.n + n > TX_MAX - 64) {
        fail("line too long");
        return;
    }
    memcpy(s.tx + s.n, p, n);
    s.n += n;
}

static void be32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put_byte(int v)
{
    unsigned char c = (unsigned char)v;
    put(&c, 1);
}

static void put_u32(uint32_t v)
{
    unsigned char b[4];
    be32(b, v);
    put(b, 4);
}

static void put_str(const void *p, size_t n)
{
    put_u32((uint32_t)n);
    put(p, n);
}

static void put_text(const char *t)
{
    put_str(t, strlen(t));
}

/* a positive number, big-endian, the way SSH wants it; returns the bytes written */
static size_t mpint(unsigned char *out, const unsigned char *p, size_t n)
{
    while (n && !*p)
        p++, n--;
    size_t pad = n && (*p & 0x80);
    be32(out, (uint32_t)(n + pad));
    out[4] = 0;
    memcpy(out + 4 + pad, p, n);
    return 4 + pad + n;
}

/* ---- reading a payload ---- */

static uint32_t get_u32(void)
{
    if (s.end - s.p < 4) {
        s.p = s.end;
        return 0;
    }
    uint32_t v = rd32(s.p);
    s.p += 4;
    return v;
}

static const unsigned char *get_str(size_t *n)
{
    size_t len = get_u32();
    if (len > (size_t)(s.end - s.p)) {
        fail("bad message from the server");
        len = 0;
    }
    const unsigned char *at = s.p;
    s.p += len;
    *n = len;
    return at;
}

/* ---- packets ---- */

static void crypt(side *k, unsigned char *p, size_t n)
{
    mbedtls_aes_crypt_ctr(&k->aes, n, &k->used, k->counter, k->stream, p, p);
}

static void hmac(const unsigned char key[32], uint32_t seq, const unsigned char *p, size_t n,
                 unsigned char out[32])
{
    unsigned char pad[64], num[4];
    mbedtls_sha256_context h;
    mbedtls_sha256_init(&h);
    for (int i = 0; i < 64; i++)
        pad[i] = (unsigned char)((i < 32 ? key[i] : 0) ^ 0x36);
    mbedtls_sha256_starts(&h, 0);
    mbedtls_sha256_update(&h, pad, 64);
    be32(num, seq);
    mbedtls_sha256_update(&h, num, 4);
    mbedtls_sha256_update(&h, p, n);
    mbedtls_sha256_finish(&h, out);
    for (int i = 0; i < 64; i++)
        pad[i] ^= 0x36 ^ 0x5c;
    mbedtls_sha256_starts(&h, 0);
    mbedtls_sha256_update(&h, pad, 64);
    mbedtls_sha256_update(&h, out, 32);
    mbedtls_sha256_finish(&h, out);
    mbedtls_sha256_free(&h);
}

static int send_packet(void)
{
    if (s.error)
        return -1;
    size_t block = s.out.on ? 16 : 8;
    size_t pad = block - s.n % block;
    if (pad < 4)
        pad += block;
    if (plat_random(s.tx + s.n, pad) != PLAT_OK)
        return fail("no random numbers");
    size_t total = s.n + pad;
    be32(s.tx, (uint32_t)(total - 4));
    s.tx[4] = (unsigned char)pad;
    if (s.out.on) {
        unsigned char mac[32];
        hmac(s.out.mac, s.out.seq, s.tx, total, mac);
        crypt(&s.out, s.tx, total);
        memcpy(s.tx + total, mac, 32);
        total += 32;
    }
    s.out.seq++;
    int r = plat_tcp_send(s.tx, total);
    wipe(s.tx, total);
    return r == PLAT_OK ? 0 : fail("connection lost");
}

static int read_all(unsigned char *p, size_t n)
{
    while (n) {
        long got = plat_tcp_recv(p, n, SLOW_MS);
        if (got <= 0)
            return fail(got ? "connection closed" : "the server stopped answering");
        p += got;
        n -= (size_t)got;
    }
    return 0;
}

/* The next message: its number, 0 if none began within wait_ms, -1 on error.
 * Its fields are then read with get_u32() and get_str(). */
static int next_packet(int wait_ms)
{
    for (;;) {
        if (s.error)
            return -1;
        size_t block = s.in.on ? 16 : 8;
        long got = plat_tcp_recv(s.rx, 1, wait_ms);
        if (got < 0)
            return fail("connection closed");
        if (!got)
            return wait_ms < SLOW_MS ? 0 : fail("the server stopped answering");
        if (read_all(s.rx + 1, block - 1))
            return -1;
        if (s.in.on)
            crypt(&s.in, s.rx, block);
        uint32_t len = rd32(s.rx);
        size_t total = (size_t)len + 4, tail = s.in.on ? 32 : 0;
        if (len < 6 || len > RX_MAX - 4 - 32 || total % block)
            return fail("bad packet from the server");
        if (read_all(s.rx + block, total - block + tail))
            return -1;
        if (s.in.on) {
            unsigned char mac[32], bad = 0;
            crypt(&s.in, s.rx + block, total - block);
            hmac(s.in.mac, s.in.seq, s.rx, total, mac);
            for (int i = 0; i < 32; i++)
                bad |= (unsigned char)(mac[i] ^ s.rx[total + i]);
            if (bad)
                return fail("a packet was changed on the way");
        }
        s.in.seq++;
        size_t pad = s.rx[4];
        if (pad + 2 > len)
            return fail("bad packet from the server");
        s.p = s.rx + 6;
        s.end = s.rx + 4 + len - pad;
        int type = s.rx[5];
        if (type == MSG_DISCONNECT)
            return fail("the server disconnected");
        if (type != MSG_IGNORE && type != MSG_DEBUG && type != MSG_EXT_INFO)
            return type;
    }
}

static int expect(int type)
{
    int got = next_packet(SLOW_MS);
    if (got < 0)
        return -1;
    return got == type ? 0 : fail("unexpected answer from the server");
}

/* ---- host key ---- */

static void base64(const unsigned char *p, size_t n, char *out)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        *out++ = a[v >> 18];
        *out++ = a[v >> 12 & 63];
        *out++ = i + 1 < n ? a[v >> 6 & 63] : '=';
        *out++ = i + 2 < n ? a[v & 63] : '=';
    }
    *out = '\0';
}

/* 1 known and equal, 0 unknown, -1 known and different */
static int lookup_host(const char *name, const char *print)
{
    char *text = (char *)s.rx; /* the host key in there is already hashed */
    int h = plat_open(HOSTS_FILE, PLAT_READ);
    if (h < 0)
        return 0;
    long n = 0, got;
    while ((got = plat_read(h, text + n, RX_MAX - 1 - (size_t)n)) > 0)
        n += got;
    plat_close(h);
    text[n] = '\0';
    size_t len = strlen(name);
    for (char *line = text; line; line = strchr(line, '\n')) {
        line += *line == '\n';
        if (!strncmp(line, name, len) && line[len] == ' ')
            return !strncmp(line + len + 1, print, strlen(print)) ? 1 : -1;
    }
    return 0;
}

static int remember_host(const char *name, const char *print)
{
    fs_writer w;
    int err = fs_begin(&w, HOSTS_FILE);
    if (err)
        return err;
    err = fs_append_file(&w, HOSTS_FILE);
    if (err && err != PLAT_ENOENT) {
        fs_abort(&w);
        return err;
    }
    w.err = 0;
    fs_put(&w, name, strlen(name));
    fs_put(&w, " ", 1);
    fs_put(&w, print, strlen(print));
    fs_put(&w, "\n", 1);
    return fs_commit(&w);
}

static int ask_yes(void)
{
    for (;;) {
        int k = term_key();
        term_puts(k == 'y' ? "y\n" : "n\n");
        return k == 'y';
    }
}

static int check_host(const unsigned char *blob, size_t n)
{
    unsigned char digest[32];
    mbedtls_sha256(blob, n, digest, 0);
    if (s.has_session) /* a later key exchange: the same key or nothing */
        return memcmp(digest, s.hostfp, 32) ? fail("the server's key changed") : 0;
    memcpy(s.hostfp, digest, 32);
    char print[48], name[96];
    base64(digest, 32, print);
    print[43] = '\0'; /* OpenSSH leaves the padding off */
    snprintf(name, sizeof name, "%s:%d", s.host, s.port);
    int known = lookup_host(name, print);
    if (known < 0)
        return fail("WARNING: this server's key is not the one saved in /.ssh_hosts");
    if (known)
        return 0;
    term_puts("new server, its key is SHA256:");
    term_puts(print);
    term_puts("\ntrust it? (y/n) ");
    if (!ask_yes())
        return fail("not trusted");
    if (remember_host(name, print))
        term_puts("ssh: could not save the key, you will be asked again\n");
    return 0;
}

static int verify(const unsigned char *blob, size_t blob_n, const unsigned char *sig, size_t sig_n,
                  const unsigned char h[32])
{
    size_t n, pn, rn, sn;
    s.p = blob, s.end = blob + blob_n;
    const unsigned char *t = get_str(&n);
    if (n != strlen(ALGO) || memcmp(t, ALGO, n))
        return fail("the server has no " ALGO " key");
    get_str(&n); /* curve name */
    const unsigned char *point = get_str(&pn);
    s.p = sig, s.end = sig + sig_n;
    get_str(&n);
    const unsigned char *inner = get_str(&n);
    s.p = inner, s.end = inner + n;
    const unsigned char *r = get_str(&rn);
    const unsigned char *v = get_str(&sn);

    unsigned char digest[32];
    mbedtls_sha256(h, 32, digest, 0);
    mbedtls_ecp_group g;
    mbedtls_ecp_point q;
    mbedtls_mpi a, b;
    mbedtls_ecp_group_init(&g);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&a);
    mbedtls_mpi_init(&b);
    int bad = mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) ||
              mbedtls_ecp_point_read_binary(&g, &q, point, pn) ||
              mbedtls_ecp_check_pubkey(&g, &q) || mbedtls_mpi_read_binary(&a, r, rn) ||
              mbedtls_mpi_read_binary(&b, v, sn) ||
              mbedtls_ecdsa_verify(&g, digest, 32, &q, &a, &b);
    mbedtls_mpi_free(&a);
    mbedtls_mpi_free(&b);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&g);
    return bad || s.error ? fail("the server's signature is wrong") : 0;
}

/* ---- key exchange ---- */

static void hash_str(mbedtls_sha256_context *h, const void *p, size_t n)
{
    unsigned char len[4];
    be32(len, (uint32_t)n);
    mbedtls_sha256_update(h, len, 4);
    mbedtls_sha256_update(h, p, n);
}

static void derive(const unsigned char *k, size_t kn, const unsigned char h[32], char letter,
                   unsigned char out[32])
{
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    mbedtls_sha256_update(&c, k, kn);
    mbedtls_sha256_update(&c, h, 32);
    mbedtls_sha256_update(&c, (const unsigned char *)&letter, 1);
    mbedtls_sha256_update(&c, s.session, 32);
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
}

static void turn_on(side *k, const unsigned char *secret, size_t n, const unsigned char h[32],
                    const char *letters)
{
    unsigned char out[32];
    derive(secret, n, h, letters[0], out);
    memcpy(k->counter, out, 16);
    derive(secret, n, h, letters[1], out);
    mbedtls_aes_setkey_enc(&k->aes, out, 128);
    derive(secret, n, h, letters[2], k->mac);
    k->used = 0;
    k->on = 1;
    if (s.strict)
        k->seq = 0;
    wipe(out, sizeof out);
}

static int contains(const unsigned char *list, size_t n, const char *word)
{
    size_t w = strlen(word);
    for (size_t i = 0; i + w <= n; i++)
        if (!memcmp(list + i, word, w))
            return 1;
    return 0;
}

static void our_kexinit(void)
{
    unsigned char cookie[16];
    begin(MSG_KEXINIT);
    plat_random(cookie, sizeof cookie);
    put(cookie, sizeof cookie);
    put_text("curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-c-v00@openssh.com");
    put_text(ALGO);
    for (int i = 0; i < 2; i++)
        put_text("aes128-ctr");
    for (int i = 0; i < 2; i++)
        put_text("hmac-sha2-256");
    for (int i = 0; i < 2; i++)
        put_text("none");
    put_text("");
    put_text("");
    put_byte(0);
    put_u32(0);
}

/* rx holds the server's KEXINIT. */
static int exchange(void)
{
    mbedtls_sha256_context h;
    mbedtls_sha256_init(&h);
    mbedtls_sha256_starts(&h, 0);
    hash_str(&h, "SSH-2.0-picoos", 14);
    hash_str(&h, s.server, strlen(s.server));
    our_kexinit();
    hash_str(&h, s.tx + 5, s.n - 5);
    hash_str(&h, s.rx + 5, (size_t)(s.end - (s.rx + 5)));
    if (!s.has_session) {
        size_t n;
        s.p = s.rx + 22 > s.end ? s.end : s.rx + 22;
        const unsigned char *kex = get_str(&n);
        s.strict = contains(kex, n, "kex-strict-s-v00@openssh.com");
    }

    mbedtls_ecp_group g;
    mbedtls_ecp_point q, peer, shared;
    mbedtls_mpi d;
    mbedtls_ecp_group_init(&g);
    mbedtls_ecp_point_init(&q);
    mbedtls_ecp_point_init(&peer);
    mbedtls_ecp_point_init(&shared);
    mbedtls_mpi_init(&d);
    unsigned char mine[32], k[32], secret[40], digest[32];
    size_t n, hn = 0, yn = 0, sn = 0;
    int result = -1;

    if (send_packet() || mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) ||
        mbedtls_ecp_gen_keypair(&g, &d, &q, rng, NULL) ||
        mbedtls_ecp_point_write_binary(&g, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, mine, sizeof mine))
        goto out;
    begin(MSG_ECDH_INIT);
    put_str(mine, 32);
    if (send_packet() || expect(MSG_ECDH_REPLY))
        goto out;
    const unsigned char *hostkey = get_str(&hn);
    const unsigned char *theirs = get_str(&yn);
    const unsigned char *sig = get_str(&sn);
    if (s.error || yn != 32 || mbedtls_ecp_point_read_binary(&g, &peer, theirs, yn) ||
        mbedtls_ecp_mul(&g, &shared, &d, &peer, rng, NULL) ||
        mbedtls_ecp_point_write_binary(&g, &shared, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, k, sizeof k)) {
        fail("key exchange failed");
        goto out;
    }
    size_t kn = mpint(secret, k, 32);
    hash_str(&h, hostkey, hn);
    hash_str(&h, mine, 32);
    hash_str(&h, theirs, 32);
    mbedtls_sha256_update(&h, secret, kn);
    mbedtls_sha256_finish(&h, digest);
    /* the signature before the question to the user: rx stays as it is until then */
    if (verify(hostkey, hn, sig, sn, digest) || check_host(hostkey, hn))
        goto out;
    if (!s.has_session) {
        memcpy(s.session, digest, 32);
        s.has_session = 1;
    }
    begin(MSG_NEWKEYS);
    if (send_packet())
        goto out;
    turn_on(&s.out, secret, kn, digest, "ACE");
    if (expect(MSG_NEWKEYS))
        goto out;
    turn_on(&s.in, secret, kn, digest, "BDF");
    result = 0;
out:
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&shared);
    mbedtls_ecp_point_free(&peer);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&g);
    mbedtls_sha256_free(&h);
    wipe(k, sizeof k);
    wipe(secret, sizeof secret);
    return result ? fail("key exchange failed") : 0;
}

/* ---- our own key ---- */

static int hex_value(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Loads the private key, making one first if there is none. */
static int load_key(mbedtls_ecp_group *g, mbedtls_mpi *d, mbedtls_ecp_point *q)
{
    char text[66];
    unsigned char raw[32];
    if (mbedtls_ecp_group_load(g, MBEDTLS_ECP_DP_SECP256R1))
        return -1;
    int h = plat_open(KEY_FILE, PLAT_READ);
    if (h >= 0) {
        long n = plat_read(h, text, 64);
        plat_close(h);
        for (int i = 0; n == 64 && i < 32; i++) {
            int a = hex_value(text[i * 2]), b = hex_value(text[i * 2 + 1]);
            if (a < 0 || b < 0)
                n = 0;
            raw[i] = (unsigned char)(a * 16 + b);
        }
        if (n != 64 || mbedtls_mpi_read_binary(d, raw, 32))
            return -1;
    } else {
        if (h != PLAT_ENOENT || mbedtls_ecp_gen_privkey(g, d, rng, NULL) ||
            mbedtls_mpi_write_binary(d, raw, 32))
            return -1;
        for (int i = 0; i < 32; i++)
            snprintf(text + i * 2, 3, "%02x", raw[i]);
        fs_writer w;
        if (fs_begin(&w, KEY_FILE))
            return -1;
        fs_put(&w, text, 64);
        if (fs_commit(&w))
            return -1;
    }
    wipe(raw, sizeof raw);
    wipe(text, sizeof text);
    return mbedtls_ecp_mul(g, q, d, &g->G, rng, NULL) ? -1 : 0;
}

/* the public key in SSH form, at most 108 bytes; 0 on failure */
static size_t public_blob(mbedtls_ecp_group *g, const mbedtls_ecp_point *q, unsigned char *out)
{
    unsigned char point[65];
    size_t n, at = 0;
    if (mbedtls_ecp_point_write_binary(g, q, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, point, sizeof point))
        return 0;
    const char *parts[] = { ALGO, "nistp256" };
    for (int i = 0; i < 2; i++) {
        size_t len = strlen(parts[i]);
        be32(out + at, (uint32_t)len);
        memcpy(out + at + 4, parts[i], len);
        at += 4 + len;
    }
    be32(out + at, (uint32_t)n);
    memcpy(out + at + 4, point, n);
    return at + 4 + n;
}

static void show_key(void)
{
    mbedtls_ecp_group g;
    mbedtls_ecp_point q;
    mbedtls_mpi d;
    mbedtls_ecp_group_init(&g);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&d);
    unsigned char blob[112];
    char text[160];
    size_t n = load_key(&g, &d, &q) ? 0 : public_blob(&g, &q, blob);
    if (n) {
        base64(blob, n, text);
        term_puts(ALGO " ");
        term_puts(text);
        term_puts(" picoos\n");
    } else {
        term_puts("ssh: could not make or read " KEY_FILE "\n");
    }
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&g);
}

/* ---- login ---- */

static void auth_begin(const char *method)
{
    begin(MSG_AUTH_REQUEST);
    put_text(s.user);
    put_text("ssh-connection");
    put_text(method);
}

/* 1 in, 0 refused, -1 error */
static int auth_answer(void)
{
    for (;;) {
        int type = next_packet(SLOW_MS);
        if (type == MSG_AUTH_SUCCESS)
            return 1;
        if (type == MSG_AUTH_FAILURE)
            return 0;
        if (type != MSG_AUTH_BANNER)
            return type < 0 ? -1 : fail("unexpected answer to the login");
    }
}

static int try_key(void)
{
    mbedtls_ecp_group g;
    mbedtls_ecp_point q;
    mbedtls_mpi d, r, v;
    mbedtls_ecp_group_init(&g);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&v);
    unsigned char blob[112], digest[32], raw[32], sig[80], wrapped[128];
    int result = 0;
    size_t n = load_key(&g, &d, &q) ? 0 : public_blob(&g, &q, blob);
    if (!n)
        goto out; /* no key: the password still works */

    auth_begin("publickey");
    put_byte(1);
    put_text(ALGO);
    put_str(blob, n);
    /* signed: the session id, then everything above */
    mbedtls_sha256_context h;
    unsigned char len[4] = { 0, 0, 0, 32 };
    mbedtls_sha256_init(&h);
    mbedtls_sha256_starts(&h, 0);
    mbedtls_sha256_update(&h, len, 4);
    mbedtls_sha256_update(&h, s.session, 32);
    mbedtls_sha256_update(&h, s.tx + 5, s.n - 5);
    mbedtls_sha256_finish(&h, digest);
    mbedtls_sha256_free(&h);
    size_t at = 0;
    if (mbedtls_ecdsa_sign(&g, &r, &v, &d, digest, 32, rng, NULL) ||
        mbedtls_mpi_write_binary(&r, raw, 32))
        goto out;
    at = mpint(sig, raw, 32);
    if (mbedtls_mpi_write_binary(&v, raw, 32))
        goto out;
    at += mpint(sig + at, raw, 32);
    size_t len_algo = strlen(ALGO);
    be32(wrapped, (uint32_t)len_algo);
    memcpy(wrapped + 4, ALGO, len_algo);
    be32(wrapped + 4 + len_algo, (uint32_t)at);
    memcpy(wrapped + 8 + len_algo, sig, at);
    put_str(wrapped, 8 + len_algo + at);
    result = send_packet() ? -1 : auth_answer();
out:
    mbedtls_mpi_free(&v);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&g);
    return result;
}

static int read_secret(void)
{
    term_puts(s.user);
    return term_line("'s password: ", s.secret, sizeof s.secret, 1) >= 0;
}

static int login(void)
{
    begin(MSG_SERVICE_REQUEST);
    put_text("ssh-userauth");
    if (send_packet() || expect(MSG_SERVICE_ACCEPT))
        return -1;
    int in = try_key();
    for (int i = 0; !in && i < 3; i++) {
        if (!read_secret())
            return fail("cancelled");
        auth_begin("password");
        put_byte(0);
        put_text(s.secret);
        wipe(s.secret, sizeof s.secret);
        in = send_packet() ? -1 : auth_answer();
        if (!in)
            term_puts("ssh: wrong password, or passwords are off\n");
    }
    return in == 1 ? 0 : fail("login refused");
}

/* ---- the shell ---- */

static uint32_t remote;

static void channel(int type)
{
    begin(type);
    put_u32(remote);
}

static int open_shell(void)
{
    begin(MSG_OPEN);
    put_text("session");
    put_u32(0);
    put_u32(WINDOW);
    put_u32(RX_DATA);
    if (send_packet())
        return -1;
    for (;;) {
        int type = next_packet(SLOW_MS);
        if (type == MSG_OPEN_OK)
            break;
        if (type == MSG_GLOBAL_REQUEST) /* OpenSSH sends its host keys here */
            continue;
        return type < 0 ? -1 : fail("the server refused a session");
    }
    get_u32();
    remote = get_u32();
    int rows, cols;
    plat_screen_size(&rows, &cols);
    channel(MSG_REQUEST);
    put_text("pty-req");
    put_byte(0);
    put_text("vt220"); /* one colour, like this screen: highlights come as inverse */
    put_u32((uint32_t)cols);
    put_u32((uint32_t)rows);
    put_u32(0);
    put_u32(0);
    put_str("", 1); /* no terminal modes */
    if (send_packet())
        return -1;
    channel(MSG_REQUEST);
    put_text("shell");
    put_byte(0);
    return send_packet();
}

/* Keys go out as they come. Enter, ~, . hangs up, as in OpenSSH. */
static int send_keys(int *escape)
{
    unsigned char keys[64];
    size_t n = 0;
    int c, hang_up = 0;
    while (n < sizeof keys && !hang_up && (c = plat_poll_byte()) >= 0) {
        if (*escape == 2 && c == '.') {
            hang_up = 1;
            break;
        }
        *escape = c == '\r' || c == '\n' ? 1 : *escape == 1 && c == '~' ? 2 : 0;
        keys[n++] = (unsigned char)c;
    }
    if (plat_screen_app_keys()) /* arrows, Home and End as ESC O x */
        for (size_t i = 0; i + 2 < n; i++)
            if (keys[i] == 27 && keys[i + 1] == '[' && memchr("ABCDFH", keys[i + 2], 6))
                keys[i + 1] = 'O';
    if (n) {
        channel(MSG_DATA);
        put_str(keys, n);
        if (send_packet())
            return -1;
    }
    return hang_up;
}

static void session(void)
{
    uint32_t used = 0;
    int escape = 1;
    for (;;) {
        int type = next_packet(10);
        if (type < 0)
            return;
        size_t n;
        const unsigned char *data;
        switch (type) {
        case MSG_DATA:
        case MSG_EXT_DATA:
            get_u32();
            if (type == MSG_EXT_DATA)
                get_u32();
            data = get_str(&n);
            plat_write((const char *)data, n);
            used += (uint32_t)n;
            if (used >= WINDOW / 2) {
                channel(MSG_WINDOW);
                put_u32(used);
                send_packet();
                used = 0;
            }
            break;
        case MSG_GLOBAL_REQUEST: {
            get_str(&n);
            if (s.p < s.end && *s.p) {
                begin(MSG_REQUEST_FAILURE);
                send_packet();
            }
            break;
        }
        case MSG_REQUEST:
            get_u32();
            get_str(&n);
            if (s.p < s.end && *s.p) {
                channel(MSG_FAILURE);
                send_packet();
            }
            break;
        case MSG_KEXINIT:
            if (exchange())
                return;
            break;
        case MSG_CLOSE:
            channel(MSG_CLOSE);
            send_packet();
            return;
        case 0:
        case MSG_EOF:
        case MSG_WINDOW:
        case MSG_SUCCESS:
        case MSG_UNIMPLEMENTED:
            break;
        default:
            begin(MSG_UNIMPLEMENTED);
            put_u32(s.in.seq - 1);
            send_packet();
        }
        char reply[64]; /* what the screen was asked: fixed answers, never the far side's own text */
        int told = plat_screen_reply(reply, sizeof reply);
        if (told) {
            channel(MSG_DATA);
            put_str(reply, (size_t)told);
            if (send_packet())
                return;
        }
        int k = send_keys(&escape);
        if (k)
            return;
    }
}

/* the server's "SSH-2.0-..." line, skipping anything before it */
static int hello(void)
{
    static const char ours[] = "SSH-2.0-picoos\r\n";
    if (plat_tcp_send(ours, sizeof ours - 1) != PLAT_OK)
        return fail("connection lost");
    for (int lines = 0; lines < 20; lines++) {
        size_t n = 0;
        unsigned char c = 0;
        while (c != '\n') {
            if (read_all(&c, 1))
                return -1;
            if (c != '\r' && c != '\n' && n + 1 < sizeof s.server)
                s.server[n++] = (char)c;
        }
        s.server[n] = '\0';
        if (!strncmp(s.server, "SSH-", 4))
            return 0;
    }
    return fail("that is not an SSH server");
}

static int parse_target(const char *arg, const char *port)
{
    const char *at = strchr(arg, '@');
    if (!at || at == arg || !at[1] || (size_t)(at - arg) >= sizeof s.user ||
        strlen(at + 1) >= sizeof s.host)
        return 0;
    memcpy(s.user, arg, (size_t)(at - arg));
    strcpy(s.host, at + 1);
    s.port = port ? atoi(port) : 22;
    return s.port > 0 && s.port < 65536;
}

void ssh_cmd(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "key")) {
        show_key();
        return;
    }
    memset(&s, 0, sizeof s);
    if (argc < 2 || argc > 3 || !parse_target(argv[1], argc == 3 ? argv[2] : NULL)) {
        term_puts("ssh: use ssh NAME@HOST [PORT], or ssh key\n");
        return;
    }
    term_flush();
    int r = plat_tcp_open(s.host, s.port);
    if (r != PLAT_OK) {
        term_puts(r == PLAT_ENODEV ? "ssh: not connected (type: wifi)\n"
                  : r == PLAT_ENOENT ? "ssh: unknown host\n"
                                     : "ssh: cannot reach it (is its SSH server on?)\n");
        return;
    }
    mbedtls_aes_init(&s.in.aes);
    mbedtls_aes_init(&s.out.aes);
    if (!hello() && !expect(MSG_KEXINIT) && !exchange() && !login() && !open_shell()) {
        term_puts("\x1b[?7701h"); /* this console: the far side sends its own returns */
        term_flush();
        session();
    }
    plat_tcp_close();
    term_puts("\x1b[?7701l\x1b[?1l\x1b[4l\x1b[?7h\x1b[r\x0f\x1b(B\x1b[?1049l\x1b[0m\x1b[?25h\n"); /* whatever the far side left on */
    if (s.error && strcmp(s.error, "connection closed") && strcmp(s.error, "the server disconnected")) {
        term_puts("ssh: ");
        term_puts(s.error);
        term_putc('\n');
    } else {
        term_puts("ssh: closed\n");
    }
    mbedtls_aes_free(&s.in.aes);
    mbedtls_aes_free(&s.out.aes);
    wipe(&s, sizeof s);
}
