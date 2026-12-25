/* The secure connection to Telegram (MTProto 2.0, core.telegram.org/mtproto): a new key is agreed with the server, which
 * proves itself with Telegram's public key; after that all messages are encrypted. There is no sign-in yet. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mbedtls/aes.h"
#include "mbedtls/bignum.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"

#include "os.h"

#define SLOW_MS 15000 /* longest wait for an answer */
#define PACKET 4096
#define PLAIN 24      /* the bytes before a message: length, no key, id, length */
#define SECRET 60     /* length, key id, message key, salt, session, id, number, length */
#define SEEN 32

static const unsigned char server_key[256] = {
    0xe8, 0xbb, 0x33, 0x05, 0xc0, 0xb5, 0x2c, 0x6c, 0xf2, 0xaf, 0xdf, 0x76, 0x37, 0x31, 0x34, 0x89,
    0xe6, 0x3e, 0x05, 0x26, 0x8e, 0x5b, 0xad, 0xb6, 0x01, 0xaf, 0x41, 0x77, 0x86, 0x47, 0x2e, 0x5f,
    0x93, 0xb8, 0x54, 0x38, 0x96, 0x8e, 0x20, 0xe6, 0x72, 0x9a, 0x30, 0x1c, 0x0a, 0xfc, 0x12, 0x1b,
    0xf7, 0x15, 0x1f, 0x83, 0x44, 0x36, 0xf7, 0xfd, 0xa6, 0x80, 0x84, 0x7a, 0x66, 0xbf, 0x64, 0xac,
    0xce, 0xc7, 0x8e, 0xe2, 0x1c, 0x0b, 0x31, 0x6f, 0x0e, 0xda, 0xfe, 0x2f, 0x41, 0x90, 0x8d, 0xa7,
    0xbd, 0x1f, 0x4a, 0x51, 0x07, 0x63, 0x8e, 0xeb, 0x67, 0x04, 0x0a, 0xce, 0x47, 0x2a, 0x14, 0xf9,
    0x0d, 0x9f, 0x7c, 0x2b, 0x7d, 0xef, 0x99, 0x68, 0x8b, 0xa3, 0x07, 0x3a, 0xdb, 0x57, 0x50, 0xbb,
    0x02, 0x96, 0x49, 0x02, 0xa3, 0x59, 0xfe, 0x74, 0x5d, 0x81, 0x70, 0xe3, 0x68, 0x76, 0xd4, 0xfd,
    0x8a, 0x5d, 0x41, 0xb2, 0xa7, 0x6c, 0xbf, 0xf9, 0xa1, 0x32, 0x67, 0xeb, 0x95, 0x80, 0xb2, 0xd0,
    0x6d, 0x10, 0x35, 0x74, 0x48, 0xd2, 0x0d, 0x9d, 0xa2, 0x19, 0x1c, 0xb5, 0xd8, 0xc9, 0x39, 0x82,
    0x96, 0x1c, 0xdf, 0xde, 0xda, 0x62, 0x9e, 0x37, 0xf1, 0xfb, 0x09, 0xa0, 0x72, 0x20, 0x27, 0x69,
    0x60, 0x32, 0xfe, 0x61, 0xed, 0x66, 0x3d, 0xb7, 0xa3, 0x7f, 0x6f, 0x26, 0x3d, 0x37, 0x0f, 0x69,
    0xdb, 0x53, 0xa0, 0xdc, 0x0a, 0x17, 0x48, 0xbd, 0xaa, 0xff, 0x62, 0x09, 0xd5, 0x64, 0x54, 0x85,
    0xe6, 0xe0, 0x01, 0xd1, 0x95, 0x32, 0x55, 0x75, 0x7e, 0x4b, 0x8e, 0x42, 0x81, 0x33, 0x47, 0xb1,
    0x1d, 0xa6, 0xab, 0x50, 0x0f, 0xd0, 0xac, 0xe7, 0xe6, 0xdf, 0xa3, 0x73, 0x61, 0x99, 0xcc, 0xaf,
    0x93, 0x97, 0xed, 0x07, 0x45, 0xa4, 0x27, 0xdc, 0xfa, 0x6c, 0xd6, 0x7b, 0xcb, 0x1a, 0xcf, 0xf3,
};

static const unsigned char dh_prime[256] = {
    0xc7, 0x1c, 0xae, 0xb9, 0xc6, 0xb1, 0xc9, 0x04, 0x8e, 0x6c, 0x52, 0x2f, 0x70, 0xf1, 0x3f, 0x73,
    0x98, 0x0d, 0x40, 0x23, 0x8e, 0x3e, 0x21, 0xc1, 0x49, 0x34, 0xd0, 0x37, 0x56, 0x3d, 0x93, 0x0f,
    0x48, 0x19, 0x8a, 0x0a, 0xa7, 0xc1, 0x40, 0x58, 0x22, 0x94, 0x93, 0xd2, 0x25, 0x30, 0xf4, 0xdb,
    0xfa, 0x33, 0x6f, 0x6e, 0x0a, 0xc9, 0x25, 0x13, 0x95, 0x43, 0xae, 0xd4, 0x4c, 0xce, 0x7c, 0x37,
    0x20, 0xfd, 0x51, 0xf6, 0x94, 0x58, 0x70, 0x5a, 0xc6, 0x8c, 0xd4, 0xfe, 0x6b, 0x6b, 0x13, 0xab,
    0xdc, 0x97, 0x46, 0x51, 0x29, 0x69, 0x32, 0x84, 0x54, 0xf1, 0x8f, 0xaf, 0x8c, 0x59, 0x5f, 0x64,
    0x24, 0x77, 0xfe, 0x96, 0xbb, 0x2a, 0x94, 0x1d, 0x5b, 0xcd, 0x1d, 0x4a, 0xc8, 0xcc, 0x49, 0x88,
    0x07, 0x08, 0xfa, 0x9b, 0x37, 0x8e, 0x3c, 0x4f, 0x3a, 0x90, 0x60, 0xbe, 0xe6, 0x7c, 0xf9, 0xa4,
    0xa4, 0xa6, 0x95, 0x81, 0x10, 0x51, 0x90, 0x7e, 0x16, 0x27, 0x53, 0xb5, 0x6b, 0x0f, 0x6b, 0x41,
    0x0d, 0xba, 0x74, 0xd8, 0xa8, 0x4b, 0x2a, 0x14, 0xb3, 0x14, 0x4e, 0x0e, 0xf1, 0x28, 0x47, 0x54,
    0xfd, 0x17, 0xed, 0x95, 0x0d, 0x59, 0x65, 0xb4, 0xb9, 0xdd, 0x46, 0x58, 0x2d, 0xb1, 0x17, 0x8d,
    0x16, 0x9c, 0x6b, 0xc4, 0x65, 0xb0, 0xd6, 0xff, 0x9c, 0xa3, 0x92, 0x8f, 0xef, 0x5b, 0x9a, 0xe4,
    0xe4, 0x18, 0xfc, 0x15, 0xe8, 0x3e, 0xbe, 0xa0, 0xf8, 0x7f, 0xa9, 0xff, 0x5e, 0xed, 0x70, 0x05,
    0x0d, 0xed, 0x28, 0x49, 0xf4, 0x7b, 0xf9, 0x59, 0xd9, 0x56, 0x85, 0x0c, 0xe9, 0x29, 0x85, 0x1f,
    0x0d, 0x81, 0x15, 0xf6, 0x35, 0xb1, 0x05, 0xee, 0x2e, 0x4e, 0x15, 0xd0, 0x4b, 0x24, 0x54, 0xbf,
    0x6f, 0x4f, 0xad, 0xf0, 0x34, 0xb1, 0x04, 0x03, 0x11, 0x9c, 0xd8, 0xe3, 0xb9, 0x2f, 0xcc, 0x5b,
};

struct tg {
    const char *why;
    char text[64];
    unsigned char *p, *end; /* what is being read */
    int bad;                /* it ended too early */
    size_t n;               /* bytes in out */
    int dc;
    unsigned char rsa[256], nonce[16], server_nonce[16], new_nonce[32], aes_key[32], aes_iv[32];
    unsigned char key[256], key_id[8], salt[8], session[8];
    uint64_t last_id, seen[SEEN];
    uint32_t sent, server_time, at_ms; /* the server's clock when ours was at_ms */
    int again;
    mbedtls_aes_context aes;
    unsigned char work[512], out[PACKET], in[PACKET];
};
#define t (*(struct tg *)plat_lent())

size_t tg_lent(void)
{
    return sizeof(struct tg);
}

static int fail(const char *why)
{
    if (!t.why)
        t.why = why;
    return 0;
}

/* writing a message into t.out: numbers are little endian, a text has its length before it and ends on 4 bytes */
static void put(const void *p, size_t n)
{
    if (n > PACKET - t.n) {
        fail("message too long");
        return;
    }
    memcpy(t.out + t.n, p, n);
    t.n += n;
}

static void store(unsigned char *to, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        to[i] = (unsigned char)(v >> 8 * i);
}

static void put32(uint32_t v)
{
    unsigned char b[4];
    store(b, v, 4);
    put(b, 4);
}

static void put64(uint64_t v)
{
    unsigned char b[8];
    store(b, v, 8);
    put(b, 8);
}

static void put_text(const void *p, size_t n)
{
    size_t start = t.n;
    if (n < 254) {
        unsigned char b = (unsigned char)n;
        put(&b, 1);
    } else
        put32((uint32_t)n << 8 | 254);
    put(p, n);
    put("\0\0\0", (4 - (t.n - start) % 4) % 4);
}

/* reading one from t.p */
static unsigned char *get(size_t n)
{
    static const unsigned char none[32];
    if (n > (size_t)(t.end - t.p)) {
        t.bad = 1;
        t.p = t.end;
        return n <= sizeof none ? (unsigned char *)none : NULL;
    }
    t.p += n;
    return t.p - n;
}

static uint64_t load(const unsigned char *p, int n)
{
    uint64_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

static uint32_t get32(void)
{
    return (uint32_t)load(get(4), 4);
}

static uint64_t get64(void)
{
    return load(get(8), 8);
}

static unsigned char *get_text(size_t *n)
{
    size_t head = 1;
    *n = *get(1);
    if (*n >= 254) {
        *n = (size_t)load(get(3), 3);
        head = 4;
    }
    unsigned char *p = get(*n);
    get((4 - (head + *n) % 4) % 4);
    if (t.bad)
        *n = 0;
    return p;
}

static void sha1(unsigned char out[20], const void *a, size_t an, const void *b, size_t bn)
{
    mbedtls_sha1_context c;
    mbedtls_sha1_init(&c);
    mbedtls_sha1_starts(&c);
    mbedtls_sha1_update(&c, a, an);
    mbedtls_sha1_update(&c, b, bn);
    mbedtls_sha1_finish(&c, out);
    mbedtls_sha1_free(&c);
}

static void sha256(unsigned char out[32], const void *a, size_t an, const void *b, size_t bn)
{
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    mbedtls_sha256_update(&c, a, an);
    mbedtls_sha256_update(&c, b, bn);
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
}

/* AES-256 in IGE mode, in place. Each block is mixed with the one before it, encrypted and plain. */
static void ige(int mode, const unsigned char key[32], const unsigned char iv[32], unsigned char *p, size_t n)
{
    unsigned char before[16], after[16], was[16];
    int enc = mode == MBEDTLS_AES_ENCRYPT;
    memcpy(before, enc ? iv : iv + 16, 16);
    memcpy(after, enc ? iv + 16 : iv, 16);
    mbedtls_aes_init(&t.aes);
    if (enc)
        mbedtls_aes_setkey_enc(&t.aes, key, 256);
    else
        mbedtls_aes_setkey_dec(&t.aes, key, 256);
    for (; n >= 16; n -= 16, p += 16) {
        memcpy(was, p, 16);
        for (int i = 0; i < 16; i++)
            p[i] ^= before[i];
        mbedtls_aes_crypt_ecb(&t.aes, mode, p, p);
        for (int i = 0; i < 16; i++)
            p[i] ^= after[i];
        memcpy(before, p, 16);
        memcpy(after, was, 16);
    }
    mbedtls_aes_free(&t.aes);
    mbedtls_platform_zeroize(was, sizeof was);
    mbedtls_platform_zeroize(before, sizeof before);
    mbedtls_platform_zeroize(after, sizeof after);
}

static int randoms(void *p, size_t n)
{
    return plat_random(p, n) == PLAT_OK || fail("no random numbers");
}

/* Ids are the time, in 1/2^32 of a second: they only grow and end on 4. */
static uint64_t new_id(void)
{
    uint32_t ms = plat_millis() - t.at_ms;
    uint64_t id = (uint64_t)(t.server_time + ms / 1000) << 32 | (uint32_t)(ms % 1000 * 4294967u & ~3u);
    if (id <= t.last_id)
        id = t.last_id + 4;
    return t.last_id = id;
}

static int send_out(void)
{
    if (t.why)
        return 0;
    store(t.out, t.n - 4, 4);
    return plat_tcp_send(t.out, t.n) == PLAT_OK || fail("connection lost");
}

static int receive(unsigned char *p, size_t n, unsigned start)
{
    while (n) {
        long got = plat_tcp_recv(p, n, 250);
        if (got < 0)
            return fail("Telegram closed the connection");
        if (plat_poll_byte() == 3)
            return fail("stopped");
        if (!got && plat_millis() - start > SLOW_MS)
            return fail("no answer");
        p += got;
        n -= (size_t)got;
    }
    return 1;
}

/* One packet: t.p to t.end */
static int receive_packet(void)
{
    unsigned start = plat_millis();
    if (!receive(t.in, 4, start))
        return 0;
    size_t n = (size_t)load(t.in, 4);
    if (n < 4 || n > PACKET)
        return fail("strange answer");
    if (!receive(t.in, n, start))
        return 0;
    if (n == 4) {
        snprintf(t.text, sizeof t.text, "Telegram refused (error %ld)", -(long)(int32_t)load(t.in, 4));
        return fail(t.text);
    }
    t.p = t.in;
    t.end = t.in + n;
    t.bad = 0;
    return 1;
}

/* Sends the plain message in t.out and reads the answer, up to its two random numbers. 0 or its kind */
static uint32_t ask_plain(void)
{
    if (!t.why) {
        store(t.out + 4, 0, 8);
        store(t.out + 12, new_id(), 8);
        store(t.out + 20, t.n - PLAIN, 4);
    }
    if (!send_out() || !receive_packet())
        return 0;
    uint64_t key = get64();
    get64();
    uint32_t n = get32();
    if (t.bad || key || n > (size_t)(t.end - t.p))
        return fail("strange answer");
    t.end = t.p + n;
    uint32_t kind = get32();
    if (memcmp(get(16), t.nonce, 16) || t.bad)
        return fail("strange answer");
    return kind;
}

/* a * b / 2^64 mod n (Montgomery): the Pico has no 128-bit numbers */
static uint64_t high(uint64_t a, uint64_t b)
{
    uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
    uint64_t mid = ah * bl + (al * bl >> 32), low = al * bh + (uint32_t)mid;
    return ah * bh + (mid >> 32) + (low >> 32);
}

static uint64_t times(uint64_t a, uint64_t b, uint64_t n, uint64_t inverse)
{
    uint64_t up = high(a, b), down = high(a * b * inverse, n);
    return up >= down ? up - down : up - down + n;
}

static uint64_t gcd(uint64_t a, uint64_t b)
{
    while (b) {
        uint64_t r = a % b;
        a = b;
        b = r;
    }
    return a;
}

/* The smaller of the two primes of n (odd, under 2^63), or 0. Pollard's rho: about 2^16 rounds. */
static uint64_t factor(uint64_t n)
{
    uint64_t inverse = n;
    for (int i = 0; i < 5; i++)
        inverse *= 2 - n * inverse;
    for (uint64_t c = 1; c < 20; c++) {
        uint64_t slow = 2, fast = 2, all = 1, f = 1;
        for (int round = 0; f == 1 && round < 1 << 13; round++) {
            for (int i = 0; i < 64; i++) {
                slow = (times(slow, slow, n, inverse) + c) % n;
                for (int twice = 0; twice < 2; twice++)
                    fast = (times(fast, fast, n, inverse) + c) % n;
                all = times(all, slow > fast ? slow - fast : fast - slow, n, inverse);
            }
            f = gcd(n, all);
        }
        if (f == 1)
            return 0;
        if (f != n)
            return f < n / f ? f : n / f;
    }
    return 0;
}

/* The low 8 bytes of the SHA-1 of the key as the server writes it */
static uint64_t fingerprint(void)
{
    unsigned char hash[20];
    t.n = 0;
    put_text(t.rsa, 256);
    put_text("\x01\x00\x01", 3);
    sha1(hash, t.out, t.n, "", 0);
    return load(hash + 12, 8);
}

/* t.out (up to 144 bytes) for the owner of the RSA key only: 256 bytes in t.work */
static int seal(void)
{
    static const unsigned char zero[32];
    unsigned char key[32], hash[32], *data = t.work + 256, *box = t.work;
    size_t n = t.n;
    if (n > 144)
        return fail("message too long");
    memcpy(data, t.out, n);
    if (!randoms(data + n, 192 - n))
        return 0;
    mbedtls_mpi m, mod, e;
    mbedtls_mpi_init(&m), mbedtls_mpi_init(&mod), mbedtls_mpi_init(&e);
    int r = mbedtls_mpi_read_binary(&mod, t.rsa, 256) | mbedtls_mpi_lset(&e, 65537);
    do {
        if (!randoms(key, 32))
            break;
        for (int i = 0; i < 192; i++)
            box[32 + i] = data[191 - i];
        sha256(box + 224, key, 32, data, 192);
        ige(MBEDTLS_AES_ENCRYPT, key, zero, box + 32, 224);
        sha256(hash, box + 32, 224, "", 0);
        for (int i = 0; i < 32; i++)
            box[i] = key[i] ^ hash[i];
        r |= mbedtls_mpi_read_binary(&m, box, 256);
    } while (!r && mbedtls_mpi_cmp_mpi(&m, &mod) >= 0);
    if (!r)
        r = mbedtls_mpi_exp_mod(&m, &m, &e, &mod, NULL) | mbedtls_mpi_write_binary(&m, box, 256);
    mbedtls_mpi_free(&m), mbedtls_mpi_free(&mod), mbedtls_mpi_free(&e);
    mbedtls_platform_zeroize(key, sizeof key);
    if (r)
        fail("not enough memory");
    return !t.why;
}

/* Is it far enough from 0 and from the prime? */
static int in_range(const mbedtls_mpi *x, const mbedtls_mpi *prime)
{
    mbedtls_mpi rest;
    mbedtls_mpi_init(&rest);
    int ok = !mbedtls_mpi_sub_mpi(&rest, prime, x) && mbedtls_mpi_bitlen(x) > 2048 - 64 && rest.MBEDTLS_PRIVATE(s) > 0 &&
             mbedtls_mpi_bitlen(&rest) > 2048 - 64;
    mbedtls_mpi_free(&rest);
    return ok;
}

/* Our half of the key goes to t.work, the key to t.key. */
static int agree(uint32_t g, const unsigned char *theirs, size_t n)
{
    mbedtls_mpi p, a, b, x;
    mbedtls_mpi_init(&p), mbedtls_mpi_init(&a), mbedtls_mpi_init(&b), mbedtls_mpi_init(&x);
    if (randoms(t.work, 256)) {
        int r = mbedtls_mpi_read_binary(&p, dh_prime, 256) | mbedtls_mpi_read_binary(&a, theirs, n) |
                mbedtls_mpi_read_binary(&b, t.work, 256) | mbedtls_mpi_lset(&x, (int)g);
        if (!r && !in_range(&a, &p))
            fail("unsafe answer from the server");
        else if (r || mbedtls_mpi_exp_mod(&x, &x, &b, &p, NULL) || mbedtls_mpi_exp_mod(&a, &a, &b, &p, NULL) ||
                 mbedtls_mpi_write_binary(&a, t.key, 256) || mbedtls_mpi_write_binary(&x, t.work, 256))
            fail("not enough memory");
        else if (!in_range(&x, &p))
            fail("bad luck, try again"); /* 1 in 2^64 */
    }
    mbedtls_mpi_free(&p), mbedtls_mpi_free(&a), mbedtls_mpi_free(&b), mbedtls_mpi_free(&x);
    return !t.why;
}

/* Two primes for the server, and a secret under its public key: only the real server can read it. */
static uint32_t ask_params(void)
{
    if (!randoms(t.nonce, 16) || !randoms(t.new_nonce, 32))
        return 0;
    t.n = PLAIN;
    put32(0xbe7e8ef1); /* req_pq_multi */
    put(t.nonce, 16);
    if (ask_plain() != 0x05162463) /* resPQ */
        return fail("strange answer");
    memcpy(t.server_nonce, get(16), 16);
    size_t n;
    unsigned char *text = get_text(&n), number[8] = { 0 }, two[8];
    if (n && n <= 8)
        memcpy(number + 8 - n, text, n);
    uint64_t pq = 0, ours = fingerprint();
    for (int i = 0; i < 8; i++)
        pq = pq << 8 | number[i];
    get32(); /* a list */
    uint32_t keys = get32(), i = 0;
    while (i < keys && !t.bad && get64() != ours)
        i++;
    if (t.bad || !n || n > 8 || pq < 15 || pq >> 63 || !(pq & 1))
        return fail("strange answer");
    if (i == keys)
        return fail("the server has a key this picoos does not know");
    uint64_t p = factor(pq);
    if (!p || pq / p >> 32)
        return fail("strange answer");
    for (int k = 0; k < 4; k++) {
        two[k] = (unsigned char)(p >> (24 - 8 * k));
        two[4 + k] = (unsigned char)(pq / p >> (24 - 8 * k));
    }
    t.n = 0;
    put32(0xa9f55f95); /* p_q_inner_data_dc */
    put_text(number, 8);
    put_text(two, 4);
    put_text(two + 4, 4);
    put(t.nonce, 16);
    put(t.server_nonce, 16);
    put(t.new_nonce, 32);
    put32((uint32_t)t.dc);
    if (!seal())
        return 0;
    t.n = PLAIN;
    put32(0xd712e4be); /* req_DH_params */
    put(t.nonce, 16);
    put(t.server_nonce, 16);
    put_text(two, 4);
    put_text(two + 4, 4);
    put64(ours);
    put_text(t.work, 256);
    return ask_plain();
}

/* The new key, known only here and there: t.key */
static int make_key(void)
{
    unsigned char a[20], b[20], c[20], theirs[256];
    if (ask_params() != 0xd0e8075c || memcmp(get(16), t.server_nonce, 16)) /* server_DH_params_ok */
        return fail("strange answer");
    size_t n, len;
    unsigned char *box = get_text(&n);
    if (t.bad || n < 32 || n % 16)
        return fail("strange answer");
    sha1(a, t.new_nonce, 32, t.server_nonce, 16);
    sha1(b, t.server_nonce, 16, t.new_nonce, 32);
    sha1(c, t.new_nonce, 32, t.new_nonce, 32);
    memcpy(t.aes_key, a, 20);
    memcpy(t.aes_key + 20, b, 12);
    memcpy(t.aes_iv, b + 12, 8);
    memcpy(t.aes_iv + 8, c, 20);
    memcpy(t.aes_iv + 28, t.new_nonce, 4);
    ige(MBEDTLS_AES_DECRYPT, t.aes_key, t.aes_iv, box, n);
    t.p = box + 20;
    t.end = box + n;
    uint32_t kind = get32();
    int same = !memcmp(get(16), t.nonce, 16);
    same &= !memcmp(get(16), t.server_nonce, 16);
    uint32_t g = get32();
    unsigned char *prime = get_text(&len);
    int known = len == 256 && !memcmp(prime, dh_prime, 256);
    unsigned char *half = get_text(&len);
    uint32_t now = get32();
    sha1(a, box + 20, (size_t)(t.p - box - 20), "", 0);
    if (t.bad || kind != 0xb5890dba || !same || memcmp(a, box, 20) || t.end - t.p > 15) /* server_DH_inner_data */
        return fail("strange answer");
    /* the prime was checked once, on the Mac (safe, 2048 bits), and these g belong to it */
    if (!known || (g != 3 && g != 4 && g != 7))
        return fail("the server has new numbers, picoos must be updated");
    if (!len || len > 256)
        return fail("unsafe answer from the server");
    memcpy(theirs, half, len);
    t.server_time = now;
    t.at_ms = plat_millis();
    t.last_id = 0;
    uint64_t retry = 0;
    for (int tries = 0; tries < 3; tries++) {
        if (!agree(g, theirs, len))
            return 0;
        t.n = 20;
        put32(0x6643b654); /* client_DH_inner_data */
        put(t.nonce, 16);
        put(t.server_nonce, 16);
        put64(retry);
        put_text(t.work, 256);
        sha1(t.out, t.out + 20, t.n - 20, "", 0);
        size_t pad = (16 - t.n % 16) % 16;
        if (!randoms(t.work, 16))
            return 0;
        put(t.work, pad);
        n = t.n;
        memcpy(t.work, t.out, n);
        ige(MBEDTLS_AES_ENCRYPT, t.aes_key, t.aes_iv, t.work, n);
        t.n = PLAIN;
        put32(0xf5045f1f); /* set_client_DH_params */
        put(t.nonce, 16);
        put(t.server_nonce, 16);
        put_text(t.work, n);
        kind = ask_plain();
        same = !memcmp(get(16), t.server_nonce, 16);
        sha1(a, t.key, 256, "", 0); /* its first 8 bytes prove the key, its last 8 name it */
        t.work[0] = kind == 0x3bcbf734 ? 1 : kind == 0x46dc1fb9 ? 2 : 3; /* dh_gen_ok, dh_gen_retry, dh_gen_fail */
        memcpy(t.work + 1, a, 8);
        sha1(b, t.new_nonce, 32, t.work, 9);
        if (memcmp(get(16), b + 4, 16) || t.bad || !same)
            return fail("strange answer");
        if (t.work[0] == 3)
            return fail("Telegram refused the key");
        if (t.work[0] == 1) {
            memcpy(t.key_id, a + 12, 8);
            for (int i = 0; i < 8; i++)
                t.salt[i] = t.new_nonce[i] ^ t.server_nonce[i];
            return randoms(t.session, 8);
        }
        retry = load(a, 8);
    }
    return fail("Telegram refused the key");
}

/* The AES key of one message; from: 0 we send it, 8 the server does */
static void message_key(const unsigned char id[16], int from)
{
    unsigned char a[32], b[32];
    sha256(a, id, 16, t.key + from, 36);
    sha256(b, t.key + 40 + from, 36, id, 16);
    memcpy(t.aes_key, a, 8);
    memcpy(t.aes_key + 8, b + 8, 16);
    memcpy(t.aes_key + 24, a + 24, 8);
    memcpy(t.aes_iv, b, 8);
    memcpy(t.aes_iv + 8, a + 8, 16);
    memcpy(t.aes_iv + 24, b + 24, 8);
}

/* Sends the message in t.out, encrypted. counts: the server must confirm it */
static int send_secret(int counts)
{
    unsigned char hash[32];
    size_t body = t.n - SECRET;
    if (t.why)
        return 0;
    memcpy(t.out + 28, t.salt, 8);
    memcpy(t.out + 36, t.session, 8);
    store(t.out + 44, new_id(), 8);
    store(t.out + 52, t.sent * 2 + (uint32_t)counts, 4);
    store(t.out + 56, body, 4);
    t.sent += (uint32_t)counts;
    if (!randoms(t.work, 32))
        return 0;
    put(t.work, 12 + (16 - (32 + body + 12) % 16) % 16);
    if (t.why)
        return 0;
    sha256(hash, t.key + 88, 32, t.out + 28, t.n - 28);
    memcpy(t.out + 4, t.key_id, 8);
    memcpy(t.out + 12, hash + 8, 16);
    message_key(hash + 8, 0);
    ige(MBEDTLS_AES_ENCRYPT, t.aes_key, t.aes_iv, t.out + 28, t.n - 28);
    return send_out();
}

/* The next message from the server, decrypted and checked: t.p to t.end */
static int receive_secret(void)
{
    for (;;) {
        if (!receive_packet())
            return 0;
        unsigned char *id = get(8), *name = get(16), hash[32];
        size_t n = (size_t)(t.end - t.p);
        if (t.bad || memcmp(id, t.key_id, 8) || n < 48 || n % 16)
            return fail("strange answer");
        message_key(name, 8);
        ige(MBEDTLS_AES_DECRYPT, t.aes_key, t.aes_iv, t.p, n);
        sha256(hash, t.key + 96, 32, t.p, n);
        if (memcmp(hash + 8, name, 16))
            return fail("strange answer");
        get(8); /* the salt it was sent with */
        int ours = !memcmp(get(8), t.session, 8);
        uint64_t number = get64();
        get32();
        size_t len = get32(), left = (size_t)(t.end - t.p);
        if (!ours || !(number & 1) || len % 4 || len > left || left - len < 12 || left - len > 1024)
            return fail("strange answer");
        t.end = t.p + len;
        /* a copy, an old one or one from another time is skipped: the oldest of the last ones seen sets the limit */
        int oldest = 0, copy = 0;
        for (int i = 0; i < SEEN; i++) {
            copy |= t.seen[i] == number;
            if (t.seen[i] < t.seen[oldest])
                oldest = i;
        }
        int64_t late = (int64_t)t.server_time + (plat_millis() - t.at_ms) / 1000 - (int64_t)(number >> 32);
        if (copy || number <= t.seen[oldest] || late > 300 || late < -30)
            continue;
        t.seen[oldest] = number;
        return 1;
    }
}

/* Reads one message, or several in one. 1: it answers our ping */
static int answers(uint64_t ping)
{
    unsigned char *end = t.end;
    int left = 1, found = 0, inside = 0;
    while (left-- > 0 && !t.bad) {
        if (inside) {
            get(12); /* id and number */
            uint32_t n = get32();
            if (t.bad || n > (size_t)(end - t.p))
                return fail("strange answer");
            t.end = t.p + n;
        }
        uint32_t kind = get32();
        if (kind == 0x73f1f8dc && !inside) { /* msg_container */
            left = (int)(get32() & 0xffff);
            inside = 1;
            continue;
        }
        if (kind == 0x9ec20908) { /* new_session_created */
            get(16);
            memcpy(t.salt, get(8), 8);
        } else if (kind == 0xedab447b) { /* bad_server_salt: once more, with this one */
            get(16);
            memcpy(t.salt, get(8), 8);
            t.again = 1;
        } else if (kind == 0xa7eff811) { /* bad_msg_notification */
            get(12);
            snprintf(t.text, sizeof t.text, "Telegram refused a message (error %u)", (unsigned)get32());
            return fail(t.text);
        } else if (kind == 0x347773c5) { /* pong */
            get(8);
            found |= get64() == ping;
        }
        if (inside) {
            t.p = t.end;
            t.end = end;
        }
    }
    return t.bad ? fail("strange answer") : found;
}

/* A question over the encrypted connection: the milliseconds until its answer, or -1 */
static int ping(void)
{
    unsigned char number[8];
    unsigned start = plat_millis();
    for (int tries = 0; tries < 3; tries++) {
        if (!randoms(number, 8))
            return -1;
        t.again = 0;
        t.n = SECRET;
        put32(0x7abe77ec);
        put(number, 8);
        if (!send_secret(1))
            return -1;
        while (!t.again) {
            if (!receive_secret())
                return -1;
            if (answers(load(number, 8)))
                return (int)(plat_millis() - start);
            if (t.why)
                return -1;
            if (plat_millis() - start > SLOW_MS) {
                fail("no answer");
                return -1;
            }
        }
    }
    fail("Telegram refused a message");
    return -1;
}

static int reach(void)
{
    const char *host = "149.154.167.51"; /* Telegram's server 2; an account may live on another one (step 2) */
    int port = 443;
    t.dc = 2;
    memcpy(t.rsa, server_key, 256);
#ifdef ASK_TEST /* the server of the tests: address, port, number, key; never in what goes on the board */
    char line[600], name[64], hex[513];
    long n = fs_slurp("/.tg_server", line, sizeof line - 1);
    line[n > 0 ? n : 0] = '\0';
    if (sscanf(line, "%63s %d %d %512s", name, &port, &t.dc, hex) == 4) {
        host = name;
        for (int i = 0; i < 256; i++) {
            unsigned v = 0;
            sscanf(hex + 2 * i, "%2x", &v);
            t.rsa[i] = (unsigned char)v;
        }
    }
#endif
    long long now = plat_time();
    t.server_time = (uint32_t)now;
    t.at_ms = plat_millis();
    int r = plat_tcp_open(host, port);
    if (r != PLAT_OK)
        return fail(r == PLAT_ENODEV ? "no network (see wifi)" : "no answer");
    return plat_tcp_send("\xee\xee\xee\xee", 4) == PLAT_OK || fail("connection lost"); /* each packet: length, bytes */
}

void tg_cmd(void)
{
    char text[128];
    memset(&t, 0, sizeof t);
    term_puts("connecting to Telegram...\n");
    term_flush();
    unsigned start = plat_millis();
    int ms = reach() && make_key() ? ping() : -1;
    plat_tcp_close();
    if (ms >= 0)
        snprintf(text, sizeof text, "secure connection made in %u.%u s, answer in %d ms\nsigning in is not built yet\n",
                 (plat_millis() - start - (unsigned)ms) / 1000, (plat_millis() - start - (unsigned)ms) / 100 % 10, ms);
    else
        snprintf(text, sizeof text, "error: tg: %s\n", t.why);
    if (ms < 0)
        term_error(1);
    term_puts(text);
    term_error(0);
    mbedtls_platform_zeroize(&t, sizeof t);
}
