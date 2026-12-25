/* The secure connection to Telegram (MTProto 2.0, core.telegram.org/mtproto): a new key is agreed with the server, which
 * proves itself with Telegram's public key; after that all messages are encrypted. Then the sign-in: phone number, code, second password. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/private/aes.h"
#include "mbedtls/private/bignum.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/private/sha1.h"
#include "mbedtls/private/sha256.h"
#include "mbedtls/private/sha512.h"

#include "os.h"
#include "inflate.h"
#include "tg_table.h"

#define SLOW_MS 15000 /* longest wait for an answer */
#define PACKET 4096
#define PLAIN 24      /* the bytes before a message: length, no key, id, length */
#define SECRET 60     /* length, key id, message key, salt, session, id, number, length */
#define SEEN 32
#define ACKS 16
#define ACCOUNT "/.tg" /* MAGIC, server, api id, key */
#define MAGIC "tg1\n"
#define DEEP 48   /* objects inside objects */
#define LISTED 28 /* chats on one page of the list */
#define MARKS 96  /* elements of one list in an answer whose place is noted */
#define ROW 96    /* bytes of one row of the list */
#define PAGES 16  /* older pages of the list to go back through */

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

struct lock { /* what the server says about the second password */
    unsigned char *salt1, *salt2, *half;
    size_t n1, n2, half_n;
    uint32_t g;
    uint64_t id;
};

/* users, chats and channels number themselves apart */
enum { NOBODY, USER, CHAT, CHANNEL };

struct peer {
    uint64_t id, hash; /* hash: Telegram wants it back to believe that we know them */
    uint8_t kind;
};

static struct peer listed[LISTED]; /* the list last shown: `tg N` is its Nth, though the order has changed since */
static int listed_n;

struct many { /* a list in an answer: where each of its elements starts */
    int n;
    uint16_t at[MARKS];
};

struct frame { /* an object that skip() is inside of */
    uint32_t flags[3], left; /* left: objects of a list still to go into */
    uint16_t op;             /* where in tg_ops it goes on */
    uint8_t nflags;
};

struct tg {
    const char *why;
    char text[96], error[64]; /* what Telegram says is wrong, in its words, and its number: */
    int code;
    unsigned char *p, *end; /* what is being read */
    int bad;                /* it ended too early */
    size_t n;               /* bytes in out */
    int dc;
    unsigned char rsa[256], nonce[16], server_nonce[16], new_nonce[32], aes_key[32], aes_iv[32];
    unsigned char key[256], key_id[8], salt[8], session[8];
    uint64_t last_id, seen[SEEN];
    uint32_t sent, server_time, at_ms; /* the server's clock when ours was at_ms */
    int again, open, old; /* once more; connected; the key is from the file */
    uint64_t asked, got, ack[ACKS]; /* the ids of our question, of the last message and of those to confirm */
    uint32_t got_count, api_id;
    int unsaid;
    char api_hash[40], phone[24], typed[64], code_hash[64], pass[256];
    unsigned char ours[256], theirs[256];
    mbedtls_sha512_context half[2];
    struct inflate z;
    mbedtls_aes_context aes;
    struct frame deep[DEEP];
    unsigned char *base; /* the answer that the places below are counted from */
    struct many dialogs, messages, chats, users;
    int big, unknown;    /* the answer did not fit; it holds something that tg_table.h does not */
    char row[LISTED][ROW], note[96], words[64];
    struct peer peers[LISTED];
    int rows, sel, page, more, found; /* of the list on the screen; found: it is what a search found */
    struct cursor {
        uint32_t date;
        int id;
        struct peer peer;
    } pages[PAGES], next; /* where each page starts, and the one after this */
    struct peer chat;    /* the one that is open */
    char title[40], draft[1001]; /* the line being typed, UTF-8 */
    size_t draft_len, top;       /* top: where the screen starts in the text */
    uint64_t random;             /* goes with the draft, so that it arrives once */
    int first, last, newest, dir, group, broadcast, full; /* first, last: the ids shown; newest: none are after */
    int view, pushed, stale, have, marked; /* view: which is open; pushed: Telegram has said something; stale: time to load the view again; have: bytes of the next packet read */
    uint32_t since;                 /* when the view was loaded */
    unsigned char work[512], out[PACKET], in[6 * PACKET], plain[12 * PACKET];
};
#define t (*(struct tg *)((char *)plat_lent() + LENT_MAIL)) /* the text page of web.c stands below */
_Static_assert(LENT_MAIL + sizeof(struct tg) <= PLAT_LENT, "tg must fit in the lent RAM");

size_t tg_lent(void)
{
    return sizeof(struct tg);
}

size_t tg_ram(void)
{
    return sizeof listed + sizeof listed_n;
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

static void say(const char *s)
{
    term_puts(s);
    term_putc('\n');
}

static void set_clock(uint32_t now)
{
    t.server_time = now;
    t.at_ms = plat_millis();
}

static int randoms(void *p, size_t n)
{
    return plat_random(p, n) == PLAT_OK || fail("no random numbers");
}

static int new_session(void)
{
    t.sent = 0;
    t.last_id = 0;
    t.unsaid = 0;
    memset(t.seen, 0, sizeof t.seen);
    return randoms(t.session, 8);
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
        if (!t.view && plat_poll_byte() == 3) /* in a view the keys are its own */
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
    int have = t.have;
    t.have = 0;
    if (!receive(t.in + have, 4 - (size_t)have, start))
        return 0;
    size_t n = (size_t)load(t.in, 4);
    if (n < 4 || n >= 1 << 24)
        return fail("strange answer");
    if (n > sizeof t.in) { /* the rest is not read: the line is of no use after this */
        t.big = 1;
        return fail("strange answer");
    }
    if (!receive(t.in, n, start))
        return 0;
    if (n == 4) {
        long code = -(long)(int32_t)load(t.in, 4);
        if (code == 404 && t.old)
            return fail("Telegram has lost this sign-in: rm /.tg, then tg login");
        snprintf(t.text, sizeof t.text, "Telegram refused (error %ld)", code);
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
    set_clock(now);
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
            return new_session();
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

/* Sends the message in t.out, encrypted, and leaves it there. counts: it is a question */
static int send_secret(int counts)
{
    unsigned char hash[32];
    size_t body = t.n - SECRET;
    if (t.why)
        return 0;
    memcpy(t.out + 28, t.salt, 8);
    memcpy(t.out + 36, t.session, 8);
    uint64_t id = new_id();
    store(t.out + 44, id, 8);
    if (counts)
        t.asked = id;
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
    int ok = send_out();
    ige(MBEDTLS_AES_DECRYPT, t.aes_key, t.aes_iv, t.out + 28, t.n - 28);
    t.n = SECRET + body;
    return ok;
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
        t.got_count = get32();
        size_t len = get32(), left = (size_t)(t.end - t.p);
        if (!ours || !(number & 1) || len % 4 || len > left || left - len < 12 || left - len > 1024)
            return fail("strange answer");
        t.end = t.p + len;
        if (t.old == 1) { /* the first answer: its time is the right one, the clock here may not be */
            set_clock((uint32_t)(number >> 32));
            t.old = 2;
        }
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
        t.seen[oldest] = t.got = number;
        return 1;
    }
}

static void hang_up(void)
{
    if (t.open)
        plat_tcp_close();
    t.open = 0;
}

/* Connects to Telegram's server t.dc */
static int reach(void)
{
    static const char *const hosts[] = { "149.154.175.50", "149.154.167.51", "149.154.175.100", "149.154.167.91", "149.154.171.5" };
    if (t.dc < 1 || t.dc > 5)
        return fail("strange answer");
    const char *host = hosts[t.dc - 1];
    int port = 443;
    memcpy(t.rsa, server_key, 256);
#ifdef ASK_TEST /* the servers of the tests, a line each: address, port, number, key; never in what goes on the board */
    host = "127.0.0.1", port = 1; /* no line for it: no answer, so a test never reaches Telegram */
    char name[64];
    long n = fs_slurp("/.tg_server", (char *)t.in, sizeof t.in - 1);
    t.in[n > 0 ? n : 0] = '\0';
    for (char *line = (char *)t.in; line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        int dc = 0, at = 0, to = 0;
        if (sscanf(line, "%63s %d %d %n", name, &to, &dc, &at) != 3 || dc != t.dc)
            continue;
        host = name;
        port = to;
        for (int i = 0; i < 256; i++) {
            unsigned v = 0;
            sscanf(line + at + 2 * i, "%2x", &v);
            t.rsa[i] = (unsigned char)v;
        }
        break;
    }
#endif
    int r = plat_tcp_open(host, port);
    if (r != PLAT_OK)
        return fail(r == PLAT_ENODEV ? "no network (see wifi)" : "no answer");
    t.open = 1;
    return plat_tcp_send("\xee\xee\xee\xee", 4) == PLAT_OK || fail("connection lost"); /* each packet: length, bytes */
}

/* ---- questions and answers ---- */

static int packed(void *arg)
{
    (void)arg;
    return t.p < t.end ? *t.p++ : -1;
}

/* Telegram may pack any answer: t.p to t.end is then what was in it. */
static void unpack(void)
{
    t.z.out = t.plain;
    t.z.size = sizeof t.plain;
    t.z.next = packed;
    if (!inflate_gzip(&t.z)) {
        t.bad = 1;
        t.big = t.z.n + 258 >= t.z.size; /* 258: the longest single step of the packing */
    }
    t.p = t.plain;
    t.end = t.plain + t.z.n;
}

/* Text from the server for the screen: only plain letters */
static void plain_text(char *to, size_t size, const unsigned char *p, size_t n)
{
    size_t i = 0;
    for (; i < n && i + 1 < size; i++)
        to[i] = p[i] >= 32 && p[i] < 127 ? (char)p[i] : '?';
    to[i] = '\0';
}

/* Reads one message, or several in one. The kind of the answer to our question, which is then t.p to t.end, or 0 */
static uint32_t answers(void)
{
    unsigned char *end = t.end, *from = NULL, *to = NULL;
    uint32_t found = 0, count = t.got_count, n;
    uint64_t id = t.got;
    size_t len;
    int left = 1, inside = 0;
    while (left-- > 0 && !t.bad) {
        if (inside) {
            id = get64();
            count = get32();
            n = get32();
            if (t.bad || n > (size_t)(end - t.p))
                return fail("strange answer");
            t.end = t.p + n;
        }
        unsigned char *stop = t.end;
        uint32_t kind = get32();
        if (kind == 0x73f1f8dc && !inside) { /* msg_container */
            left = (int)(get32() & 0xffff);
            inside = 1;
            continue;
        }
        if (count & 1 && t.unsaid < ACKS)
            t.ack[t.unsaid++] = id;
        t.pushed |= kind == 0x74ae4240 || kind == 0x725b04c3 || kind == 0x78d4dec1 || kind == 0x313bc7f8 || kind == 0x4d6deea5 ||
                    kind == 0x9015e101 || kind == 0xe317af7e || (kind == 0x3072cfa1 && !inside); /* something new */
        if (kind == 0x9ec20908) { /* new_session_created */
            get(16);
            memcpy(t.salt, get(8), 8);
        } else if (kind == 0xedab447b) { /* bad_server_salt: once more, with this one */
            t.again |= get64() == t.asked;
            get(8);
            memcpy(t.salt, get(8), 8);
        } else if (kind == 0xa7eff811 && get64() == t.asked) { /* bad_msg_notification */
            get(4);
            n = get32();
            if (n != 16 && n != 17) {
                snprintf(t.text, sizeof t.text, "Telegram refused a message (error %u)", (unsigned)n);
                return fail(t.text);
            }
            if (!new_session()) /* our clock was wrong, this message has set it: once more */
                return 0;
            t.again = 1;
        } else if (kind == 0xf35c6d01 && get64() == t.asked) { /* rpc_result */
            n = get32();
            if (n == 0x3072cfa1) { /* gzip_packed */
                unsigned char *p = get_text(&len);
                if (!t.bad) {
                    t.p = p;
                    t.end = p + len;
                    unpack();
                }
                n = get32();
            }
            if (n == 0x2144ca19) { /* rpc_error */
                t.code = (int)get32();
                unsigned char *p = get_text(&len);
                plain_text(t.error, sizeof t.error, p, len);
                if (!len)
                    return fail("strange answer");
            } else {
                found = n;
                from = t.p;
                to = t.end;
            }
        }
        t.p = stop;
        t.end = end;
    }
    if (t.bad)
        return fail("strange answer");
    t.p = from;
    t.end = to;
    return found;
}

/* The start of a question: who we are goes with each one, so that any of them can be the first */
static void begin(uint32_t method)
{
    t.n = SECRET;
    put32(0xda9b0d0d); /* invokeWithLayer: the version of Telegram's messages that is spoken here */
    put32(225);
    put32(0xc1cd5ea9); /* initConnection */
    put32(0);
    put32(t.api_id);
    put_text("Raspberry Pi Pico 2 W", 21);
    put_text("picoos", 6);
    put_text("1", 1);
    put_text("en", 2);
    put_text("", 0);
    put_text("en", 2);
    put32(method);
}

static void put_string(const char *s)
{
    put_text(s, strlen(s));
}

/* Sends the question in t.out, on a new connection if there is none. The kind of the answer, or 0: then t.error is
 * what Telegram says is wrong with it, or t.why what went wrong here */
static uint32_t call(void)
{
    t.error[0] = '\0';
    for (int tries = 0; tries < 5; tries++) {
        t.again = 0;
        if (t.why || (!t.open && !reach()) || !send_secret(1))
            return 0;
        unsigned start = plat_millis();
        while (!t.again) {
            if (!receive_secret())
                return 0;
            uint32_t kind = answers();
            if (t.why)
                return 0;
            if (kind || t.error[0]) {
                t.n = SECRET;
                put32(0x62d6b459); /* msgs_ack: these came, do not send them again */
                put32(0x1cb5c415);
                put32((uint32_t)t.unsaid);
                for (int i = 0; i < t.unsaid; i++)
                    put64(t.ack[i]);
                if (t.unsaid && !send_secret(0))
                    t.why = NULL; /* the answer is here, that is what counts */
                t.unsaid = 0;
                return kind;
            }
            if (plat_millis() - start > SLOW_MS)
                return fail("no answer");
        }
    }
    return fail("Telegram refused a message");
}

/* Telegram's word for what is wrong, as a sentence */
static void explain(void)
{
    static const char *const words[][2] = {
        { "PHONE_CODE_INVALID", "wrong code" },
        { "PHONE_CODE_EXPIRED", "that code is too old, type: tg login" },
        { "PASSWORD_HASH_INVALID", "wrong password" },
        { "PHONE_NUMBER_INVALID", "that is not a phone number Telegram knows (it starts with the country, like +34)" },
        { "PHONE_NUMBER_BANNED", "Telegram has closed the account of this number" },
        { "PHONE_NUMBER_FLOOD", "too many tries with this number, wait a day" },
        { "PHONE_PASSWORD_FLOOD", "too many tries with this number, wait a day" },
        { "API_ID_INVALID", "Telegram does not know this api id and hash" },
        { "CHAT_WRITE_FORBIDDEN", "you may not write here" },
        { "CHAT_SEND_PLAIN_FORBIDDEN", "you may not write here" },
        { "CHAT_RESTRICTED", "you may not write here" },
        { "USER_BANNED_IN_CHANNEL", "Telegram does not let you write in groups for now" },
        { "CHAT_ADMIN_REQUIRED", "only admins may do that" },
        { "USER_IS_BLOCKED", "they have blocked you" },
        { "YOU_BLOCKED_USER", "you have blocked them: unblock them in the app" },
        { "CHANNEL_PRIVATE", "this group or channel is closed to you" },
        { "INPUT_USER_DEACTIVATED", "that account is deleted" },
        { "PRIVACY_PREMIUM_REQUIRED", "they take messages only from contacts and Premium" },
        { "PEER_FLOOD", "Telegram holds you back for now: too many messages to strangers" },
        { "MESSAGE_TOO_LONG", "the message is too long" },
    };
    unsigned wait;
    if (t.why || !t.error[0])
        return;
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (!strcmp(t.error, words[i][0]))
            t.why = words[i][1];
    if (t.why)
        return;
    if (sscanf(t.error, "SLOWMODE_WAIT_%u", &wait) == 1) {
        snprintf(t.text, sizeof t.text, "slow mode: wait %u s", wait);
        t.why = t.text;
        return;
    }
    if (sscanf(t.error, "FLOOD_WAIT_%u", &wait) == 1)
        snprintf(t.text, sizeof t.text, "too many tries, wait %u minutes", wait / 60 + 1);
    else
        snprintf(t.text, sizeof t.text, "Telegram says %s", t.error);
    t.why = t.text;
}

/* ---- the second password: Telegram never gets it, only a proof (SRP, core.telegram.org/api/srp) ---- */

/* SHA-256 of salt, data, salt */
static void salted(unsigned char hash[32], const void *data, size_t n, const unsigned char *salt, size_t salt_n)
{
    t.n = 0;
    put(salt, salt_n);
    put(data, n);
    put(salt, salt_n);
    sha256(hash, t.out, t.n, "", 0);
}

/* PBKDF2 with HMAC-SHA-512, 100000 rounds: made slow on purpose, so that guessing is slow too */
static int stretch(unsigned char out[64], const unsigned char key[32], const unsigned char *salt, size_t salt_n)
{
    unsigned char pad[128], u[64];
    mbedtls_sha512_context c;
    for (int side = 0; side < 2; side++) { /* the start of both halves is the same in each round */
        memset(pad, side ? 0x5c : 0x36, sizeof pad);
        for (int i = 0; i < 32; i++)
            pad[i] ^= key[i];
        mbedtls_sha512_init(&t.half[side]);
        mbedtls_sha512_starts(&t.half[side], 0);
        mbedtls_sha512_update(&t.half[side], pad, sizeof pad);
    }
    mbedtls_sha512_init(&c);
    memset(out, 0, 64);
    for (int round = 0; round < 100000 && !t.why; round++) {
        mbedtls_sha512_clone(&c, &t.half[0]);
        if (round)
            mbedtls_sha512_update(&c, u, 64);
        else {
            mbedtls_sha512_update(&c, salt, salt_n);
            mbedtls_sha512_update(&c, (const unsigned char *)"\0\0\0\1", 4);
        }
        mbedtls_sha512_finish(&c, u);
        mbedtls_sha512_clone(&c, &t.half[1]);
        mbedtls_sha512_update(&c, u, 64);
        mbedtls_sha512_finish(&c, u);
        for (int i = 0; i < 64; i++)
            out[i] ^= u[i];
        if (round % 1000 == 0 && plat_poll_byte() == 3)
            fail("stopped");
    }
    mbedtls_sha512_free(&c);
    mbedtls_platform_zeroize(pad, sizeof pad);
    mbedtls_platform_zeroize(u, sizeof u);
    return !t.why;
}

/* t.pass and the server's numbers to t.ours (our half) and proof */
static int prove(unsigned char proof[32], const struct lock *l)
{
    unsigned char x[32], k[32], u[32], long_x[64];
    salted(x, t.pass, strlen(t.pass), l->salt1, l->n1);
    salted(x, x, 32, l->salt2, l->n2);
    if (!stretch(long_x, x, l->salt1, l->n1))
        return 0;
    salted(x, long_x, 64, l->salt2, l->n2);

    unsigned char g[256] = { 0 };
    g[255] = (unsigned char)l->g;
    sha256(k, dh_prime, 256, g, 256);
    if (!randoms(t.work, 256))
        return 0;
    mbedtls_mpi p, a, b, e, v, n;
    mbedtls_mpi_init(&p), mbedtls_mpi_init(&a), mbedtls_mpi_init(&b);
    mbedtls_mpi_init(&e), mbedtls_mpi_init(&v), mbedtls_mpi_init(&n);
    int r = mbedtls_mpi_read_binary(&p, dh_prime, 256) | mbedtls_mpi_read_binary(&b, l->half, l->half_n) |
            mbedtls_mpi_read_binary(&e, t.work, 256) | mbedtls_mpi_lset(&n, (int)l->g);
    if (!r && !in_range(&b, &p))
        fail("unsafe answer from the server");
    if (!t.why && !r)
        r = mbedtls_mpi_write_binary(&b, t.theirs, 256) | mbedtls_mpi_exp_mod(&a, &n, &e, &p, NULL);
    if (!t.why && !r && !in_range(&a, &p))
        fail("bad luck, try again");
    if (!t.why && !r) {
        r = mbedtls_mpi_write_binary(&a, t.ours, 256);
        sha256(u, t.ours, 256, t.theirs, 256);
        /* theirs - k * g^x, to the power of (our secret + u * x) */
        r |= mbedtls_mpi_read_binary(&a, x, 32) | mbedtls_mpi_exp_mod(&v, &n, &a, &p, NULL);
        r |= mbedtls_mpi_read_binary(&n, k, 32) | mbedtls_mpi_mul_mpi(&v, &v, &n) | mbedtls_mpi_sub_mpi(&b, &b, &v) |
             mbedtls_mpi_mod_mpi(&b, &b, &p);
        r |= mbedtls_mpi_read_binary(&n, u, 32) | mbedtls_mpi_mul_mpi(&a, &a, &n) | mbedtls_mpi_add_mpi(&e, &e, &a);
        if (!r && (!mbedtls_mpi_cmp_int(&b, 0) || !mbedtls_mpi_cmp_int(&n, 0)))
            fail("unsafe answer from the server");
        else
            r |= mbedtls_mpi_exp_mod(&b, &b, &e, &p, NULL) | mbedtls_mpi_write_binary(&b, t.work, 256);
    }
    mbedtls_mpi_free(&p), mbedtls_mpi_free(&a), mbedtls_mpi_free(&b);
    mbedtls_mpi_free(&e), mbedtls_mpi_free(&v), mbedtls_mpi_free(&n);
    if (r)
        fail("not enough memory");
    if (!t.why) {
        sha256(k, t.work, 256, "", 0);
        sha256(u, dh_prime, 256, "", 0);
        sha256(proof, g, 256, "", 0);
        for (int i = 0; i < 32; i++)
            u[i] ^= proof[i];
        t.n = 0;
        put(u, 32);
        sha256(u, l->salt1, l->n1, "", 0);
        put(u, 32);
        sha256(u, l->salt2, l->n2, "", 0);
        put(u, 32);
        put(t.ours, 256);
        put(t.theirs, 256);
        put(k, 32);
        sha256(proof, t.out, t.n, "", 0);
    }
    mbedtls_platform_zeroize(x, sizeof x);
    mbedtls_platform_zeroize(k, sizeof k);
    mbedtls_platform_zeroize(long_x, sizeof long_x);
    return !t.why;
}

/* Asks for the second password until it is right. The kind of Telegram's answer, 0: no */
static uint32_t second_password(void)
{
    struct lock l;
    unsigned char proof[32];
    size_t n, prime_n;
    for (int tries = 0; tries < 3; tries++) {
        begin(0x548a30f5); /* account.getPassword */
        uint32_t kind = call();
        if (!kind)
            return 0;
        uint32_t flags = get32();
        if (kind != 0x957b50fb || !(flags & 4))
            return fail("strange answer");
        kind = get32();
        l.salt1 = get_text(&l.n1);
        l.salt2 = get_text(&l.n2);
        l.g = get32();
        unsigned char *prime = get_text(&prime_n);
        int known = !t.bad && kind == 0x3a912d4a && prime_n == 256 && !memcmp(prime, dh_prime, 256);
        if (!known || (l.g != 3 && l.g != 4 && l.g != 7)) /* as in make_key() */
            return fail("the server has new numbers, picoos must be updated");
        l.half = get_text(&l.half_n);
        l.id = get64();
        unsigned char *hint = flags & 8 ? get_text(&n) : (n = 0, NULL);
        if (t.bad || !l.half_n || l.half_n > 256 || l.n1 > 1024 || l.n2 > 1024)
            return fail("strange answer");
        plain_text(t.text, sizeof t.text, hint, n);
        if (t.text[0]) {
            term_puts("your hint: ");
            say(t.text);
        }
        hang_up();
        int typed = term_line("your Telegram password (not shown): ", t.pass, sizeof t.pass, 1);
        if (typed <= 0)
            return typed == -2 ? fail("that is too long for a password") : 0;
        say("checking (this takes some seconds)...");
        term_flush();
        if (!prove(proof, &l))
            return 0;
        begin(0xd18b4d16); /* auth.checkPassword */
        put32(0xd27ff082);
        put64(l.id);
        put_text(t.ours, 256);
        put_text(proof, 32);
        kind = call();
        if (kind || strcmp(t.error, "PASSWORD_HASH_INVALID"))
            return kind;
        if (tries < 2)
            say("wrong password");
    }
    return 0;
}

/* ---- signing in ---- */

/* Says where the code went and asks for it until it is right. The kind of Telegram's answer, 0: no */
static uint32_t ask_code(void)
{
    size_t n;
    int mail = 0;
    get32();
    uint32_t kind = get32();
    const char *where = "Telegram sent a code to your other Telegram apps";
    if (kind == 0x3dbb5986)
        get(4);
    else if (kind == 0xc000bba2 || kind == 0x5353e5a7) {
        where = kind == 0xc000bba2 ? "Telegram sent a code by SMS" : "Telegram calls you and says a code";
        get(4);
    } else if (kind == 0xa416ac81 || kind == 0xb37794af) {
        where = "Telegram sent words by SMS: they are the code";
        if (get32() & 1)
            get_text(&n);
    } else if (kind == 0xd9565c39) {
        where = "the code is on fragment.com";
        get_text(&n);
        get(4);
    } else if (kind == 0xf450f59b) {
        where = "Telegram sent a code to your mail";
        mail = 1;
        uint32_t flags = get32();
        get_text(&n);
        get(4);
        get(flags & 8 ? 4 : 0);
        get(flags & 16 ? 4 : 0);
    } else if (kind == 0xa5491dea)
        return fail("Telegram wants your mail address first: sign in once on a phone");
    else
        return fail("Telegram sent the code in a way that picoos does not know");
    unsigned char *hash = get_text(&n);
    if (t.bad || !n || n >= sizeof t.code_hash)
        return fail("strange answer");
    memcpy(t.code_hash, hash, n);
    say(where);
    for (int tries = 0; tries < 3; tries++) {
        hang_up(); /* it may take minutes */
        if (term_line("the code: ", t.typed, sizeof t.typed, 0) <= 0)
            return 0;
        begin(0x8d52a951); /* auth.signIn */
        put32(mail ? 2 : 1);
        put_string(t.phone);
        put_string(t.code_hash);
        if (mail)
            put32(0x922e55a9); /* emailVerificationCode */
        put_string(t.typed);
        kind = call();
        if (kind || strcmp(t.error, "PHONE_CODE_INVALID"))
            return kind;
        if (tries < 2)
            say("wrong code");
    }
    return 0;
}

static int new_key(int dc)
{
    hang_up();
    t.dc = dc;
    set_clock((uint32_t)plat_time());
    return reach() && make_key();
}

static uint32_t send_code(void)
{
    for (int moves = 0; moves < 3; moves++) {
        begin(0xa677244f); /* auth.sendCode */
        put_string(t.phone);
        put32(t.api_id);
        put_string(t.api_hash);
        put32(0xad253d78); /* codeSettings: none */
        put32(0);
        uint32_t kind = call();
        const char *to = strstr(t.error, "_MIGRATE_"); /* the account lives on another server */
        if (kind || !to)
            return kind;
        if (to[9] < '1' || to[9] > '5' || to[10])
            return 0;
        if (!new_key(to[9] - '0'))
            return 0;
    }
    return fail("Telegram sends us from server to server");
}

static void log_out(void)
{
    begin(0x3e72ba19);
    if (call() != 0xc3a2835f && !t.error[0])
        fail("strange answer");
}

static void login(void)
{
    say("make an api id and hash once at my.telegram.org\n(API development tools), signed in as yourself");
    if (term_line("api id: ", t.typed, sizeof t.typed, 0) <= 0)
        return;
    size_t n = strspn(t.typed, "0123456789");
    if (t.typed[n] || n > 9 || !(t.api_id = (uint32_t)atol(t.typed))) {
        fail("the api id is a number");
        return;
    }
    if (term_line("api hash: ", t.api_hash, sizeof t.api_hash, 0) <= 0)
        return;
    if (strlen(t.api_hash) != 32 || t.api_hash[strspn(t.api_hash, "0123456789abcdef")]) {
        fail("the api hash is 32 letters (a to f) and digits");
        return;
    }
    if (term_line("your phone, with the country (+34...): ", t.typed, sizeof t.typed, 0) <= 0)
        return;
    n = 0;
    for (const char *s = t.typed; *s && n + 1 < sizeof t.phone; s++)
        if (*s >= '0' && *s <= '9')
            t.phone[n++] = *s;
    if (n < 7) {
        fail("that is not a phone number");
        return;
    }
    say("connecting to Telegram...");
    term_flush();
    unsigned start = plat_millis();
    if (!new_key(2))
        return;
    unsigned ms = plat_millis() - start;
    snprintf(t.text, sizeof t.text, "secure connection made in %u.%u s", ms / 1000, ms / 100 % 10);
    say(t.text);
    term_flush();

    uint32_t kind = send_code();
    if (kind == 0x5e002502) /* auth.sentCode */
        kind = ask_code();
    else if (kind == 0x2390fe44) /* auth.sentCodeSuccess: no code is needed */
        kind = get32();
    else if (kind == 0xf8827ebf)
        fail("Telegram wants money for a code to this number: sign in on a phone first");
    if (!kind && !strcmp(t.error, "SESSION_PASSWORD_NEEDED"))
        kind = second_password();
    if (kind == 0x44747e9a)
        fail("this number has no Telegram account: make it on a phone first");
    else if (kind && kind != 0x2ea2c0d4)
        fail("strange answer");
    if (!kind || t.why)
        return;
    t.n = 0;
    put(MAGIC, 4);
    put32((uint32_t)t.dc);
    put32(t.api_id);
    put(t.key, 256);
    int r = fs_save(ACCOUNT, t.out, t.n);
    if (r != PLAT_OK) { /* no key here, so no sign-in there */
        log_out();
        t.why = fs_error(r);
        return;
    }
    say("signed in. The key is in /.tg, not encrypted: tg logout ends it");
}

/* The key of the last sign-in */
static int remember(void)
{
    unsigned char hash[20];
    long n = fs_slurp(ACCOUNT, (char *)t.out, 269);
    if (n < 0)
        return 0;
    if (n != 268 || memcmp(t.out, MAGIC, 4))
        return fail("/.tg is damaged: rm /.tg, then tg login");
    t.dc = t.out[4];
    t.api_id = (uint32_t)load(t.out + 8, 4);
    memcpy(t.key, t.out + 12, 256);
    sha1(hash, t.key, 256, "", 0);
    memcpy(t.key_id, hash + 12, 8);
    set_clock((uint32_t)plat_time());
    t.old = 1;
    return new_session();
}

/* ---- reading answers: tg_table.h says what is in each kind of object, so that all of it can be stepped over ---- */

enum { SKIP, TEXT, OBJECT, FLAGS, WORDS_OF, TEXTS, OBJECTS, END, IF }; /* the same in tools/tl.py */

static void enter(struct frame *f) /* an object starts at t.p */
{
    uint32_t id = get32();
    int low = 0, high = TG_KINDS;
    while (low < high) {
        int mid = (low + high) / 2;
        if (tg_ids[mid] < id)
            low = mid + 1;
        else
            high = mid;
    }
    if (low == TG_KINDS || tg_ids[low] != id) {
        t.unknown |= !t.bad;
        t.bad = 1;
    } else
        f->op = tg_at[low], f->left = 0, f->nflags = 0;
}

static void skip(void) /* steps over the object at t.p, whatever it is */
{
    struct frame *f = t.deep;
    size_t len;
    enter(f);
    while (!t.bad) {
        if (f->left) {
            f->left--;
            if (++f == t.deep + DEEP)
                t.bad = 1;
            else
                enter(f);
            continue;
        }
        unsigned op = tg_ops[f->op++], what = op & 7;
        if (op == END) {
            if (f == t.deep)
                return;
            f--;
            continue;
        }
        if (op & IF) {
            unsigned when = tg_ops[f->op++];
            if (!(f->flags[when >> 5] >> (when & 31) & 1))
                continue;
        }
        uint32_t n = 1;
        if (what >= WORDS_OF) {
            if (get32() != 0x1cb5c415)
                t.bad = 1;
            n = get32();
            if (n > (size_t)(t.end - t.p) / 4)
                t.bad = 1;
            if (t.bad)
                return;
        }
        if (what == FLAGS)
            f->flags[f->nflags++] = get32();
        else if (what == OBJECT || what == OBJECTS)
            f->left = n;
        else if (what == SKIP || what == WORDS_OF)
            get(4 * n * (op >> 4));
        else
            while (n-- && !t.bad)
                get_text(&len);
    }
}

/* Steps over a list of objects and notes where they start (m NULL: does not) */
static void each(struct many *m)
{
    if (get32() != 0x1cb5c415)
        t.bad = 1;
    uint32_t n = get32();
    if (m)
        m->n = 0;
    while (n-- && !t.bad) {
        if (m && m->n < MARKS)
            m->at[m->n++] = (uint16_t)(t.p - t.base);
        skip();
    }
}

static void seek(uint16_t at)
{
    t.p = t.base + at;
}

static struct peer get_peer(void)
{
    uint32_t id = get32();
    struct peer p = { .kind = id == 0x59511722 ? USER : id == 0x36c6019a ? CHAT : id == 0xa2a5371e ? CHANNEL : NOBODY };
    p.id = get64();
    return p;
}

static int same(const struct peer *a, const struct peer *b)
{
    return a->kind == b->kind && a->id == b->id;
}

static void put_peer(const struct peer *p)
{
    put32(p->kind == USER ? 0xdde8a54c : p->kind == CHAT ? 0x35a95cb9 : p->kind == CHANNEL ? 0x27bcbbfc : 0x7f3b18ea);
    if (p->kind)
        put64(p->id);
    if (p->kind == USER || p->kind == CHANNEL)
        put64(p->hash);
}

/* A text from Telegram as the screen can show it: the font's letters, never a control byte; lines: new lines stay */
static size_t screen_text(char *to, size_t size, const unsigned char *p, size_t n, int lines)
{
    size_t used = 0;
    for (size_t i = 0; i < n;) {
        unsigned u = p[i++];
        if (u >= 0x80) {
            int more = u >= 0xF0 ? 3 : u >= 0xE0 ? 2 : u >= 0xC0 ? 1 : 0;
            u = more ? u & (0x3F >> more) : '?';
            while (more-- && i < n && (p[i] & 0xC0) == 0x80)
                u = u << 6 | (p[i++] & 63);
            if (u < 0x80)
                u = '?';
        }
        const char *s = u == '\n' ? (lines ? "\n" : " ") : u == '\t' || u == '\r' ? " " : term_ascii(u);
        size_t k = strlen(s);
        if (used + k >= size)
            break;
        memcpy(to + used, s, k);
        used += k;
    }
    to[used] = '\0';
    return used;
}

/* The next text of the answer, for the screen */
static size_t word(char *to, size_t size)
{
    size_t n;
    unsigned char *p = get_text(&n);
    return screen_text(to, size, p, n, 0);
}

/* The name of p, and its hash into p. Its @name too where one is wanted. What the answer says about it: its flags */
static uint32_t who(struct peer *p, char *name, size_t size, char *at, size_t at_size)
{
    struct many *m = p->kind == USER ? &t.users : &t.chats;
    unsigned char *back = t.p;
    uint32_t flags = 0;
    snprintf(name, size, "%s", p->kind == USER ? "deleted account" : "?");
    if (at)
        at[0] = '\0';
    for (int i = 0; i < m->n; i++) {
        seek(m->at[i]);
        uint32_t kind = get32(), has = 0;
        if (p->kind == USER && kind == 0x31774388) { /* user */
            has = get32();
            get32();
            if (get64() != p->id)
                continue;
            flags = has;
            p->hash = has & 1 ? get64() : 0;
            size_t n = has & 2 ? word(name, size) : 0;
            if (has & 4) {
                if (n && n + 2 < size)
                    name[n++] = ' ';
                n += word(name + n, size - n);
            }
            if (has & 8 && at && at_size > 1) {
                at[0] = '@';
                word(at + 1, at_size - 1);
            }
            if (has & 1 << 13 || !n)
                snprintf(name, size, "deleted account");
            if (has & 1 << 10)
                snprintf(name, size, "Saved messages");
        } else if (p->kind == CHAT && (kind == 0x41cbf256 || kind == 0x6592a1a7)) { /* chat, chatForbidden */
            if (kind == 0x41cbf256)
                get32();
            if (get64() != p->id)
                continue;
            word(name, size);
        } else if (p->kind == CHANNEL && (kind == 0x1c32b11c || kind == 0x17d493d5)) { /* channel, channelForbidden */
            has = get32();
            if (kind == 0x1c32b11c)
                get32();
            if (get64() != p->id)
                continue;
            flags = has;
            p->hash = kind == 0x17d493d5 || has & 1 << 13 ? get64() : 0;
            word(name, size);
            if (kind == 0x1c32b11c && has & 1 << 6 && at && at_size > 1) {
                at[0] = '@';
                word(at + 1, at_size - 1);
            }
        } else
            continue;
        break;
    }
    t.p = back;
    return flags;
}

struct message {
    uint32_t kind, flags, date;
    int id;
    struct peer from, to; /* from: NOBODY when it is not said */
    const unsigned char *text, *fwd;
    size_t len;
};

/* The message at t.p. After it t.p stands at its media (flags bit 9), of a service message at its action */
static void read_message(struct message *m)
{
    memset(m, 0, sizeof *m);
    m->kind = get32();
    int service = m->kind == 0x7a800e0a;
    if (m->kind != 0x95ef6f2b && !service)
        return; /* messageEmpty */
    m->flags = get32();
    uint32_t more = service ? 0 : get32();
    m->id = (int)get32();
    if (m->flags & 1 << 8)
        m->from = get_peer();
    if (!service && m->flags & 1u << 29)
        get32();
    if (more & 1 << 12)
        get_text(&m->len);
    m->to = get_peer();
    if (m->flags & 1 << 28)
        get_peer();
    if (!service) {
        if (m->flags & 4) {
            m->fwd = t.p;
            skip();
        }
        if (m->flags & 1 << 11)
            get64();
        if (more & 1)
            get64();
        if (more & 1 << 19)
            get_peer();
    }
    if (m->flags & 8)
        skip(); /* reply_to */
    m->date = get32();
    if (!service)
        m->text = get_text(&m->len);
}

/* "[file a.pdf]" and the like for the document at t.p */
static void document_label(char *to, size_t size, uint32_t media)
{
    char name[48] = "";
    int sticker = 0, video = media & (1 << 6 | 1 << 7), voice = media & 1 << 8, seconds = 0;
    if (get32() == 0x8fd4c4d8) { /* document */
        size_t n;
        uint32_t flags = get32();
        get(16);
        get_text(&n);
        get(4);
        get_text(&n);
        get(8);
        if (flags & 1)
            each(NULL);
        if (flags & 2)
            each(NULL);
        get(4);
        get32();
        for (uint32_t count = get32(); count-- && !t.bad;) {
            unsigned char *at = t.p;
            uint32_t kind = get32();
            if (kind == 0x6319d612)
                sticker = 1;
            else if (kind == 0x43c57c48 || kind == 0x11b58939)
                video = 1;
            else if (kind == 0x9852f9c6) {
                voice |= get32() & 1 << 10;
                seconds = (int)get32();
            } else if (kind == 0x15590068)
                word(name, sizeof name);
            t.p = at;
            skip();
        }
    }
    if (sticker)
        snprintf(to, size, "[sticker]");
    else if (voice)
        snprintf(to, size, "[voice %u:%02u]", (unsigned)seconds / 60, (unsigned)seconds % 60);
    else if (video)
        snprintf(to, size, "[video]");
    else
        snprintf(to, size, name[0] ? "[file %s]" : "[file]", name);
}

/* What a message carries besides its text, from the media at t.p. "" for a link's preview */
static void media_label(char *to, size_t size)
{
    char first[40], last[40];
    size_t n;
    uint32_t kind = get32();
    to[0] = '\0';
    if (kind == 0xe216eb63)
        snprintf(to, size, "[photo]");
    else if (kind == 0x56e0d474 || kind == 0xb940c666 || kind == 0x2ec0533f)
        snprintf(to, size, "[place]");
    else if (kind == 0x70322949) { /* contact */
        get_text(&n);
        word(first, sizeof first);
        word(last, sizeof last);
        snprintf(to, size, "[contact %s%s%s]", first, last[0] ? " " : "", last);
    } else if (kind == 0x773f4e66) { /* poll */
        get32();
        get32();
        get64();
        get32();
        get32();
        word(first, sizeof first);
        snprintf(to, size, "[poll: %s]", first);
    } else if (kind == 0x52d8ccd9) {
        uint32_t flags = get32();
        if (flags & 1)
            document_label(to, size, flags);
        else
            snprintf(to, size, "[file]");
    } else if (kind != 0x3ded6320 && kind != 0xddf10c3b) /* empty, web page */
        snprintf(to, size, "[something this Pico cannot show]");
}

/* What a service message says happened */
static void action_label(char *to, size_t size)
{
    char title[40];
    uint32_t kind = get32();
    const char *what = kind == 0x15cefd00 || kind == 0x031224c3 || kind == 0xebbca3cb ? "joined"
                       : kind == 0xa43f30cc ? "left"
                       : kind == 0x94bd38ed ? "pinned a message"
                       : kind == 0x80e11a7f || kind == 0x7a0d7f42 ? "call"
                       : kind == 0x7fcb13a8 ? "new group photo"
                       : kind == 0xf3f25f76 ? "joined Telegram"
                                            : "[something this Pico cannot show]";
    if (kind == 0xbd47cbad || kind == 0x95d2ac92 || kind == 0xb5a1ce5a) { /* created, new name */
        word(title, sizeof title);
        snprintf(to, size, "%s %s", kind == 0xb5a1ce5a ? "new name:" : "created", title);
    } else
        snprintf(to, size, "%s", what);
}

/* The message in one line, for the list */
static void summary(const struct message *m, char *to, size_t size)
{
    to[0] = '\0';
    if (m->kind == 0x7a800e0a)
        action_label(to, size);
    else if (m->kind == 0x95ef6f2b) {
        size_t n = 0;
        if (m->flags & 1 << 9) {
            media_label(to, size);
            n = strlen(to);
            if (n && m->len && n + 2 < size)
                to[n++] = ' ';
        }
        screen_text(to + n, size - n, m->text, m->len, 0);
    }
}

/* ---- the list of chats ---- */

/* Sends what build(limit) puts into t.out and returns the kind of the answer, at t.base, or 0. A line that had broken
 * is opened again, and an answer too long for the Pico is asked for again with half as much. */
static uint32_t fetch(void (*build)(int limit), int limit)
{
    for (int again = t.open;;) {
        build(limit);
        uint32_t kind = call();
        if (kind) {
            t.base = t.p;
            return kind;
        }
        if (t.big && limit > 1)
            limit /= 2;
        else if (again && t.why && strcmp(t.why, "stopped"))
            again = 0;
        else {
            if (t.big)
                t.why = "the answer is too long for this Pico";
            return 0;
        }
        t.why = NULL;
        t.big = 0;
        hang_up();
        if (!new_session())
            return 0;
    }
}

static void ask_dialogs(int limit)
{
    const struct cursor *from = &t.pages[t.page];
    begin(0xa0f4cb4f); /* messages.getDialogs */
    put32(2 | (t.page > 0)); /* folder 0: not the archive; after page 1, without the pinned ones */
    put32(0);
    put32(from->date);
    put32((uint32_t)from->id);
    put_peer(&from->peer);
    put32((uint32_t)limit);
    put64(0);
}

static void ask_found(int limit)
{
    begin(0x11f812d8); /* contacts.search */
    put_string(t.words);
    put32((uint32_t)limit);
}

static int page_size(void)
{
    int rows, cols;
    plat_screen_size(&rows, &cols);
    return rows - 1 < LISTED ? rows - 1 : LISTED;
}

/* "14:05" today, else "24 Dec" */
static void when(uint32_t date, char *to, size_t size)
{
    char day[16], today[16];
    long long at = clock_local(date, day, sizeof day);
    clock_local((long long)t.server_time + (plat_millis() - t.at_ms) / 1000, today, sizeof today);
    if (strcmp(day, today))
        snprintf(to, size, "%s", day);
    else
        snprintf(to, size, "%02d:%02d", (int)(at % 86400 / 3600), (int)(at % 3600 / 60));
}

/* A row of the list. The name takes 16 characters, not bytes */
static void put_row(int i, char mark, const char *time, const char *name, const char *from, const char *text)
{
    int n = (int)term_bytes(name, strlen(name), 16), pad = 16 - (int)term_columns(name, (size_t)n);
    snprintf(t.row[i], ROW, "%2d%c %-6s %.*s%*s %s%s", i + 1, mark, time, n, name, pad, "", from, text);
}

/* One row from the dialog at t.p. 0: not a chat (the archive's folder) */
static int row_of_dialog(int i)
{
    if (get32() != 0xfc89f7f3)
        return 0;
    uint32_t flags = get32();
    struct peer p = get_peer();
    int top = (int)get32();
    get(8);
    uint32_t unread = get32();
    char name[40], from[24] = "", text[ROW] = "", time[16] = "";
    uint32_t about = who(&p, name, sizeof name, NULL, 0);
    for (int k = 0; k < t.messages.n; k++) {
        struct message m;
        seek(t.messages.at[k]);
        read_message(&m);
        if (m.id != top || !same(&m.to, &p))
            continue;
        summary(&m, text, sizeof text);
        when(m.date, time, sizeof time);
        if (m.flags & 2)
            snprintf(from, sizeof from, "me: ");
        else if (m.from.kind && (p.kind == CHAT || (p.kind == CHANNEL && about & 1 << 8))) { /* a group */
            who(&m.from, from, sizeof from - 2, NULL, 0);
            strcat(from, ": ");
        }
        t.next.date = m.date; /* the next page starts after the last one; the pinned ones stand above it */
        t.next.id = m.id;
        t.next.peer = p;
        break;
    }
    t.peers[i] = p;
    put_row(i, unread || flags & 8 ? '*' : ' ', time, name, from, text);
    return 1;
}

/* The list, or what a search found, into the rows. 0: no, t.why or t.error says why; the old rows stay */
static int load_list(void)
{
    int limit = page_size(), rows = 0;
    t.since = plat_millis();
    t.pushed = 0;
    uint32_t kind = fetch(t.found ? ask_found : ask_dialogs, limit);
    if (!kind)
        return 0;
    struct many mine;
    if (t.found) {
        if (kind != 0xb3134d9d)
            return fail("strange answer");
        each(&mine);
        each(&t.dialogs);
    } else {
        if (kind == 0x71e094f3) /* dialogsSlice */
            get32();
        else if (kind != 0x15ba6c40)
            return fail("strange answer");
        each(&t.dialogs);
        each(&t.messages);
    }
    each(&t.chats);
    each(&t.users);
    if (t.bad)
        return fail(t.unknown ? "Telegram sent something new: picoos needs an update" : "strange answer");
    t.next = t.pages[t.page];
    if (t.found) {
        struct many *lists[] = { &mine, &t.dialogs }; /* my own first, then the rest of Telegram */
        for (int l = 0; l < 2; l++)
            for (int k = 0; k < lists[l]->n && rows < limit; k++) {
                seek(lists[l]->at[k]);
                struct peer p = get_peer();
                char name[40], at[40];
                who(&p, name, sizeof name, at, sizeof at);
                t.peers[rows] = p;
                put_row(rows, ' ', "", name, "", at);
                rows++;
            }
    } else {
        for (int k = 0; k < t.dialogs.n && rows < limit; k++) {
            seek(t.dialogs.at[k]);
            rows += row_of_dialog(rows);
        }
    }
    if (t.bad)
        return fail("strange answer");
    t.rows = rows;
    t.more = !t.found && kind == 0x71e094f3 && t.dialogs.n >= limit / 2;
    t.sel = 0;
    memcpy(listed, t.peers, sizeof listed);
    listed_n = rows;
    return 1;
}

static void go(int row, int col)
{
    char seq[24];
    snprintf(seq, sizeof seq, "\x1b[%d;%dH", row, col);
    term_puts(seq);
}

/* The status row at the bottom: what went wrong, else the title and the keys */
static void status(int row, int cols, const char *keys)
{
    char line[128];
    snprintf(line, sizeof line, "%s", t.note[0] ? t.note : keys);
    term_cut(line, (size_t)cols - 1);
    go(row, 1);
    term_puts("\x1b[7m");
    term_text(line);
    term_puts("\x1b[0m");
}

static void show_list(void)
{
    int rows, cols;
    plat_screen_size(&rows, &cols);
    term_puts("\x1b[?25l\x1b[H\x1b[2J");
    for (int i = 0; i < t.rows; i++) {
        char line[ROW];
        snprintf(line, sizeof line, "%s", t.row[i]);
        term_cut(line, (size_t)cols - 1);
        go(i + 1, 1);
        term_puts(i == t.sel ? "\x1b[7m" : "");
        term_text(line);
        term_puts("\x1b[0m");
    }
    status(rows, cols, !t.rows ? (t.found ? "nobody found  b back  q quit" : "no chats  r reload  q quit")
                       : t.found ? "Telegram search  Enter open  / again  b back  q quit"
                                 : "Telegram  Enter open  n p older newer  / search  r again  q quit");
    term_flush();
}

/* What went wrong since the last key, for the status row */
static void note_error(void)
{
    explain();
    if (t.why)
        snprintf(t.note, sizeof t.note, "%s", t.why);
    t.why = NULL;
    t.error[0] = '\0';
    t.unknown = 0;
}

/* ---- one chat: its text is a page of web.c, the line being typed stands under it ---- */

enum { LATEST, OLDER, NEWER };

static void ask_history(int limit)
{
    begin(0x4423e6c5); /* messages.getHistory */
    put_peer(&t.chat);
    put32((uint32_t)(t.dir == OLDER ? t.first : t.dir == NEWER ? t.last : 0));
    put32(0);
    put32((uint32_t)(t.dir == NEWER ? -limit : 0));
    put32((uint32_t)limit);
    put32(0);
    put32((uint32_t)(t.dir == NEWER ? t.last : 0));
    put64(0);
}

static void ask_read(int limit)
{
    (void)limit;
    if (t.chat.kind == CHANNEL) {
        begin(0xcc104937); /* channels.readHistory */
        put32(0xf35aec28); /* inputChannel */
        put64(t.chat.id);
        put64(t.chat.hash);
    } else {
        begin(0x0e306d3a); /* messages.readHistory */
        put_peer(&t.chat);
    }
    put32((uint32_t)t.last);
}

static void say_text(const char *s)
{
    while (*s)
        t.full |= !web_text_byte((unsigned char)*s++);
}

/* Who forwarded it from, out of the header at m->fwd */
static void forwarded(const struct message *m, char *to, size_t size)
{
    unsigned char *back = t.p;
    t.p = (unsigned char *)m->fwd;
    get32();
    uint32_t flags = get32();
    struct peer p = { 0 };
    char name[40] = "";
    if (flags & 1)
        p = get_peer();
    if (flags & 1 << 5)
        word(name, sizeof name);
    else if (p.kind)
        who(&p, name, sizeof name, NULL, 0);
    snprintf(to, size, name[0] ? "(from %s) " : "(forwarded) ", name);
    t.p = back;
}

/* The text of a message, in parts that fit in t.out (free between two questions). Its own lines stand two columns in,
 * like the rows of a long one (web_text_hang): so no text can look like the start of another message */
static void say_message(const struct message *m)
{
    for (size_t at = 0, n; at < m->len; at += n) {
        n = m->len - at < 1024 ? m->len - at : 1024;
        while (n > 1 && at + n < m->len && (m->text[at + n] & 0xC0) == 0x80)
            n--;
        screen_text((char *)t.out, sizeof t.out, m->text + at, n, 1);
        char *line = (char *)t.out, *end;
        for (; (end = strchr(line, '\n')); line = end + 1) {
            *end = '\0';
            say_text(line);
            say_text("\n  ");
        }
        say_text(line);
    }
}

/* One message as a paragraph, under a line with the day when it is another day than the one before */
static void paragraph(const struct message *m, char *day)
{
    char date[16], head[96], label[ROW], name[40] = "";
    long long at = clock_local(m->date, date, sizeof date);
    if (strcmp(date, day)) {
        snprintf(day, sizeof date, "%s", date);
        snprintf(head, sizeof head, "-- %s --\n", date);
        say_text(head);
    }
    struct peer from = m->from;
    if (m->flags & 2)
        snprintf(name, sizeof name, "me");
    else if (t.group && from.kind)
        who(&from, name, sizeof name, NULL, 0);
    else if (!t.broadcast)
        snprintf(name, sizeof name, "%s", t.title);
    snprintf(head, sizeof head, "%02d:%02d %s%s", (int)(at % 86400 / 3600), (int)(at % 3600 / 60), name,
             !name[0] ? "" : m->kind == 0x7a800e0a ? " " : ": ");
    say_text(head);
    if (m->kind == 0x7a800e0a) {
        action_label(label, sizeof label);
        say_text(label);
    } else {
        if (m->fwd) {
            forwarded(m, label, sizeof label);
            say_text(label);
        }
        label[0] = '\0';
        if (m->flags & 1 << 9)
            media_label(label, sizeof label);
        say_text(label);
        if (label[0] && m->len)
            say_text(" ");
        say_message(m);
    }
    say_text("\n");
}

/* Writes the messages of the answer into the page, the oldest first. What does not fit is left out at the far end */
static void page_of(void)
{
    int newest = 0, oldest = t.messages.n - 1;
    for (;;) {
        char day[16] = "";
        int first = 0, last = 0;
        web_text_new();
        web_text_kind(0);
        web_text_hang();
        t.full = 0;
        for (int i = oldest; i >= newest; i--) {
            struct message m;
            seek(t.messages.at[i]);
            read_message(&m);
            if (m.kind != 0x95ef6f2b && m.kind != 0x7a800e0a)
                continue;
            paragraph(&m, day);
            first = first ? first : m.id;
            last = m.id;
        }
        t.first = first;
        t.last = last;
        if (!t.full || oldest <= newest)
            break;
        if (t.dir == NEWER)
            newest++;
        else
            oldest--;
    }
}

/* Loads the newest messages, or the ones before or after those shown. 0: see t.why or t.error; -1: there are none */
static int load_history(int dir)
{
    t.dir = dir;
    t.since = plat_millis();
    t.pushed = 0;
    uint32_t kind = fetch(ask_history, 30);
    if (!kind)
        return 0;
    if (kind == 0x5f206716) { /* messagesSlice */
        uint32_t flags = get32();
        get32();
        if (flags & 1)
            get32();
        if (flags & 4)
            get32();
        if (flags & 8)
            skip();
    } else if (kind == 0xc776ba4e) { /* channelMessages */
        uint32_t flags = get32();
        get(8);
        if (flags & 4)
            get32();
    } else if (kind != 0x1d73e7ea)
        return fail("strange answer");
    each(&t.messages);
    each(NULL); /* topics */
    each(&t.chats);
    each(&t.users);
    if (t.bad)
        return fail(t.unknown ? "Telegram sent something new: picoos needs an update" : "strange answer");
    if (!t.messages.n && dir != LATEST)
        return -1;
    struct peer p = t.chat;
    uint32_t about = who(&p, t.title, sizeof t.title, NULL, 0);
    t.group = p.kind == CHAT || (p.kind == CHANNEL && about & 1 << 8);
    t.broadcast = p.kind == CHANNEL && !t.group;
    page_of();
    if (t.bad)
        return fail("strange answer");
    t.newest = dir == LATEST || (dir == NEWER && t.messages.n < 2);
    return 1;
}

/* Tells Telegram that the newest message shown has been read. If that fails, nothing is lost */
static void mark_read(void)
{
    if (!t.newest || t.last <= t.marked)
        return;
    t.marked = t.last;
    if (!fetch(ask_read, 1)) {
        t.why = NULL;
        t.error[0] = '\0';
    }
}

/* The line being typed as it is drawn, "> " first. Returns the rows it takes and where its last one starts */
static int input_rows(char *to, size_t size, int cols)
{
    snprintf(to, size, "> ");
    screen_text(to + 2, size - 2, (const unsigned char *)t.draft, t.draft_len, 0);
    return (int)(term_columns(to, strlen(to)) / (size_t)cols) + 1;
}

/* Where the last screen of the text starts, for so many rows */
static size_t end_top(int rows, int cols)
{
    size_t top;
    web_text(&top);
    while (rows--)
        top = web_line_before(top, cols);
    return top;
}

static int text_rows(void)
{
    int rows, cols;
    plat_screen_size(&rows, &cols);
    int typing = input_rows((char *)t.out, sizeof t.out, cols);
    return rows - 1 - (typing < 5 ? typing : 5);
}

static void show_chat(void)
{
    int rows, cols;
    char status[128];
    plat_screen_size(&rows, &cols);
    int height = text_rows(); /* t.out holds the input line now */
    if (t.note[0])
        snprintf(status, sizeof status, "%s", t.note);
    else
        snprintf(status, sizeof status, "%.*s  Enter send  Esc back", (int)term_bytes(t.title, strlen(t.title), 24), t.title);
    web_draw(t.top, height + 1, cols, status);
    const char *s = (const char *)t.out;
    size_t n = strlen(s), lines = term_columns(s, n) / (size_t)cols + 1;
    size_t at = lines > 5 ? term_bytes(s, n, (lines - 5) * (size_t)cols) : 0;
    for (int row = height + 2; row <= rows; row++) {
        size_t len = term_bytes(s + at, n - at, (size_t)cols);
        go(row, 1);
        term_put(s + at, len);
        at += len;
    }
    term_flush();
}

static void ask_send(int limit)
{
    (void)limit;
    begin(0x545cd15a); /* messages.sendMessage */
    put32(0);
    put_peer(&t.chat);
    put_text(t.draft, t.draft_len);
    put64(t.random);
}

/* Sends the line. The number that goes with it stays until the line changes: Telegram takes it only once */
static int send_line(void)
{
    t.draft[t.draft_len] = '\0';
    term_cut(t.draft, sizeof t.draft); /* a letter that came in bytes may stand half at the limit */
    t.draft_len = strlen(t.draft);
    if (!t.random && !randoms(&t.random, 8))
        return 0;
    if (!fetch(ask_send, 1) && strcmp(t.error, "RANDOM_ID_DUPLICATE"))
        return 0;
    t.error[0] = '\0';
    t.draft_len = 0;
    t.random = 0;
    return 1;
}

static void erase(int word_too)
{
    int letters = 0;
    while (t.draft_len) {
        unsigned char c = (unsigned char)t.draft[t.draft_len - 1];
        if (word_too && c == ' ' && letters)
            break;
        letters |= c != ' ';
        t.draft_len--;
        if (!word_too && (c & 0xC0) != 0x80)
            break;
    }
    t.random = 0;
}

/* Something from Telegram while no key is pressed? 1: the view is to be loaded again. Telegram pushes what is new,
 * and that is only taken as a hint to ask; with no hint it is asked now and then all the same */
static int news(void)
{
    if (t.open) {
        long got = plat_tcp_recv(t.in, 1, 0);
        t.have = got > 0;
        if (got < 0 || (got > 0 && (!receive_secret() || (answers(), t.why != NULL)))) {
            hang_up(); /* the next question opens another line */
            t.why = NULL;
            t.pushed = 1;
        }
    }
    if (t.view == 2) { /* a chat that is scrolled up stays as it is */
        int rows, cols;
        plat_screen_size(&rows, &cols);
        if (!t.newest || t.top < end_top(text_rows(), cols))
            return 0;
    }
    uint32_t ago = plat_millis() - t.since;
    return t.stale = ago >= (t.pushed ? t.view == 2 ? 2000u : 5000u : t.view == 2 ? 30000u : 60000u);
}

/* The next key. KEY_NONE: a key that means nothing here, or with t.stale none at all: the view is to be loaded again.
 * What went wrong stays on the screen until a key is pressed */
static int next_key(void)
{
    t.stale = 0;
    int k = term_key_or(news);
    if (!t.stale)
        t.note[0] = '\0';
    return k;
}

/* The chat with p, until Esc. 0: it could not be read; t.why or t.error says why */
static int open_chat(const struct peer *p)
{
    t.chat = *p;
    t.draft_len = 0;
    t.random = 0;
    t.note[0] = '\0';
    t.marked = 0;
    if (load_history(LATEST) <= 0)
        return 0;
    int rows, cols;
    plat_screen_size(&rows, &cols);
    t.top = end_top(text_rows(), cols);
    mark_read();
    t.view = 2;
    for (;;) {
        show_chat();
        int k = next_key(), ok = 1, dir = -1, height = text_rows();
        size_t len, end = end_top(height, cols), next;
        web_text(&len);
        if (k == 27 || k == 3 || k == KEY_EOF)
            break;
        if (t.stale)
            dir = LATEST;
        else if (k == KEY_UP) {
            if (t.top)
                t.top = web_line_before(t.top, cols);
            else
                dir = OLDER;
        } else if (k == KEY_DOWN) {
            if (t.top < end) {
                web_line_end(t.top, cols, &next);
                t.top = next;
            } else if (!t.newest)
                dir = NEWER;
        } else if (k == KEY_HOME)
            t.top = 0;
        else if (k == KEY_END)
            t.top = end;
        else if (k == KEY_ENTER) {
            if (t.draft_len && (ok = send_line()))
                dir = LATEST;
        } else if (k == KEY_BACKSPACE)
            erase(0);
        else if (k == ('U' & 31)) {
            t.draft_len = 0;
            t.random = 0;
        } else if (k == ('W' & 31))
            erase(1);
        else {
            char typed[3];
            size_t n = term_typed(k, typed);
            if (n && t.draft_len + n < sizeof t.draft) { /* all of the letter or none */
                memcpy(t.draft + t.draft_len, typed, n);
                t.draft_len += n;
                t.random = 0;
            }
            if (t.top >= end) /* the text stays at its end while the line grows */
                t.top = end_top(text_rows(), cols);
        }
        if (dir >= 0) {
            int got = load_history(dir);
            ok = got != 0;
            if (got > 0) {
                t.top = dir == NEWER ? 0 : end_top(text_rows(), cols);
                mark_read();
            }
            else if (got < 0) {
                t.newest |= dir == NEWER;
                snprintf(t.note, sizeof t.note, "no %s messages", dir == OLDER ? "older" : "newer");
            }
        }
        if (!ok && t.error[0] && t.code == 401)
            return 0; /* ended from another device */
        if (!ok)
            note_error();
    }
    t.view = 1;
    return 1;
}

/* `tg N`: the Nth chat of the list that was last shown */
static void open_number(int n)
{
    if (!listed_n && !load_list())
        return;
    if (n < 1 || n > listed_n) {
        fail("no chat with that number: tg shows the list");
        return;
    }
    term_puts("\x1b[?1049h");
    open_chat(&listed[n - 1]);
    term_puts("\x1b[?1049l");
}

/* The list again, with the bar on the same chat, wherever that stands now */
static int reload(void)
{
    struct peer p = t.peers[t.sel];
    int ok = load_list();
    for (int i = t.rows; i--;)
        if (same(&t.peers[i], &p))
            t.sel = i;
    return ok;
}

/* `tg` and `tg WORDS`, until q */
static void chats(void)
{
    t.found = t.words[0] != 0;
    if (!load_list())
        return;
    term_puts("\x1b[?1049h");
    for (int number = 0;;) {
        show_list();
        t.view = 1;
        int k = next_key(), ok = !t.stale || reload();
        if (k == 'q' || k == 3 || k == KEY_EOF || (k == 27 && !t.found))
            break;
        if (k >= '0' && k <= '9') {
            number = number * 10 + k - '0';
            if (number > t.rows)
                number = k - '0' <= t.rows ? k - '0' : 0;
            if (number)
                t.sel = number - 1;
            continue;
        }
        number = 0;
        if ((k == 'j' || k == KEY_DOWN) && t.sel + 1 < t.rows)
            t.sel++;
        else if ((k == 'k' || k == KEY_UP) && t.sel)
            t.sel--;
        else if ((k == KEY_ENTER || k == 'l' || k == KEY_RIGHT) && t.rows) {
            struct peer p = t.peers[t.sel];
            ok = open_chat(&p) && reload(); /* the order has changed, maybe */
        }
        else if (k == 'n' && t.more && t.page + 1 < PAGES) {
            t.pages[t.page + 1] = t.next;
            t.page++;
            if (!(ok = load_list()))
                t.page--;
        } else if (k == 'p' && t.page) {
            t.page--;
            if (!(ok = load_list()))
                t.page++;
        } else if (k == '/') {
            int rows, cols;
            char words[sizeof t.words];
            plat_screen_size(&rows, &cols);
            go(rows, 1);
            term_puts("\x1b[K\x1b[?25h");
            if (term_line("search: ", words, sizeof words, 0) > 0) {
                int was = t.found;
                memcpy(t.words, words, sizeof words);
                t.found = 1;
                if (!(ok = load_list()))
                    t.found = was;
            }
        } else if ((k == 'b' || k == 27 || k == KEY_BACKSPACE || k == 'h') && t.found) {
            t.found = 0;
            if (!(ok = load_list()))
                t.found = 1;
        } else if (k == 'r')
            ok = reload();
        if (!ok && t.error[0] && t.code == 401)
            break; /* ended from another device */
        if (!ok)
            note_error();
    }
    term_puts("\x1b[?1049l");
}

void tg_cmd(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "";
    int in = !strcmp(what, "login"), out = !strcmp(what, "logout");
    memset(&t, 0, sizeof t);
    int known = remember();
    if ((in || out) && argc > 2)
        t.why = "tg login or tg logout";
    else if (in && known)
        fail("signed in already (tg logout ends it)");
    else if (in && !t.why) {
        listed_n = 0; /* another account's chats */
        login();
    } else if (!known)
        fail("not signed in, type: tg login");
    else {
        if (out) {
            listed_n = 0;
            log_out();
        } else if (argc == 2 && what[0] && strspn(what, "0123456789") == strlen(what))
            open_number(atoi(what));
        else {
            size_t n = 0;
            for (int i = 1; i < argc && n + 1 < sizeof t.words; i++)
                n += (size_t)snprintf(t.words + n, sizeof t.words - n, "%s%s", i > 1 ? " " : "", argv[i]);
            chats();
        }
        int gone = !t.why && t.error[0] && t.code == 401; /* ended from another device */
        if (!t.why && (gone || (out && !t.error[0]))) {
            int r = plat_remove(ACCOUNT);
            if (r != PLAT_OK)
                fail(fs_error(r));
        }
        if (gone && !out)
            fail("Telegram ended this sign-in, type: tg login");
        else if (gone)
            t.error[0] = '\0';
        if (out && !t.why && !t.error[0])
            say("signed out");
    }
    hang_up();
    explain();
    if (t.why) {
        term_error(1);
        term_puts("error: tg: ");
        say(t.why);
        term_error(0);
    }
    mbedtls_platform_zeroize(&t, sizeof t);
}
