/* Instructions the ARM chip runs for picoos's heavy work, counted in qemu (see armbench.sh). Each scene calls the real
 * code on made-up input. It counts instructions, not the time the board waits for its flash. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "console.h"
#include "inflate.h"
#include "lcd.h"
#include "os.h"
#include "plat.h"
#include "mbedtls/private/aes.h"
#include "mbedtls/private/bignum.h"
#include "mbedtls/private/ecdsa.h"
#include "mbedtls/private/ecp.h"
#include "mbedtls/private/gcm.h"
#include "mbedtls/private/rsa.h"
#include "mbedtls/private/sha256.h"
#include "mbedtls/private/sha512.h"

#include "page.h" /* made by armbench.sh: page_html, page_gz */

uint32_t bench_crc32(const uint8_t *p, size_t n); /* flashfs.c */

/* ---- the machine ---- */

extern char data_start[], data_end[], data_load[], bss_start[], bss_end[], stack_top[];
static volatile uint32_t wraps;

#define REG(a) (*(volatile uint32_t *)(a))

static void semihost(int op, const void *arg)
{
    register int r0 __asm__("r0") = op;
    register const void *r1 __asm__("r1") = arg;
    __asm__ volatile("bkpt 0xab" : "+r"(r0) : "r"(r1) : "memory");
}

static void stop(int ok) { semihost(0x18, (void *)(ok ? 0x20026 : 0x20023)); }
static void fault(void) { semihost(0x04, "armbench: fault\n"); stop(0); }
static void tick(void) { wraps++; }

int main(void);
void reset(void)
{
    REG(0xE000ED88) |= 0xF << 20; /* the FPU */
    __asm__ volatile("dsb; isb");
    memcpy(data_start, data_load, (size_t)(data_end - data_start));
    memset(bss_start, 0, (size_t)(bss_end - bss_start));
    stop(main() == 0);
}

__attribute__((section(".vectors"), used)) static void *const vectors[16] = {
    stack_top, (void *)reset, (void *)fault, (void *)fault, (void *)fault, (void *)fault, (void *)fault, (void *)fault,
    0, 0, 0, 0, 0, 0, 0, (void *)tick };

void *_sbrk(int n)
{
    extern char end[];
    static char *top = end;
    char *was = top;
    top += n;
    return was;
}

/* SysTick counts the 20 MHz clock; with -icount shift=0 one instruction is 1 ns: 50 instructions a tick */
static uint64_t now(void)
{
    uint32_t w, v;
    do {
        w = wraps;
        v = REG(0xE000E018);
    } while (w != wraps);
    return ((uint64_t)w << 24) + (0xFFFFFF - v);
}

/* ---- what the code under test calls ---- */

static uint32_t lent[64 * 1024 / 4];
void *plat_lent(void) { return lent; }
void plat_write(const char *s, size_t n) { (void)s; (void)n; }

static size_t sent; /* the screen: a byte counter */
void lcd_io_cmd(uint8_t cmd, const uint8_t *data, size_t n) { (void)cmd; (void)data; sent += n + 1; }
void lcd_io_reset(void) {}
void lcd_io_sleep(int ms) { (void)ms; }

/* files for find */
#define FILES 8
#define SIZE 8000
static char files[FILES][SIZE];
static size_t at[FILES];

int plat_list(const char *path, plat_list_fn fn, void *ctx)
{
    (void)path;
    for (int i = 0; i < FILES; i++) {
        char name[4] = { 'f', '0', (char)('0' + i), 0 };
        plat_info info = { PLAT_FILE, SIZE };
        fn(name, &info, ctx);
    }
    return PLAT_OK;
}

int plat_open(const char *path, int mode)
{
    (void)mode;
    int i = path[strlen(path) - 1] - '0';
    at[i] = 0;
    return i;
}

long plat_read(int h, void *buf, size_t n)
{
    size_t left = SIZE - at[h];
    if (n > left)
        n = left;
    memcpy(buf, files[h] + at[h], n);
    at[h] += n;
    return (long)n;
}

int plat_close(int h) { (void)h; return PLAT_OK; }

/* ---- the scenes ---- */

static uint8_t big[64 * 1024];
static unsigned char seed = 7;
static int bad;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("armbench: %s failed\n", what);
        bad = 1;
    }
}

static int rng(void *ctx, unsigned char *p, size_t n)
{
    (void)ctx;
    while (n--)
        *p++ = seed = (unsigned char)(seed * 5 + 1);
    return 0;
}

static void sha256(void)
{
    unsigned char out[32];
    check(!mbedtls_sha256(big, 16384, out, 0), "sha256");
}

static void aes_ctr(void)
{
    mbedtls_aes_context a;
    unsigned char counter[16] = { 0 }, stream[16];
    size_t used = 0;
    mbedtls_aes_init(&a);
    mbedtls_aes_setkey_enc(&a, big, 128);
    check(!mbedtls_aes_crypt_ctr(&a, 16384, &used, counter, stream, big + 16384, big + 32768), "aes-ctr");
}

static void aes_gcm(void) /* the cipher of the TLS here */
{
    mbedtls_gcm_context g;
    unsigned char tag[16];
    mbedtls_gcm_init(&g);
    check(!mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, big, 128) &&
          !mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, 16384, big, 12, big, 13, big + 16384, big + 32768, 16, tag),
          "aes-gcm");
    mbedtls_gcm_free(&g);
}

static mbedtls_ecp_group grp;
static mbedtls_mpi d, r, s;
static mbedtls_ecp_point q, shared;
static unsigned char hash[32] = { 1, 2, 3 };

static void x25519(void)
{
    check(!mbedtls_ecp_mul(&grp, &shared, &d, &grp.G, rng, 0), "x25519");
}

static void x25519_setup(void)
{
    mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519);
    check(!mbedtls_ecp_gen_privkey(&grp, &d, rng, 0), "x25519 key");
}

static void p256_verify(void)
{
    check(!mbedtls_ecdsa_verify(&grp, hash, sizeof hash, &q, &r, &s), "p256 verify");
}

static void p256_setup(void)
{
    mbedtls_ecp_group_free(&grp);
    mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    check(!mbedtls_ecp_gen_keypair(&grp, &d, &q, rng, 0) &&
          !mbedtls_ecdsa_sign(&grp, &r, &s, &d, hash, sizeof hash, rng, 0), "p256 sign");
}

static mbedtls_rsa_context rsa;
static mbedtls_mpi n2048, x2048, e2048, y;
static unsigned char sig[256], plain[256];

static void rsa_verify(void) /* any odd modulus costs the same as a real key */
{
    check(!mbedtls_rsa_public(&rsa, sig, plain), "rsa verify");
}

static void exp_mod(void) /* Telegram's sign-in: a 2048-bit power */
{
    check(!mbedtls_mpi_exp_mod(&y, &x2048, &e2048, &n2048, NULL), "exp_mod");
}

static void big_setup(void)
{
    unsigned char b[256];
    rng(0, b, sizeof b);
    b[0] |= 0x80;
    b[255] |= 1;
    mbedtls_mpi_read_binary(&n2048, b, sizeof b);
    mbedtls_rsa_init(&rsa);
    check(!mbedtls_mpi_read_binary(&rsa.MBEDTLS_PRIVATE(N), b, sizeof b) && !mbedtls_mpi_lset(&rsa.MBEDTLS_PRIVATE(E), 65537), "rsa key");
    rsa.MBEDTLS_PRIVATE(len) = sizeof b;
    rng(0, b, sizeof b);
    b[0] &= 0x7f;
    memcpy(sig, b, sizeof sig);
    mbedtls_mpi_read_binary(&x2048, b, sizeof b);
    rng(0, b, sizeof b);
    mbedtls_mpi_read_binary(&e2048, b, sizeof b);
}

static void pbkdf2(void) /* Telegram's 2-step password, 1,000 of its rounds */
{
    mbedtls_sha512_context half[2], c;
    unsigned char pad[128], u[64] = { 0 };
    for (int side = 0; side < 2; side++) {
        memset(pad, side ? 0x5c : 0x36, sizeof pad);
        mbedtls_sha512_init(&half[side]);
        mbedtls_sha512_starts(&half[side], 0);
        mbedtls_sha512_update(&half[side], pad, sizeof pad);
    }
    mbedtls_sha512_init(&c);
    for (int i = 0; i < 1000; i++) {
        mbedtls_sha512_clone(&c, &half[0]);
        mbedtls_sha512_update(&c, u, 64);
        mbedtls_sha512_finish(&c, u);
        mbedtls_sha512_clone(&c, &half[1]);
        mbedtls_sha512_update(&c, u, 64);
        mbedtls_sha512_finish(&c, u);
    }
}

static size_t gz_at;
static int gz_next(void *arg) { (void)arg; return gz_at < sizeof page_gz ? page_gz[gz_at++] : -1; }

static void unpack(void)
{
    static struct inflate z;
    gz_at = 0;
    memset(&z, 0, sizeof z);
    z.out = big;
    z.size = sizeof big;
    z.next = gz_next;
    check(inflate_gzip(&z) && z.n == sizeof page_html - 1, "inflate");
}

static void web_page(void)
{
    size_t n;
    web_text_new();
    web_text_kind(1);
    for (size_t i = 0; i < sizeof page_html - 1; i++)
        if (!web_text_byte((unsigned char)page_html[i]))
            break;
    web_text(&n);
    check(n > 4000, "web text");
}

static void console(void) /* a full screen of text, then 30 lines that scroll it */
{
    static const char words[] = "the quick brown fox jumps over the lazy dog, 123 (x=4) \xc3\xb1 ";
    console_write("\x1b[H\x1b[J", 6);
    for (int line = 0; line < CON_ROWS * 2; line++) {
        console_write(words + line % 20, 40);
        console_write("\r\n", 2);
    }
    check(sent > 100000, "console");
}

static void crc(void)
{
    static volatile uint32_t got;
    got = bench_crc32(big, sizeof big);
}

static void find(void)
{
    static char *query[][3] = { { "find", "dentist" }, { "find", "cofee" }, { "find", "milk", "rent" } };
    for (int i = 0; i < 3; i++)
        find_cmd(i < 2 ? 2 : 3, query[i]);
}

static void find_setup(void)
{
    static const char *const words[] = { "milk", "rent", "note", "call", "buy", "screen", "flight", "coffee", "the", "a" };
    unsigned x = 1;
    for (int i = 0; i < FILES; i++)
        for (size_t n = 0, col = 0; n < SIZE; col++) {
            x = x * 1103515245u + 12345u;
            for (const char *w = words[(x >> 16) % 10]; *w && n < SIZE; w++)
                files[i][n++] = *w;
            if (n < SIZE)
                files[i][n++] = col % 8 == 7 ? '\n' : ' ';
        }
    memcpy(files[3] + 900, "\ncall the dentist on friday\n", 28);
}

int main(void)
{
    static const struct { const char *name; void (*setup)(void), (*run)(void); } scenes[] = {
        { "sha256_16k", 0, sha256 }, { "aes_ctr_16k", 0, aes_ctr }, { "aes_gcm_16k", 0, aes_gcm },
        { "x25519", x25519_setup, x25519 }, { "p256_verify", p256_setup, p256_verify },
        { "rsa2048_verify", big_setup, rsa_verify }, { "exp_mod_2048", 0, exp_mod },
        { "pbkdf2_1000", 0, pbkdf2 }, { "inflate_24k", 0, unpack }, { "web_text", 0, web_page },
        { "console", console_init, console }, { "crc32_64k", 0, crc }, { "find", find_setup, find },
    };
    enum { N = sizeof scenes / sizeof *scenes };
    static unsigned long took[N];
    unsigned long total = 0;
    REG(0xE000E014) = 0xFFFFFF;
    REG(0xE000E018) = 0;
    REG(0xE000E010) = 7;
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = (uint8_t)(i * 31 + i / 253);
    for (int i = 0; i < N; i++) {
        if (scenes[i].setup)
            scenes[i].setup();
        uint64_t from = now();
        scenes[i].run();
        took[i] = (unsigned long)(now() - from) * 50;
        total += took[i];
        printf("%-16s %12lu\n", scenes[i].name, took[i]);
    }
    printf("{\"total\":%lu,\"scenes\":{", total);
    for (int i = 0; i < N; i++)
        printf("%s\"%s\":%lu", i ? "," : "", scenes[i].name, took[i]);
    printf("}}\n");
    return bad;
}

/* printf goes out through the debugger's console */
int _write(int fd, const char *p, int n)
{
    (void)fd;
    for (int i = 0; i < n; i++)
        semihost(0x03, p + i);
    return n;
}
