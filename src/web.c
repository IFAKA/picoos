/* A text browser: HTTP(S) over plat_tcp, HTML to plain text with numbered links,
 * and a pager. Its buffers are in the lent RAM, only while it is open. The server's certificate is NOT checked,
 * so nothing secret is ever sent: only GET, no cookies, no logins. */
#include <stdio.h>
#include <string.h>

#include "mbedtls/ssl.h"
#include "os.h"

#define PAGE (24 * 1024)
#define LINKS 96
#define URLS 6144
#define URL 384
#define BACK 6
#define TAG 768
#define WAIT_MS 15000

static struct web {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    int secure;

    char url[URL], next[URL], host[96], request[URL + 200];
    char head[1024];                  /* one header line at a time */
    unsigned char raw[1024];          /* from the connection */

    char text[PAGE];
    size_t len;
    int full;
    char urls[URLS];
    size_t url_used, link_at[LINKS];
    int links;

    char back[BACK][URL];
    int backs;
    char to[URL], shown[URL], input[160], note[96], path[OS_PATH_MAX], words[OS_LINE_MAX];

    /* HTML reader */
    int state, quote, skip, pre;
    char tag[TAG], entity[10];
    size_t tag_len, entity_len;
    int space, newlines, link_open, plain;
    unsigned utf;
    int utf_more;
} *open_wb;
#define wb (*open_wb)
_Static_assert(sizeof wb <= PLAT_LENT, "the web must fit in the lent RAM");

static void borrow(void)
{
    open_wb = plat_lent();
    memset(open_wb, 0, sizeof wb);
}

size_t web_ram(void)
{
    return sizeof wb;
}

static void say(const char *s)
{
    term_puts(s);
    term_putc('\n');
}

/* ---- text output ---- */

static void put(char c)
{
    if (wb.len + 1 < PAGE)
        wb.text[wb.len++] = c;
    else
        wb.full = 1;
}

static void newline(int lines)
{
    wb.space = 0;
    if (!wb.len)
        return;
    while (wb.newlines < lines) {
        put('\n');
        wb.newlines++;
    }
}

static void visible(char c)
{
    if (!wb.pre && (c == ' ' || c == '\n' || c == '\r' || c == '\t')) {
        wb.space = 1;
        return;
    }
    if (c == '\n') {
        put('\n');
        wb.newlines++;
        return;
    }
    if ((unsigned char)c < 32)
        c = ' ';
    if (wb.space && !wb.newlines && wb.len)
        put(' ');
    wb.space = wb.newlines = 0;
    put(c);
}

/* A character beyond ASCII, as the nearest thing the screen's font has. */
static void unicode(unsigned u)
{
    static const char latin[] = /* U+00C0..U+00FF */
        "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    const char *s = "?";
    char one[2] = { 0, 0 };
    if (u < 128) {
        visible((char)u);
        return;
    }
    if (u >= 0xC0 && u <= 0xFF)
        one[0] = latin[u - 0xC0], s = one;
    else if (u == 0xA0) s = " ";
    else if (u == 0xA1) s = "!";
    else if (u == 0xBF) s = "?";
    else if (u == 0x2018 || u == 0x2019) s = "'";
    else if (u == 0x201C || u == 0x201D || u == 0xAB || u == 0xBB) s = "\"";
    else if (u == 0x2013 || u == 0x2014 || u == 0x2212) s = "-";
    else if (u == 0x2022 || u == 0xB7) s = "*";
    else if (u == 0x2026) s = "...";
    else if (u == 0x20AC) s = "EUR";
    else if (u == 0xB0) s = "deg";
    else if (u == 0xAD || u == 0x200B || u == 0xFEFF) s = "";
    while (*s)
        visible(*s++);
}

static void utf8(unsigned char c)
{
    if (wb.utf_more && (c & 0xC0) == 0x80) {
        wb.utf = wb.utf << 6 | (c & 63);
        if (!--wb.utf_more)
            unicode(wb.utf);
    } else if (c >= 0xC0) {
        wb.utf_more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        wb.utf = c & (0x3F >> wb.utf_more);
    } else {
        wb.utf_more = 0;
        unicode(c < 128 ? c : '?');
    }
}

/* ---- HTML ---- */

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int begins(const char *s, const char *prefix)
{
    while (*prefix && lower(*s) == lower(*prefix))
        s++, prefix++;
    return !*prefix;
}

static unsigned entity_value(const char *e)
{
    static const struct {
        const char *name;
        unsigned u;
    } named[] = { { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' },
                  { "nbsp", ' ' }, { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "hellip", 0x2026 },
                  { "rsquo", '\'' }, { "lsquo", '\'' }, { "ldquo", '"' }, { "rdquo", '"' },
                  { "aacute", 0xE1 }, { "eacute", 0xE9 }, { "iacute", 0xED }, { "oacute", 0xF3 },
                  { "uacute", 0xFA }, { "ntilde", 0xF1 }, { "euro", 0x20AC }, { "middot", 0xB7 } };
    if (e[0] == '#') {
        unsigned v = 0, base = 10;
        const char *p = e + 1;
        if (*p == 'x' || *p == 'X')
            base = 16, p++;
        for (; *p; p++) {
            int c = lower(*p), d = c >= 'a' ? c - 'a' + 10 : c - '0';
            if (d < 0 || d >= (int)base || v > 0x10FFFF)
                return 0;
            v = v * base + (unsigned)d;
        }
        return v;
    }
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (!strcmp(e, named[i].name))
            return named[i].u;
    return 0;
}

/* The value of attribute `name` in the tag held in wb.tag, copied to out. */
static int attribute(const char *name, char *out, size_t n)
{
    size_t len = strlen(name);
    for (const char *p = wb.tag; *p; p++) {
        if ((*p != ' ' && *p != '\n' && *p != '\t') || !begins(p + 1, name) || p[1 + len] != '=')
            continue;
        const char *v = p + 2 + len;
        char quote = *v == '"' || *v == '\'' ? *v++ : 0;
        size_t used = 0;
        while (*v && (quote ? *v != quote : *v != ' ' && *v != '>')) {
            if (*v == '&' && begins(v, "&amp;")) {
                v += 4; /* keep the & */
                if (used + 1 < n) out[used++] = '&';
                v++;
                continue;
            }
            if (used + 1 < n)
                out[used++] = *v;
            v++;
        }
        out[used] = '\0';
        return used + 1 < n;
    }
    return 0;
}

static void close_link(void)
{
    if (!wb.link_open)
        return;
    char mark[12];
    snprintf(mark, sizeof mark, "[%d]", wb.link_open);
    wb.link_open = 0;
    for (const char *p = mark; *p; p++)
        put(*p);
    wb.newlines = 0;
}

static void tag_done(void)
{
    wb.tag[wb.tag_len] = '\0';
    char name[12];
    size_t n = 0;
    const char *p = wb.tag;
    int closing = *p == '/';
    p += closing;
    while (*p && *p != ' ' && *p != '/' && *p != '\n' && *p != '\t' && *p != '\r' && n + 1 < sizeof name)
        name[n++] = (char)lower(*p++);
    name[n] = '\0';

    static const char *const hidden[] = { "script", "style", "svg", "template", "head", "nav", "select" };
    for (int i = 0; i < 7; i++)
        if (!strcmp(name, hidden[i])) {
            if (!closing && wb.tag[wb.tag_len ? wb.tag_len - 1 : 0] != '/')
                wb.skip |= 1 << i;
            else if (closing)
                wb.skip &= ~(1 << i);
            return;
        }
    if (!strcmp(name, "body"))
        wb.skip &= ~(1 << 4); /* some pages never close head */
    if (wb.skip)
        return;
    if (!closing && (!strcmp(name, "main") || strstr(wb.tag, "id=\"mw-content-text\""))) { /* Wikipedia: the article */ /* the page says where it starts: drop the menus above */
        wb.len = wb.url_used = 0;
        wb.links = wb.link_open = wb.full = wb.newlines = wb.space = 0;
        return;
    }

    if (!strcmp(name, "a")) {
        close_link();
        if (closing || wb.links >= LINKS || !attribute("href", wb.next, sizeof wb.next))
            return;
        size_t need = strlen(wb.next) + 1;
        if (wb.next[0] == '#' || begins(wb.next, "javascript:") || wb.url_used + need > URLS)
            return;
        memcpy(wb.urls + wb.url_used, wb.next, need);
        wb.link_at[wb.links++] = wb.url_used;
        wb.url_used += need;
        wb.link_open = wb.links;
        return;
    }
    if (!strcmp(name, "br")) {
        newline(wb.newlines + 1 > 2 ? 2 : wb.newlines + 1);
    } else if (!strcmp(name, "pre")) {
        newline(2);
        wb.pre = !closing;
    } else if (!strcmp(name, "li")) {
        if (!closing) {
            newline(1);
            visible('-');
            wb.space = 1;
        }
    } else if (!strcmp(name, "p") || !strcmp(name, "ul") || !strcmp(name, "ol") || !strcmp(name, "table") ||
               !strcmp(name, "blockquote") || (name[0] == 'h' && name[1] >= '1' && name[1] <= '6')) {
        newline(2);
    } else if (!strcmp(name, "div") || !strcmp(name, "tr") || !strcmp(name, "section") || !strcmp(name, "article") ||
               !strcmp(name, "header") || !strcmp(name, "footer") || !strcmp(name, "nav") || !strcmp(name, "dt")) {
        newline(1);
    } else if (!strcmp(name, "td") || !strcmp(name, "th")) {
        wb.space = 1;
    }
}

enum { TEXT, ENTITY, TAGSTART, INTAG, COMMENT };

static void html(unsigned char c)
{
    switch (wb.state) {
    case TEXT:
        if (c == '<') {
            wb.state = TAGSTART;
        } else if (wb.skip) {
            return;
        } else if (c == '&') {
            wb.state = ENTITY;
            wb.entity_len = 0;
        } else {
            utf8(c);
        }
        return;
    case ENTITY:
        if (c != ';' && c != '<' && c != ' ' && wb.entity_len + 1 < sizeof wb.entity) {
            wb.entity[wb.entity_len++] = (char)c;
            return;
        }
        wb.entity[wb.entity_len] = '\0';
        wb.state = TEXT;
        {
            unsigned u = c == ';' ? entity_value(wb.entity) : 0;
            if (u) {
                unicode(u);
                return;
            }
        }
        visible('&');
        for (size_t i = 0; i < wb.entity_len; i++)
            visible(wb.entity[i]);
        html(c);
        return;
    case TAGSTART: /* "a < b" is text, not a tag */
        if (c == '/' || c == '!' || c == '?' || (lower(c) >= 'a' && lower(c) <= 'z')) {
            wb.state = INTAG;
            wb.tag[0] = (char)c;
            wb.tag_len = 1;
            wb.quote = 0;
        } else {
            wb.state = TEXT;
            if (!wb.skip)
                visible('<');
            html(c);
        }
        return;
    case INTAG:
        if (wb.quote) {
            if (c == wb.quote)
                wb.quote = 0;
        } else if ((c == '"' || c == '\'') && wb.tag_len && wb.tag[wb.tag_len - 1] == '=') {
            wb.quote = c;
        } else if (c == '>') {
            wb.state = TEXT;
            tag_done();
            return;
        }
        if (wb.tag_len + 1 < TAG)
            wb.tag[wb.tag_len++] = (char)c;
        if (wb.tag_len == 3 && !memcmp(wb.tag, "!--", 3)) {
            wb.state = COMMENT;
            wb.tag_len = 0;
        }
        return;
    case COMMENT: /* tag_len counts the dashes before '>' */
        if (c == '>' && wb.tag_len >= 2)
            wb.state = TEXT;
        wb.tag_len = c == '-' ? wb.tag_len + 1 : 0;
        return;
    }
}

/* ---- the connection ---- */

static int rng(void *ctx, unsigned char *out, size_t n)
{
    (void)ctx;
    return plat_random(out, n);
}

static int bio_send(void *ctx, const unsigned char *p, size_t n)
{
    (void)ctx;
    return plat_tcp_send(p, n) == PLAT_OK ? (int)n : -1;
}

static int bio_recv(void *ctx, unsigned char *p, size_t n)
{
    (void)ctx;
    long got = plat_tcp_recv(p, n, WAIT_MS);
    return got > 0 ? (int)got : -1; /* silence for WAIT_MS counts as broken */
}

static void hang_up(void)
{
    if (wb.secure) {
        mbedtls_ssl_free(&wb.ssl);
        mbedtls_ssl_config_free(&wb.conf);
        wb.secure = 0;
    }
    plat_tcp_close();
}

static int dial(int secure, int port)
{
    int r = plat_tcp_open(wb.host, port);
    if (r != PLAT_OK)
        return r;
    if (!secure)
        return PLAT_OK;
    mbedtls_ssl_init(&wb.ssl);
    mbedtls_ssl_config_init(&wb.conf);
    wb.secure = 1;
    if (mbedtls_ssl_config_defaults(&wb.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT))
        return PLAT_EIO;
    mbedtls_ssl_conf_authmode(&wb.conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&wb.conf, rng, NULL);
    if (mbedtls_ssl_setup(&wb.ssl, &wb.conf) || mbedtls_ssl_set_hostname(&wb.ssl, wb.host))
        return PLAT_EIO;
    mbedtls_ssl_set_bio(&wb.ssl, NULL, bio_send, bio_recv, NULL);
    return mbedtls_ssl_handshake(&wb.ssl) ? PLAT_EIO : PLAT_OK;
}

static int send_all(const char *p, size_t n)
{
    if (!wb.secure)
        return plat_tcp_send(p, n);
    while (n) {
        int w = mbedtls_ssl_write(&wb.ssl, (const unsigned char *)p, n);
        if (w <= 0)
            return PLAT_EIO;
        p += w;
        n -= (size_t)w;
    }
    return PLAT_OK;
}

static long receive(void)
{
    if (!wb.secure)
        return plat_tcp_recv(wb.raw, sizeof wb.raw, WAIT_MS);
    return mbedtls_ssl_read(&wb.ssl, wb.raw, sizeof wb.raw);
}

/* "https://host:port/path" in wb.url: fills wb.host, returns the path. */
static const char *split(int *secure, int *port)
{
    *secure = begins(wb.url, "https://");
    const char *p = wb.url + (*secure ? 8 : 7);
    size_t n = strcspn(p, "/:?#");
    if (!n || n >= sizeof wb.host)
        return NULL;
    memcpy(wb.host, p, n);
    wb.host[n] = '\0';
    p += n;
    *port = *secure ? 443 : 80;
    if (*p == ':') {
        *port = 0;
        for (p++; *p >= '0' && *p <= '9'; p++)
            *port = *port * 10 + *p - '0';
    }
    return p;
}

/* Turns a link into a full address, in wb.url (which holds the current page). */
static int resolve(const char *link)
{
    char *to = wb.to;
    int n;
    if (begins(link, "http://") || begins(link, "https://")) {
        n = snprintf(to, URL, "%s", link);
    } else if (link[0] == '/' && link[1] == '/') {
        n = snprintf(to, URL, "https:%s", link);
    } else if (strchr(link, ':') && strcspn(link, ":") < strcspn(link, "/?#")) {
        return 0; /* mailto: and friends */
    } else {
        const char *after = strstr(wb.url, "://") + 3;
        size_t host = (size_t)(after - wb.url) + strcspn(after, "/?#");
        size_t keep = host;
        if (link[0] == '?') {
            keep = strcspn(wb.url, "?#");
        } else if (link[0] != '/') {
            size_t path_end = strcspn(wb.url, "?#");
            for (size_t i = host; i < path_end; i++)
                if (wb.url[i] == '/')
                    keep = i + 1;
        }
        n = snprintf(to, URL, "%.*s%s%s", (int)keep, wb.url,
                     link[0] != '/' && link[0] != '?' && keep == host ? "/" : "", link);
    }
    if (n <= 0 || (size_t)n >= URL)
        return 0;
    to[strcspn(to, "#")] = '\0';
    memcpy(wb.url, to, URL);
    return 1;
}

/* DuckDuckGo wraps results in its own redirect: take the real address out. */
static void unwrap(void)
{
    char *at = strstr(wb.url, "duckduckgo.com/l/?uddg=");
    if (!at)
        return;
    const char *p = at + strlen("duckduckgo.com/l/?uddg=");
    size_t n = 0;
    while (*p && *p != '&' && n + 1 < sizeof wb.next) {
        unsigned v;
        if (*p == '%' && sscanf(p + 1, "%2x", &v) == 1 && p[1] && p[2])
            wb.next[n++] = (char)v, p += 3;
        else
            wb.next[n++] = *p++;
    }
    wb.next[n] = '\0';
    memcpy(wb.url, wb.next, n + 1);
}

static void reset_page(void)
{
    wb.len = 0;
    wb.full = 0;
    wb.links = 0;
    wb.url_used = 0;
    wb.state = wb.skip = wb.pre = wb.space = wb.newlines = wb.link_open = wb.utf_more = 0;
}

/* Fetches wb.url into the page. Returns 0, or what went wrong. `head` stops after the headers. */
static const char *fetch(int head)
{
    for (int hops = 0; hops < 6; hops++) {
        int secure, port, status = 0, chunked = 0, moved = 0;
        const char *path = split(&secure, &port);
        if (!path)
            return "bad address";
        int r = dial(secure, port);
        if (r != PLAT_OK) {
            hang_up();
            return r == PLAT_ENOENT ? "no such server" : r == PLAT_ENODEV ? "no network (see wifi)"
                   : r == PLAT_ETIMEDOUT ? "no answer" : "secure connection failed";
        }
        int n = snprintf(wb.request, sizeof wb.request,
                         "%s %s%.*s HTTP/1.1\r\nHost: %s\r\nUser-Agent: picoos/1 (text browser)\r\n"
                         "Accept: text/html,text/plain\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",
                         head ? "HEAD" : "GET", *path == '/' ? "" : "/", (int)strcspn(path, "#"), path, wb.host);
        if (n >= (int)sizeof wb.request || send_all(wb.request, (size_t)n) != PLAT_OK) {
            hang_up();
            return "could not send";
        }
        reset_page();
        wb.plain = 0;

        size_t line = 0;
        int in_body = 0, chunk_state = 0; /* chunked: 0 size, 1 data, 2 end of data */
        unsigned long left = 0;
        long got;
        while (!wb.full && (got = receive()) > 0) {
            for (long i = 0; i < got && !wb.full; i++) {
                unsigned char c = wb.raw[i];
                if (!in_body) {
                    if (c != '\n') {
                        if (c != '\r' && line + 1 < sizeof wb.head)
                            wb.head[line++] = (char)c;
                        continue;
                    }
                    wb.head[line] = '\0';
                    if (!line) {
                        in_body = 1;
                    } else if (!status) {
                        const char *sp = strchr(wb.head, ' ');
                        for (sp = sp ? sp + 1 : ""; *sp >= '0' && *sp <= '9'; sp++)
                            status = status * 10 + *sp - '0';
                    } else if (begins(wb.head, "date: ")) {
                        clock_sync(wb.head + 6);
                    } else if (begins(wb.head, "content-type: ")) {
                        wb.plain = !strstr(wb.head, "html");
                        if (!begins(wb.head + 14, "text/") && !strstr(wb.head, "html") && !strstr(wb.head, "json") &&
                            !strstr(wb.head, "xml")) {
                            hang_up();
                            return "not a text page";
                        }
                    } else if (begins(wb.head, "transfer-encoding: ")) {
                        chunked = strstr(wb.head, "chunked") != NULL;
                    } else if (begins(wb.head, "location: ") && status / 100 == 3) {
                        moved = resolve(wb.head + 10);
                    }
                    line = 0;
                    continue;
                }
                if (chunked) {
                    if (chunk_state == 0) {
                        int h = lower(c);
                        if (c == '\n') {
                            chunk_state = left ? 1 : 3;
                        } else if ((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f')) {
                            if (!line)
                                left = left * 16 + (unsigned long)(h <= '9' ? h - '0' : h - 'a' + 10);
                        } else if (c != '\r') {
                            line = 1; /* an extension: ignore the rest */
                        }
                        continue;
                    }
                    if (chunk_state == 2) {
                        if (c == '\n')
                            chunk_state = 0, line = 0;
                        continue;
                    }
                    if (chunk_state == 3)
                        continue;
                    if (!--left)
                        chunk_state = 2;
                }
                if (wb.plain) {
                    wb.pre = 1;
                    if (c != '\r')
                        utf8(c);
                } else {
                    html(c);
                }
            }
            if (chunk_state == 3 || (head && in_body) || (moved && in_body))
                break;
            if (plat_poll_byte() == 3)
                break;
        }
        hang_up();
        if (moved)
            continue;
        if (!status)
            return "no answer";
        if (head)
            return NULL;
        close_link();
        if (status >= 400 && !wb.len)
            return "the server refused";
        return NULL;
    }
    return "too many redirects";
}

int web_time(void)
{
    borrow();
    snprintf(wb.url, sizeof wb.url, "http://example.com/");
    return !fetch(1) && plat_time() >= 1000000000LL;
}

/* ---- the pager ---- */

/* Where the screen line starting at `at` ends; *next is where the following one starts. */
static size_t line_end(size_t at, int cols, size_t *next)
{
    size_t i = at, space = 0;
    while (i < wb.len && wb.text[i] != '\n' && i - at < (size_t)cols) {
        if (wb.text[i] == ' ')
            space = i;
        i++;
    }
    if (i >= wb.len) {
        *next = wb.len;
    } else if (wb.text[i] == '\n' || wb.text[i] == ' ') {
        *next = i + 1;
    } else if (space > at) {
        i = space;
        *next = space + 1;
    } else {
        *next = i;
    }
    return i;
}

static size_t line_before(size_t top, int cols)
{
    size_t at = 0, next;
    while (at < top) {
        line_end(at, cols, &next);
        if (next >= top)
            break;
        at = next;
    }
    return at;
}

static void draw(size_t top, int rows, int cols, const char *note)
{
    term_puts("\x1b[?25l\x1b[H\x1b[2J");
    size_t at = top, next;
    for (int r = 0; r < rows - 1 && at < wb.len; r++, at = next) {
        size_t end = line_end(at, cols, &next);
        term_put(wb.text + at, end - at);
        term_puts("\r\n");
    }
    char status[128];
    char seq[16];
    snprintf(seq, sizeof seq, "\x1b[%d;1H", rows);
    term_puts(seq);
    snprintf(status, sizeof status, "%s", note[0] ? note : "number+Enter link  b back  g go  / search  s save  q quit");
    if ((int)strlen(status) >= cols)
        status[cols - 1] = '\0';
    term_puts("\x1b[7m");
    term_text(status);
    term_puts("\x1b[0m\x1b[?25h");
}

/* Reads a line on the status row. Esc or ^C gives 0. */
static int ask(int rows, const char *prompt, char *out, size_t n)
{
    char seq[24];
    snprintf(seq, sizeof seq, "\x1b[%d;1H\x1b[K", rows);
    term_puts(seq);
    term_puts(prompt);
    size_t len = 0;
    for (;;) {
        int k = term_key();
        if (k == KEY_ENTER)
            break;
        if (k == KEY_EOF || k == 3 || k == 27 || k == KEY_NONE)
            return 0;
        if (k == KEY_BACKSPACE && len) {
            len--;
            term_puts("\b \b");
        } else if (k >= 32 && k < 127 && len + 1 < n) {
            out[len++] = (char)k;
            term_putc((char)k);
        }
    }
    out[len] = '\0';
    return len > 0;
}

static void search_url(const char *words)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = (size_t)snprintf(wb.url, sizeof wb.url, "https://lite.duckduckgo.com/lite/?q=");
    for (const unsigned char *p = (const unsigned char *)words; *p && n + 4 < sizeof wb.url; p++) {
        if ((lower(*p) >= 'a' && lower(*p) <= 'z') || (*p >= '0' && *p <= '9'))
            wb.url[n++] = (char)*p;
        else
            wb.url[n++] = '%', wb.url[n++] = hex[*p >> 4], wb.url[n++] = hex[*p & 15];
    }
    wb.url[n] = '\0';
}

/* An address as typed: without http it gets https; words become a search. */
static void typed(const char *s)
{
    if (begins(s, "http://") || begins(s, "https://"))
        snprintf(wb.url, sizeof wb.url, "%s", s);
    else if (strchr(s, '.') && !strchr(s, ' '))
        snprintf(wb.url, sizeof wb.url, "https://%s", s);
    else
        search_url(s);
}

static void remember(const char *url)
{
    if (wb.backs == BACK) {
        memmove(wb.back[0], wb.back[1], (BACK - 1) * URL);
        wb.backs--;
    }
    snprintf(wb.back[wb.backs++], URL, "%s", url);
}

static void browse(void)
{
    char *shown = wb.shown, *input = wb.input, *note = wb.note;
    size_t top = 0;
    int number = 0, rows, cols;
    plat_screen_size(&rows, &cols);
    term_puts("\x1b[?1049h");
    int load = 1;
    shown[0] = '\0';
    wb.backs = 0;
    note[0] = '\0';
    for (;;) {
        if (load) {
            load = 0;
            term_puts("\x1b[H\x1b[2Jloading ");
            term_text(wb.url);
            term_flush();
            const char *why = fetch(0);
            if (why) {
                reset_page();
                for (const char *p = why; *p; p++)
                    put(*p);
            }
            snprintf(shown, sizeof wb.shown, "%s", wb.url);
            top = 0;
            if (wb.full)
                snprintf(note, sizeof wb.note, "page cut at 24 KB");
        }
        draw(top, rows, cols, note);
        note[0] = '\0';
        int k = term_key();
        size_t next;
        if (k == 'q' || k == 3 || k == KEY_EOF) {
            break;
        } else if (k >= '0' && k <= '9') {
            number = number * 10 + k - '0';
            if (number > LINKS)
                number = 0;
            snprintf(note, sizeof wb.note, "link %d", number);
            continue;
        } else if (k == KEY_ENTER && number) {
            if (number <= wb.links) {
                snprintf(wb.url, sizeof wb.url, "%s", shown);
                if (resolve(wb.urls + wb.link_at[number - 1])) {
                    unwrap();
                    remember(shown);
                    load = 1;
                } else {
                    snprintf(note, sizeof wb.note, "cannot open that kind of link");
                }
            }
        } else if (k == KEY_DOWN || k == KEY_ENTER) {
            line_end(top, cols, &next);
            if (next < wb.len)
                top = next;
        } else if (k == KEY_UP) {
            top = line_before(top, cols);
        } else if (k == ' ' || k == KEY_RIGHT) {
            size_t at = top;
            for (int r = 0; r < rows - 2 && at < wb.len; r++, at = next)
                line_end(at, cols, &next);
            if (at < wb.len)
                top = at;
        } else if (k == KEY_LEFT) {
            for (int r = 0; r < rows - 2; r++)
                top = line_before(top, cols);
        } else if (k == 'b' && wb.backs) {
            snprintf(wb.url, sizeof wb.url, "%s", wb.back[--wb.backs]);
            load = 1;
        } else if (k == 'g' || k == '/') {
            if (ask(rows, k == 'g' ? "go to: " : "search: ", input, sizeof wb.input)) {
                remember(shown);
                if (k == 'g')
                    typed(input);
                else
                    search_url(input);
                load = 1;
            }
        } else if (k == 's') {
            if (ask(rows, "save as: ", input, OS_NAME_MAX)) {
                int r = fs_resolve("/", input, wb.path);
                if (r == PLAT_OK)
                    r = fs_save(wb.path, wb.text, wb.len);
                snprintf(note, sizeof wb.note, "%s", r == PLAT_OK ? "saved" : fs_error(r));
            }
        }
        number = 0;
    }
    term_puts("\x1b[?1049l");
}

void web_cmd(int argc, char **argv)
{
    borrow();
    char *words = wb.words;
    size_t used = 0;
    words[0] = '\0';
    for (int i = 1; i < argc && used < sizeof wb.words; i++)
        used += (size_t)snprintf(words + used, sizeof wb.words - used, "%s%s", i > 1 ? " " : "", argv[i]);
    int searching = !strcmp(argv[0], "search");
    if (!words[0] && !searching)
        plat_browse("home"); /* returns only without the browser: then the small one here */
    if (!words[0]) {
        term_puts(searching ? "search: " : "web address: ");
        size_t n = 0;
        for (;;) {
            int k = term_key();
            if (k == KEY_ENTER)
                break;
            if (k == KEY_EOF || k == 3 || k == 27) {
                say("");
                return;
            }
            if (k == KEY_BACKSPACE && n) {
                n--;
                term_puts("\b \b");
            } else if (k >= 32 && k < 127 && n + 1 < sizeof wb.words) {
                words[n++] = (char)k;
                term_putc((char)k);
            }
        }
        words[n] = '\0';
        say("");
        if (!n)
            return;
    }
    char ask[sizeof wb.words + 1];
    snprintf(ask, sizeof ask, "%s%s", searching ? "?" : "", words);
    plat_browse(ask);
    if (plat_wifi_state() == PLAT_WIFI_OFF || plat_wifi_state() == PLAT_WIFI_JOINING) {
        for (int i = 0; i < 150 && plat_wifi_state() == PLAT_WIFI_JOINING; i++)
            plat_sleep(100);
    }
    if (searching)
        search_url(words);
    else
        typed(words);
    browse();
}
