/* A text browser: pages over http.c, HTML to plain text with numbered links,
 * and a pager. Its buffers are in the lent RAM, only while it is open. The server's certificate is NOT checked,
 * so nothing secret is ever sent: only GET, no cookies, no logins. */
#include <stdio.h>
#include <string.h>

#include "http.h"
#include "os.h"

#define PAGE (24 * 1024)
#define LINKS 96
#define URLS 6144
#define URL HTTP_URL
#define BACK 6
#define TAG 768

static struct web {
    struct http http; /* http.url: the page */
    fs_writer file;   /* get */
    size_t got;
    int bad_type;
    char next[URL];

    char text[PAGE];
    size_t len, keep; /* keep: a mail's headers, not part of its page */
    int full, hang; /* hang: see web_text_hang() */
    char urls[URLS];
    size_t url_used, link_at[LINKS];
    int links;

    char back[BACK][URL];
    int backs;
    char shown[URL], input[160], note[96], path[OS_PATH_MAX], words[OS_LINE_MAX];

    /* HTML reader */
    int state, quote, skip, pre;
    char tag[TAG], entity[10];
    size_t tag_len, entity_len;
    int space, newlines, link_open, plain;
    unsigned utf;
    int utf_more;
} *open_wb;
#define wb (*open_wb)
_Static_assert(sizeof wb <= LENT_MAIL, "mail and ask stand above the web in the lent RAM");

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

static void unicode(unsigned u)
{
    if (u < 128)
        visible((char)u);
    else {
        const char *s = term_ascii(u);
        if (wb.len + strlen(s) + 2 > PAGE) /* half a letter is worse than none */
            wb.full = 1;
        else
            while (*s)
                visible(*s++);
    }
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
        if ((*p != ' ' && *p != '\n' && *p != '\t') || !http_begins(p + 1, name) || p[1 + len] != '=')
            continue;
        const char *v = p + 2 + len;
        char quote = *v == '"' || *v == '\'' ? *v++ : 0;
        size_t used = 0;
        while (*v && (quote ? *v != quote : *v != ' ' && *v != '>')) {
            if (*v == '&' && http_begins(v, "&amp;")) {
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
        wb.len = wb.keep;
        wb.url_used = 0;
        wb.links = wb.link_open = wb.full = wb.newlines = wb.space = 0;
        return;
    }

    if (!strcmp(name, "a")) {
        close_link();
        if (closing || wb.links >= LINKS || !attribute("href", wb.next, sizeof wb.next))
            return;
        size_t need = strlen(wb.next) + 1;
        if (wb.next[0] == '#' || http_begins(wb.next, "javascript:") || wb.url_used + need > URLS)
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

/* ---- addresses ---- */

/* DuckDuckGo wraps results in its own redirect: take the real address out. */
static void unwrap(void)
{
    char *at = strstr(wb.http.url, "duckduckgo.com/l/?uddg=");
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
    memcpy(wb.http.url, wb.next, n + 1);
}

static void reset_page(void)
{
    wb.len = wb.keep = 0;
    wb.full = 0;
    wb.links = 0;
    wb.url_used = 0;
    wb.state = wb.skip = wb.pre = wb.space = wb.newlines = wb.link_open = wb.utf_more = 0;
}

/* ---- a text that mail.c brings, read and shown like a page ---- */

void web_text_new(void)
{
    borrow();
}

void web_text_kind(int is_html)
{
    close_link();
    wb.keep = wb.len;
    wb.plain = wb.pre = !is_html;
    wb.newlines = wb.len ? 2 : 0;
    wb.state = wb.skip = wb.space = wb.utf_more = 0;
}

void web_text_hang(void)
{
    wb.hang = 2;
}

int web_text_byte(unsigned char c)
{
    if (!wb.plain)
        html(c);
    else if (c != '\r')
        utf8(c);
    return !wb.full;
}

char *web_text(size_t *len)
{
    *len = wb.len;
    return wb.text;
}

void web_text_cut(size_t len)
{
    wb.len = len;
    wb.full = 0;
}

static int page_start(struct http *h)
{
    int html_page = strstr(h->type, "html") != NULL;
    wb.plain = wb.pre = h->type[0] && !html_page;
    wb.bad_type = wb.plain && !http_begins(h->type, "text/") && !strstr(h->type, "json") && !strstr(h->type, "xml");
    return !wb.bad_type;
}

static int page_data(struct http *h, const char *s, size_t n)
{
    (void)h;
    while (n-- && web_text_byte((unsigned char)*s++))
        ;
    return !wb.full;
}

static const char *run(const char *method, int (*start)(struct http *), int (*data)(struct http *, const char *, size_t))
{
    wb.http.method = method;
    wb.http.wait_ms = 15000;
    wb.http.start = start;
    wb.http.data = data;
    return http_run(&wb.http);
}

/* Fetches the address into the page. Returns 0, or what went wrong. */
static const char *fetch(void)
{
    reset_page();
    wb.bad_type = 0;
    const char *why = run("GET", page_start, page_data);
    close_link();
    if (wb.bad_type)
        return "not a text page (get ADDRESS saves it)";
    if (wb.len)
        return NULL; /* cut or not: what came is worth reading */
    return why ? why : wb.http.status >= 400 ? "the server refused" : NULL;
}

int web_time(void)
{
    borrow();
    snprintf(wb.http.url, URL, "http://example.com/");
    return !run("HEAD", NULL, NULL) && plat_time() >= 1000000000LL;
}

static void failed(const char *cmd, const char *why)
{
    term_error(1);
    term_puts(cmd);
    term_puts(": ");
    say(why);
    term_error(0);
}

/* ---- the pager ---- */

/* How far in the screen line starting at `at` stands: not at all where the text has a new line */
static int indent(size_t at)
{
    return at && wb.text[at - 1] != '\n' ? wb.hang : 0;
}

/* Where the screen line starting at `at` ends; *next is where the following one starts. */
size_t web_line_end(size_t at, int cols, size_t *next)
{
    size_t i = at, space = 0;
    cols -= indent(at);
    for (int col = 0; i < wb.len && wb.text[i] != '\n' && col < cols; col++) {
        if (wb.text[i] == ' ')
            space = i;
        i = term_next(wb.text, wb.len, i);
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

size_t web_line_before(size_t top, int cols)
{
    size_t at = top ? top - 1 : 0, next;
    while (at && wb.text[at - 1] != '\n') /* a screen line starts after a new line: no need to walk from the top */
        at--;
    while (at < top) {
        web_line_end(at, cols, &next);
        if (next >= top)
            break;
        at = next;
    }
    return at;
}

void web_draw(size_t top, int rows, int cols, const char *note)
{
    term_puts("\x1b[?25l\x1b[H\x1b[2J");
    size_t at = top, next;
    for (int r = 0; r < rows - 1 && at < wb.len; r++, at = next) {
        size_t end = web_line_end(at, cols, &next);
        term_put("  ", (size_t)indent(at));
        term_put(wb.text + at, end - at);
        term_puts("\r\n");
    }
    char status[128];
    char seq[16];
    snprintf(seq, sizeof seq, "\x1b[%d;1H", rows);
    term_puts(seq);
    snprintf(status, sizeof status, "%s", note[0] ? note : "N Enter link  b back  o go  / search  s save  q quit");
    term_cut(status, (size_t)cols - 1);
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
    return term_line(prompt, out, n, 0) > 0;
}

static void search_url(const char *words)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = (size_t)snprintf(wb.http.url, URL, "https://lite.duckduckgo.com/lite/?q=");
    for (const unsigned char *p = (const unsigned char *)words; *p && n + 4 < URL; p++) {
        if ((lower(*p) >= 'a' && lower(*p) <= 'z') || (*p >= '0' && *p <= '9'))
            wb.http.url[n++] = (char)*p;
        else
            wb.http.url[n++] = '%', wb.http.url[n++] = hex[*p >> 4], wb.http.url[n++] = hex[*p & 15];
    }
    wb.http.url[n] = '\0';
}

/* An address as typed: without http it gets https; words become a search. */
static void typed(const char *s)
{
    if (http_begins(s, "http://") || http_begins(s, "https://"))
        snprintf(wb.http.url, URL, "%s", s);
    else if (strchr(s, '.') && !strchr(s, ' '))
        snprintf(wb.http.url, URL, "https://%s", s);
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

/* For | and >, and for `ask`: the whole text, then where its links go. */
static void print_page(void)
{
    term_data(wb.text, wb.len);
    term_putc('\n');
    memcpy(wb.shown, wb.http.url, URL);
    for (int i = 0; i < wb.links; i++) {
        memcpy(wb.http.url, wb.shown, URL);
        if (!http_join(wb.http.url, wb.urls + wb.link_at[i]))
            continue;
        unwrap();
        char mark[16];
        snprintf(mark, sizeof mark, "[%d] ", i + 1);
        term_puts(mark);
        say(wb.http.url);
    }
}

/* loaded: the text is there already (a mail, which has no address) */
static void browse(int loaded)
{
    char *shown = wb.shown, *input = wb.input, *note = wb.note;
    size_t top = 0;
    int number = 0, rows, cols;
    plat_screen_size(&rows, &cols);
    term_puts("\x1b[?1049h");
    int load = !loaded;
    shown[0] = '\0';
    wb.backs = 0;
    for (;;) {
        if (load) {
            load = 0;
            term_puts("\x1b[H\x1b[2Jloading ");
            term_text(wb.http.url);
            term_flush();
            const char *why = fetch();
            if (why) {
                reset_page();
                for (const char *p = why; *p; p++)
                    put(*p);
            }
            snprintf(shown, sizeof wb.shown, "%s", wb.http.url);
            top = 0;
            if (wb.full)
                snprintf(note, sizeof wb.note, "page cut at 24 KB");
        }
        web_draw(top, rows, cols, note);
        note[0] = '\0';
        int k = term_key();
        size_t next;
        if (k == 'q' || k == 3 || k == KEY_EOF || (k == 27 && !wb.backs)) {
            break;
        } else if (k >= '0' && k <= '9') {
            number = number * 10 + k - '0';
            if (number > LINKS)
                number = 0;
            snprintf(note, sizeof wb.note, "link %d", number);
            continue;
        } else if (k == KEY_ENTER && number) {
            if (number <= wb.links) {
                snprintf(wb.http.url, URL, "%s", shown);
                if (http_join(wb.http.url, wb.urls + wb.link_at[number - 1])) {
                    unwrap();
                    remember(shown);
                    load = 1;
                } else {
                    snprintf(note, sizeof wb.note, "cannot open that kind of link");
                }
            }
        } else if (k == KEY_DOWN || k == 'j' || k == KEY_ENTER) {
            web_line_end(top, cols, &next);
            if (next < wb.len)
                top = next;
        } else if (k == KEY_UP || k == 'k') {
            top = web_line_before(top, cols);
        } else if (k == ' ' || k == 'n' || k == 'l' || k == KEY_RIGHT) {
            size_t at = top;
            for (int r = 0; r < rows - 2 && at < wb.len; r++, at = next)
                web_line_end(at, cols, &next);
            if (at < wb.len)
                top = at;
        } else if (k == 'g' || k == KEY_HOME) {
            top = 0;
        } else if (k == 'p' || k == 'h' || k == KEY_LEFT || k == 'G' || k == KEY_END) {
            top = k == 'G' || k == KEY_END ? wb.len : top;
            for (int r = 0; r < rows - 2; r++)
                top = web_line_before(top, cols);
        } else if ((k == 'b' || k == 27 || k == KEY_BACKSPACE) && wb.backs) {
            if (!wb.back[wb.backs - 1][0])
                break; /* back to the mail, which is gone from the page */
            memmove(wb.http.url, wb.back[--wb.backs], URL); /* same struct: snprintf may not */
            load = 1;
        } else if (k == 'o' || k == '/') {
            if (ask(rows, k == 'o' ? "go to: " : "search: ", input, sizeof wb.input)) {
                remember(shown);
                if (k == 'o')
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

/* noinline: this buffer is off the stack again before the text web starts its long way down to TLS */
__attribute__((noinline)) static int in_browser(const char *words, int searching)
{
    char ask[sizeof wb.words + 1]; /* not in the lent RAM: the browser takes that */
    snprintf(ask, sizeof ask, "%s%s", searching ? "?" : "", words);
    return plat_browse(ask) == PLAT_OK;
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
    if (!words[0] && term_captured()) {
        failed(argv[0], "needs words after it");
        return;
    }
    if (!words[0] && !searching)
        if (plat_browse("home") == PLAT_OK) /* the browser ran, in the RAM lent above; without it: the small one here */
            return;
    if (!words[0] && term_line(searching ? "search: " : "web address: ", words, sizeof wb.words, 0) <= 0)
        return;
    if (!term_captured() && in_browser(words, searching))
        return;
    http_net_wait();
    if (searching)
        search_url(words);
    else
        typed(words);
    if (!term_captured()) {
        browse(0);
        return;
    }
    const char *why = fetch();
    if (why)
        failed(argv[0], why);
    else
        print_page();
}

void web_text_show(const char *note)
{
    close_link();
    if (term_captured()) {
        print_page();
        return;
    }
    snprintf(wb.note, sizeof wb.note, "%s", wb.full ? "text cut at 24 KB" : note);
    browse(1);
}

/* ---- get ---- */

static int file_start(struct http *h)
{
    if (h->status >= 400)
        return 0;
    if (wb.path[0])
        fs_begin(&wb.file, wb.path);
    return !wb.path[0] || wb.file.err == PLAT_OK;
}

static int file_data(struct http *h, const char *s, size_t n)
{
    (void)h;
    if (!wb.path[0]) {
        term_data(s, n);
        return 1;
    }
    fs_put(&wb.file, s, n);
    if ((wb.got + n) / 65536 != wb.got / 65536 && !term_captured()) {
        char line[32];
        snprintf(line, sizeof line, "\r%lu KB", (unsigned long)(wb.got + n) / 1024);
        term_puts(line);
        term_flush();
    }
    wb.got += n;
    return wb.file.err == PLAT_OK;
}

void web_get(const char *address, const char *path)
{
    borrow();
    wb.file.h = -1;
    snprintf(wb.path, sizeof wb.path, "%s", path ? path : "");
    snprintf(wb.http.url, URL, "%s%s", http_begins(address, "http://") || http_begins(address, "https://") ? "" : "https://",
             address);
    http_net_wait();
    const char *why = run("GET", file_start, file_data);
    if (!why && wb.http.status >= 400)
        why = wb.http.status == 404 ? "not found on the server" : "the server refused";
    if (!why && wb.path[0] && wb.http.whole && !wb.http.length) /* an empty file calls neither */
        file_start(&wb.http);
    if (!why && wb.file.err != PLAT_OK)
        why = fs_error(wb.file.err);
    if (why)
        fs_abort(&wb.file);
    else if (wb.path[0] && fs_commit(&wb.file) != PLAT_OK)
        why = fs_error(wb.file.err);
    if (wb.got >= 65536 && !term_captured())
        term_puts("\r\x1b[K");
    if (why) {
        failed("get", why);
    } else if (wb.path[0]) {
        char line[40];
        term_text(wb.path);
        snprintf(line, sizeof line, ": %lu bytes\n", (unsigned long)wb.got);
        term_puts(line);
    }
}
