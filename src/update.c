/* See update.h. A download is a 256-byte header and the program. The player and the browser go straight into their
 * slots, the first sector last, so half of one is "not there". picoos goes where the files are not (the spare
 * snapshot), and stage0 swaps it in at the next start (swap.c). All its data is in the lent RAM. */
#include <stdio.h>
#include <string.h>

#include "mbedtls/private/sha256.h"

#include "http.h"
#include "os.h"
#include "update.h"

#define ADDRESS "https://raw.githubusercontent.com/IFAKA/picoos/builds/"
#define XIP 0x10000000u
#define NAME_AT (SWAP_REC + SWAP_PAGE) /* the new version's name, for the question */
#define FW_AT PROG_END                 /* the Wi-Fi firmware, which an update never writes */

const struct swap_flash update_flash = { plat_flash, plat_flash_erase, plat_flash_program };

/* As pico/update_files.py writes it; numbers are little-endian, like both machines. */
struct head {
    char magic[8]; /* "PICOUPD1" */
    uint32_t kind, length;
    char version[32];
    uint8_t sha[32]; /* of the program */
    uint32_t fw_len, load;
    uint8_t fw_sha[32]; /* the Wi-Fi firmware it was built for */
    uint8_t zero[104];
    uint8_t self[32]; /* of all above */
};
_Static_assert(sizeof(struct head) == 256, "the header is 256 bytes");

enum { OS, PLAYER, BROWSER, KINDS };
static const char *const names[KINDS] = { "picoos", "player", "browser" };
static const uint32_t places[KINDS] = { PROG_AT, 0x310000u, 0x3A8000u };
static const uint32_t rooms[KINDS] = { PROG_END - PROG_AT, 0x3A8000u - 0x310000u, 0x3E0000u - 0x3A8000u }; /* above the browser: `music` (layout.h) */

struct work {
    struct http http;
    struct head head[KINDS], got;
    mbedtls_sha256_context sha;
    uint32_t at;     /* bytes taken, the header's too */
    uint32_t to;     /* where the program goes */
    int kind, peek;  /* peek: only the header */
    int tenth;
    const char *why;
    uint8_t page[SWAP_PAGE], first[SWAP_SECTOR]; /* first: an app's first sector, written last */
    char base[HTTP_URL];
};

static struct work *w;

static int same(const uint8_t *sha, uint32_t at, uint32_t n)
{
    uint8_t is[32];
    return !mbedtls_sha256(plat_flash(at), n, is, 0) && !memcmp(is, sha, 32);
}

static const char *check(struct head *h)
{
    uint8_t is[32];
    if (memcmp(h->magic, "PICOUPD1", 8) || mbedtls_sha256((const uint8_t *)h, offsetof(struct head, self), is, 0) ||
        memcmp(is, h->self, 32) || h->kind != (uint32_t)w->kind || h->load != XIP + places[w->kind])
        return "not an update file";
    if (!h->length || h->length > rooms[w->kind])
        return "too big";
    h->version[sizeof h->version - 1] = '\0';
    if (!h->fw_len || h->fw_len > 0x3A000u || !same(h->fw_sha, FW_AT, h->fw_len))
        return "made for other Wi-Fi firmware: install it from a computer";
    return NULL;
}

static int put(uint32_t at, const uint8_t *page)
{
    if (at % SWAP_SECTOR == 0 && plat_flash_erase(at))
        return -1;
    return plat_flash_program(at, page);
}

/* n bytes of the program, from byte pos of it; a page is written when it is full. */
static void program(uint32_t pos, const uint8_t *p, size_t n)
{
    uint32_t length = w->got.length;
    mbedtls_sha256_update(&w->sha, p, n);
    while (n--) {
        w->page[pos % SWAP_PAGE] = *p++;
        pos++;
        if (pos % SWAP_PAGE && pos != length)
            continue;
        uint32_t at = (pos - 1) / SWAP_PAGE * SWAP_PAGE;
        if (w->kind != OS && at < SWAP_SECTOR)
            memcpy(w->first + at, w->page, SWAP_PAGE);
        else if (put(w->to + at, w->page))
            w->why = "the flash did not take it";
        memset(w->page, 0xFF, SWAP_PAGE);
    }
    int tenth = (int)(pos * 10ull / length);
    if (tenth != w->tenth) {
        char line[48];
        w->tenth = tenth;
        snprintf(line, sizeof line, "\r%s %d0%%", names[w->kind], tenth);
        term_puts(line);
        term_flush();
    }
}

/* The next bytes of a download or a file. 0: enough. */
static int feed(const char *s, size_t n)
{
    size_t k = 0;
    if (w->at < sizeof w->got) {
        k = sizeof w->got - w->at < n ? sizeof w->got - w->at : n;
        memcpy((char *)&w->got + w->at, s, k);
        w->at += (uint32_t)k;
        if (w->at < sizeof w->got)
            return 1;
        w->why = check(&w->got);
        if (w->why || w->peek)
            return 0;
        if (memcmp(&w->got, &w->head[w->kind], sizeof w->got)) {
            w->why = "it changed meanwhile, try again";
            return 0;
        }
        /* from here on flash is written: an app is not there, the spare snapshot has no header */
        uint32_t spare = w->kind == OS ? plat_flash_spare() : places[w->kind];
        w->to = w->kind == OS ? spare + SWAP_SECTOR : spare;
        if (plat_flash_erase(spare))
            w->why = "the flash did not take it";
    }
    uint32_t pos = w->at - (uint32_t)sizeof w->got, length = w->got.length;
    if (n - k > length - pos)
        w->why = "the file is too long";
    if (!w->why && n > k) {
        program(pos, (const uint8_t *)s + k, n - k);
        w->at += (uint32_t)(n - k);
    }
    return !w->why;
}

/* Everything is there: is it what the header says? */
static void finish(void)
{
    uint8_t is[32];
    uint32_t length = w->got.length;
    if (w->at != sizeof w->got + length) {
        w->why = "the file is short";
    } else if (mbedtls_sha256_finish(&w->sha, is) || memcmp(is, w->got.sha, 32)) {
        w->why = "the file is damaged";
    } else {
        for (uint32_t i = 0; w->kind != OS && i < SWAP_SECTOR && i < length; i += SWAP_PAGE)
            if (plat_flash_program(w->to + i, w->first + i))
                w->why = "the flash did not take it";
        if (!w->why && !same(w->got.sha, w->to, length))
            w->why = "the flash did not keep it";
        if (w->why && w->kind != OS)
            plat_flash_erase(w->to); /* not there, rather than broken */
    }
}

static int start(struct http *h)
{
    if (h->status != 200)
        return 0;
#ifndef ASK_TEST
    if (!http_begins(h->url, "https://"))
        return 0; /* sent on to an open address */
#endif
    return 1;
}

static int data(struct http *h, const char *s, size_t n)
{
    (void)h;
    return feed(s, n);
}

static void begin(int kind, int peek)
{
    w->kind = kind;
    w->peek = peek;
    w->at = 0;
    w->to = 0;
    w->tenth = -1;
    w->why = NULL;
    memset(&w->got, 0, sizeof w->got);
    memset(w->page, 0xFF, sizeof w->page);
    memset(w->first, 0xFF, sizeof w->first);
    mbedtls_sha256_init(&w->sha);
    mbedtls_sha256_starts(&w->sha, 0);
}

/* The header (peek) or all of one program, from file or from the web. NULL, or why not. */
static const char *fetch(int kind, const char *file, int peek)
{
    begin(kind, peek);
    if (file) {
        int h = plat_open(file, PLAT_READ);
        if (h < 0)
            return fs_error(h);
        long n;
        while ((n = plat_read(h, w->http.raw, sizeof w->http.raw)) > 0 && feed(w->http.raw, (size_t)n))
            ;
        plat_close(h);
        if (n < 0 && !w->why)
            w->why = fs_error((int)n);
    } else {
        struct http *h = &w->http;
        memset(h, 0, sizeof *h);
        snprintf(h->url, sizeof h->url, "%.360s%s.bin", w->base, names[kind]);
        h->method = "GET";
        h->roots = link_roots;
        h->nroots = LINK_ROOTS;
        h->wait_ms = 15000;
        h->start = start;
        h->data = data;
        const char *why = http_run(h);
        if (why)
            return why;
        if (h->status != 200)
            return h->status == 404 ? "not on the server" : "the server said no";
    }
    if (!w->why && peek && w->at < sizeof w->got)
        w->why = "not an update file";
    if (!w->why && !peek)
        finish();
    return w->why;
}

static void say(const char *a, const char *b)
{
    term_puts("update: ");
    if (a) {
        term_puts(a);
        term_puts(": ");
    }
    term_puts(b);
    term_putc('\n');
}

/* The address in /.update, or the usual one. */
static int address(void)
{
    long n = fs_slurp("/.update", w->base, sizeof w->base - 2);
    if (n < 0)
        n = snprintf(w->base, sizeof w->base, ADDRESS);
    w->base[n] = '\0';
    w->base[strcspn(w->base, " \r\n")] = '\0';
    size_t len = strlen(w->base);
    int ok = http_begins(w->base, "https://");
#ifdef ASK_TEST
    ok = ok || http_begins(w->base, "http://127.0.0.1");
#endif
    if (ok && w->base[len - 1] != '/')
        strcpy(w->base + len, "/");
    return ok;
}

static void restart_into(const struct head *h)
{
    uint8_t page[SWAP_PAGE];
    memset(page, 0xFF, sizeof page);
    memcpy(page, h->version, sizeof h->version);
    if (swap_request(&update_flash, w->to, h->length) || plat_flash_program(NAME_AT, page)) {
        say(NULL, "the flash did not take it");
        return;
    }
    term_puts("restarting; the screen stays dark for up to a minute\n");
    term_flush();
    plat_restart();
}

void update_cmd(const char *path, const char *shown_name)
{
    w = plat_lent();
    memset(w, 0, sizeof *w);
    int wanted[KINDS] = { 0 };
    const char *why;
    if (path) { /* the file says what it is */
        struct head h;
        int file = plat_open(path, PLAT_READ);
        long n = file < 0 ? file : plat_read(file, &h, sizeof h);
        if (file >= 0)
            plat_close(file);
        int kind = n == sizeof h && h.kind < KINDS ? (int)h.kind : OS;
        why = n < 0 ? fs_error((int)n) : fetch(kind, path, 1);
        if (why) {
            say(shown_name, why);
            return;
        }
        w->head[kind] = w->got;
        wanted[kind] = 1;
    } else {
        if (!address()) {
            say("/.update", "needs an https:// address");
            return;
        }
        http_net_wait();
        for (int k = 0; k < KINDS; k++) {
            why = fetch(k, NULL, 1);
            if (why && k != OS && !strcmp(why, "not on the server"))
                continue;
            if (why) {
                say(names[k], why);
                return;
            }
            w->head[k] = w->got;
            wanted[k] = 1;
        }
    }
    char line[96];
    int any = 0;
    for (int k = 0; k < KINDS; k++) {
        const struct head *h = &w->head[k];
        if (!wanted[k] || (wanted[k] = !same(h->sha, places[k], h->length)) == 0)
            continue;
        snprintf(line, sizeof line, "new %s: %s\n", names[k], h->version);
        term_text(line);
        term_putc('\n');
        any = 1;
    }
    if (!any) {
        say(NULL, "nothing new");
        return;
    }
    term_puts("install? y/n ");
    int key = term_key();
    term_puts(key == 'y' ? "y\n" : "n\n");
    if (key != 'y')
        return;
    /* picoos last: the others must be there when it restarts */
    for (int i = 1; i <= KINDS; i++) {
        int k = i % KINDS;
        if (!wanted[k])
            continue;
        why = fetch(k, path, 0);
        term_putc('\n');
        if (why) {
            say(names[k], why);
            if (k != OS && w->to)
                say(names[k], "it is not there now; run update again");
            return;
        }
        if (k == OS)
            restart_into(&w->head[OS]);
    }
}

void update_boot(void)
{
    int state = swap_state(&update_flash);
    if (state == SWAP_WENT_BACK) {
        term_puts("the new version did not work out: this is the old one\n");
        swap_said(&update_flash);
    }
    if (state != SWAP_TRIAL)
        return;
    char name[32];
    memcpy(name, plat_flash(NAME_AT), sizeof name);
    name[(unsigned char)name[0] == 0xFF ? 0 : sizeof name - 1] = '\0';
    term_puts("New version ");
    term_text(name);
    term_puts(". y if the screen and keys work, n to go back\n");
    for (;;) {
        int key = term_key();
        if (key == 'y') {
            term_puts(swap_confirm(&update_flash) ? "could not keep it\n" : "kept\n");
            return;
        }
        if (key == 'n')
            plat_restart(); /* stage0 finds it unconfirmed and swaps back */
        if (key == 'n' || key == KEY_EOF)
            return;
    }
}
