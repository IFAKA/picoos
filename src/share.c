/* share: files to and from a phone on the same Wi-Fi, over a web page this serves while the command runs. Plain http:
 * whoever can listen on that network can read it.
 *
 * The phone types the 6-digit code from this screen once and gets a random cookie; without it no name and no byte goes
 * out. Names that start with a dot hold keys: never listed, sent or written. */
#include <stdio.h>
#include <string.h>

#include "http.h"
#include "os.h"

enum { HEAD = 2048, CHUNK = 1460, HEAD_MS = 3000, STALL_MS = 10000, IDLE_MS = 10 * 60 * 1000, TRIES = 5 };
#define UPLOAD_MAX 1048320L /* all the Pico's files together */
#define DRAIN_MAX (8 * UPLOAD_MAX)

#define TOP "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">" \
    "<title>Pico</title><style>:root{color-scheme:light dark}body{font:18px sans-serif;margin:16px;" \
    "word-break:break-all}a,input,textarea,button{display:block;width:100%;box-sizing:border-box;font:inherit;" \
    "padding:14px;margin:8px 0}a{border:1px solid #888;border-radius:8px;text-decoration:none}</style>"
static const char login_page[] =
    "<form method=post action=/><p>Code on the Pico's screen<input name=c inputmode=numeric maxlength=6 required "
    "pattern=[0-9]{6} autofocus><button>Open</button></form>";
static const char send_page[] =
    "<p>Send files<input type=file multiple onchange=up(this.files)><textarea id=t rows=3 placeholder=\"Text for the "
    "Pico\"></textarea><button onclick=say()>Send text</button><p id=m></p><script>"
    "async function put(u,b){try{let r=await fetch(u,{method:'PUT',body:b});return r.ok?'':await r.text()}"
    "catch(e){return u+': failed '}}"
    "async function up(l){let e='';for(let f of l){m.textContent='Sending '+f.name;"
    "e+=f.size>1048320?f.name+': too big (1 MB at most) ':await put(encodeURIComponent(f.name),f)}"
    "if(e)m.textContent=e;else location.reload()}"
    "async function say(){m.textContent=await put('/shared.txt',t.value+'\\n')||'Sent'}</script>";

struct request {
    char *method, *target;
    const char *host, *origin, *cookie;
    long length; /* -1: not told */
};

struct share {
    char head[HEAD], io[CHUNK];
    const char *extra; /* body bytes that came with the head */
    size_t extra_len, len;
    long todo;         /* body bytes not read yet */
    char base[OS_PATH_MAX], only[OS_NAME_MAX]; /* the shared directory; the one file in it, or "" */
    char path[OS_PATH_MAX];
    char authority[32], code[7], cookie[33];
    fs_writer file;
    int wrong, stop, lost;
    unsigned idle_ms, last;
};

static struct share *s; /* in the lent RAM */

static int stop_asked(void)
{
    int ringing = alerts_tick();
    while (!s->stop && plat_key_ready(0)) {
        int k = plat_read_key();
        if (ringing && k != KEY_EOF)
            alerts_dismiss(), ringing = 0;
        else if (k == 'q' || k == 3 || k == 27 || k == KEY_EOF)
            s->stop = 1;
    }
    return s->stop;
}

/* ---- what goes out ---- */

static void flush(void)
{
    if (s->len && !s->lost && plat_tcp_send(s->io, s->len) != PLAT_OK)
        s->lost = 1;
    s->len = 0;
}

static void put(const char *p, size_t n)
{
    while (n) {
        if (s->len == CHUNK)
            flush();
        size_t k = CHUNK - s->len < n ? CHUNK - s->len : n;
        memcpy(s->io + s->len, p, k);
        s->len += k;
        p += k;
        n -= k;
    }
}

static void say(const char *p) { put(p, strlen(p)); }

static void say_html(const char *p)
{
    for (; *p; p++) {
        const char *as = *p == '&' ? "&amp;" : *p == '<' ? "&lt;" : *p == '>' ? "&gt;" : *p == '"' ? "&quot;" :
                         *p == '\'' ? "&#39;" : NULL;
        if (as)
            say(as);
        else
            put(p, 1);
    }
}

static int plain_in_url(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr("._-~", c));
}

static void say_url(const char *p, int slashes)
{
    for (; *p; p++) {
        char hex[4];
        snprintf(hex, sizeof hex, "%%%02X", (unsigned char)*p);
        if (plain_in_url(*p) || (slashes && *p == '/'))
            put(p, 1);
        else
            say(hex);
    }
}

static void begin(const char *status, const char *type)
{
    s->len = 0;
    say("HTTP/1.1 ");
    say(status);
    say("\r\nContent-Type: ");
    say(type);
    say("\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n");
}

static void reply(const char *status, const char *text)
{
    begin(status, "text/plain; charset=utf-8");
    say("\r\n");
    say(text);
}

static void page(const char *status)
{
    begin(status, "text/html; charset=utf-8");
    say("\r\n" TOP);
}

static void moved(const char *to) /* to: a plain path */
{
    begin("303 See Other", "text/plain");
    say("Location: ");
    say_url(to, 1);
    say("/\r\n\r\n");
}

/* ---- what comes in ---- */

/* The next bytes of the request's body, or -1: cut off, stalled, or stopped here. */
static long body_read(char *to, size_t n)
{
    long got = 0;
    if ((long)n > s->todo)
        n = (size_t)s->todo;
    if (s->extra_len) {
        got = (long)(s->extra_len < n ? s->extra_len : n);
        memcpy(to, s->extra, (size_t)got);
        s->extra += got;
        s->extra_len -= (size_t)got;
    }
    for (unsigned from = plat_millis(); !got && plat_millis() - from < STALL_MS && !stop_asked();)
        got = plat_tcp_recv(to, n, 100);
    if (got <= 0)
        return -1;
    s->todo -= got;
    return got;
}

static int read_head(void)
{
    size_t n = 0;
    for (unsigned from = plat_millis(); n < HEAD - 1 && plat_millis() - from < HEAD_MS && !stop_asked();) {
        long got = plat_tcp_recv(s->head + n, HEAD - 1 - n, 100);
        if (got < 0)
            return 0;
        n += (size_t)got;
        s->head[n] = '\0';
        char *end = strstr(s->head, "\r\n\r\n");
        if (end) {
            s->extra = end + 4;
            s->extra_len = n - (size_t)(end + 4 - s->head);
            return 1;
        }
        if (memchr(s->head, '\0', n)) /* a head has none; the body after it may */
            break;
    }
    return 0;
}

/* The head, cut into its parts in place. 0: not a request. */
static int parse(char *line, struct request *r)
{
    char *end = strstr(line, "\r\n"), *sp, *sp2;
    memset(r, 0, sizeof *r);
    r->length = -1;
    r->host = r->origin = r->cookie = "";
    *end = '\0';
    if (!(sp = strchr(line, ' ')) || !(sp2 = strchr(sp + 1, ' ')) || sp[1] != '/' || strncmp(sp2 + 1, "HTTP/1.", 7))
        return 0;
    *sp = *sp2 = '\0';
    r->method = line;
    r->target = sp + 1;
    for (line = end + 2; (end = strstr(line, "\r\n")) != NULL && end != line; line = end + 2) {
        *end = '\0';
        char *value = strchr(line, ':');
        if (!value)
            return 0;
        for (value++; *value == ' ' || *value == '\t'; value++)
            ;
        if (http_begins(line, "host:"))
            r->host = value;
        else if (http_begins(line, "origin:"))
            r->origin = value;
        else if (http_begins(line, "cookie:"))
            r->cookie = value;
        else if (http_begins(line, "transfer-encoding:"))
            return 0;
        else if (http_begins(line, "content-length:")) {
            long n = 0;
            if (!*value)
                return 0;
            for (; *value; value++) {
                if (*value < '0' || *value > '9')
                    return 0;
                if (n < 100000000L)
                    n = n * 10 + (*value - '0');
            }
            r->length = n;
        }
    }
    return 1;
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* The target as a path below the shared directory, decoded in place. 0: it has a part that is empty or starts with a
 * dot (so no "..", "//" or key file, however it was written), or a control byte. */
static int clean(char *target)
{
    char *to = target;
    for (const char *p = target; *p && *p != '?' && *p != '#'; p++) {
        unsigned c = (unsigned char)*p;
        if (c == '%') {
            int a = hex(p[1]), b = a < 0 ? -1 : hex(p[2]);
            if (b < 0)
                return 0;
            c = (unsigned)(a * 16 + b);
            p += 2;
        }
        if (c < 32 || c == 127)
            return 0;
        *to++ = (char)c;
    }
    *to = '\0';
    for (const char *p = target; *p; p++)
        if (p[0] == '/' && (p[1] == '/' || p[1] == '.'))
            return 0;
    return 1;
}

static int same(const char *a, const char *b, size_t n) /* takes as long whether it is nearly right or not */
{
    unsigned d = 0;
    while (n--)
        d |= (unsigned char)(a[n] ^ b[n]);
    return !d;
}

static int has_cookie(const char *p)
{
    while (*p) {
        size_t n = strcspn(p, ";");
        if (n == 34 && !strncmp(p, "s=", 2) && same(p + 2, s->cookie, 32))
            return 1;
        p += n;
        p += strspn(p, "; ");
    }
    return 0;
}

/* ---- the requests ---- */

static void line(const char *what, const char *name, long size, const char *why)
{
    char text[64];
    term_puts(what);
    term_text(name);
    snprintf(text, sizeof text, " %ld bytes: %s%s\n", size, why ? "failed, " : "done", why ? why : "");
    term_puts(text);
    term_flush();
}

static void login(const struct request *r)
{
    char body[9] = "";
    size_t n = 0;
    long got;
    while (r->length == 8 && n < 8 && (got = body_read(body + n, 8 - n)) > 0)
        n += (size_t)got;
    if (n == 8 && !strncmp(body, "c=", 2) && same(body + 2, s->code, 6)) {
        begin("303 See Other", "text/plain");
        say("Location: /\r\nSet-Cookie: s=");
        say(s->cookie);
        say("; Path=/; HttpOnly; SameSite=Strict\r\n\r\n");
    } else if (++s->wrong < TRIES) {
        page("403 Forbidden");
        say("<p>Wrong code.");
        say(login_page);
    } else {
        reply("403 Forbidden", "Too many wrong codes. Sharing has stopped.");
        term_puts("too many wrong codes\n");
        s->stop = 1;
    }
}

static void item(const char *name, const plat_info *info, void *ctx)
{
    (void)ctx;
    if (name[0] == '.' || (info->type != PLAT_FILE && info->type != PLAT_DIR) || (s->only[0] && strcmp(name, s->only)))
        return;
    say("<a href=\"");
    say_url(name, 0);
    say(info->type == PLAT_DIR ? "/\">" : "\">");
    say_html(name);
    if (info->type == PLAT_DIR) {
        say("/");
    } else {
        char size[32];
        snprintf(size, sizeof size, " <small>%ld %s</small>", info->size < 1024 ? info->size : info->size / 1024,
                 info->size < 1024 ? "B" : "KB");
        say(size);
    }
    say("</a>");
}

/* s->path = the shared directory + rel ("/a/b", "/a/" or "/"), without a last slash. 0: too long. */
static int place(const char *rel)
{
    size_t n = strlen(rel);
    if (n && rel[n - 1] == '/')
        n--;
    int len = snprintf(s->path, sizeof s->path, "%s%.*s", strcmp(s->base, "/") ? s->base : "", (int)n, rel);
    if (!len)
        strcpy(s->path, "/");
    return len < OS_PATH_MAX;
}

static void download(const char *rel)
{
    plat_info info;
    int slash = rel[strlen(rel) - 1] == '/', root = !rel[1];
    int ok = place(rel) && (!s->only[0] || root || !strcmp(rel + 1, s->only)) && plat_stat(s->path, &info) == PLAT_OK;
    if (ok && info.type == PLAT_DIR) {
        if (!slash) {
            moved(rel);
            return;
        }
        page("200 OK");
        if (!root)
            say("<a href=../>up</a>");
        plat_list(s->path, item, NULL);
        if (!s->only[0])
            say(send_page);
        return;
    }
    int h = ok && !slash && info.type == PLAT_FILE ? plat_open(s->path, PLAT_READ) : -1;
    if (h < 0) {
        reply("404 Not Found", "not found");
        return;
    }
    const char *name = strrchr(rel, '/') + 1;
    char length[48];
    begin("200 OK", "application/octet-stream");
    snprintf(length, sizeof length, "Content-Length: %ld\r\n", info.size);
    say(length);
    say("Content-Disposition: attachment; filename*=UTF-8''");
    say_url(name, 0);
    say("\r\n\r\n");
    flush();
    long left = info.size, got;
    while (left > 0 && !s->lost && !stop_asked() && (got = plat_read(h, s->io, CHUNK)) > 0) {
        s->len = (size_t)(got < left ? got : left);
        left -= (long)s->len;
        flush();
    }
    plat_close(h);
    line("sent ", name, info.size, left || s->lost ? "cut off" : NULL);
}

/* s->path = dir/name, or dir/name-2.ext and so on when that is taken; long names are cut before the extension. */
static int free_name(const char *dir, const char *name)
{
    size_t n = strlen(name);
    const char *dot = strrchr(name, '.');
    size_t ext = dot && dot != name && strlen(dot) <= 10 ? strlen(dot) : 0;
    size_t stem = n - ext, most = OS_NAME_MAX - 1 - ext - 3; /* room for "-99" */
    if (stem > most)
        for (stem = most; stem && (name[stem] & 0xC0) == 0x80; stem--) /* not inside a letter */
            ;
    for (int i = 1; i < 100; i++) {
        char number[8] = "";
        if (i > 1)
            snprintf(number, sizeof number, "-%d", i);
        int len = snprintf(s->path, sizeof s->path, "%s/%.*s%s%s", strcmp(dir, "/") ? dir : "", (int)stem, name, number,
                           name + n - ext);
        plat_info info;
        if (len >= OS_PATH_MAX)
            return PLAT_ENAMETOOLONG;
        int err = plat_stat(s->path, &info);
        if (err != PLAT_OK)
            return err == PLAT_ENOENT ? PLAT_OK : err;
    }
    return PLAT_EEXIST;
}

static void upload(char *rel, long length)
{
    char *name = strrchr(rel, '/') + 1, dir[OS_PATH_MAX];
    plat_info info;
    const char *why = NULL, *status = "200 OK";
    if (s->only[0]) {
        status = "403 Forbidden", why = "only one file is shared";
    } else if (length < 0) {
        status = "411 Length Required", why = "no length";
    } else if (!*name) {
        status = "400 Bad Request", why = "no name";
    } else if (length > UPLOAD_MAX) {
        status = "413 Too Large", why = "too big: the Pico holds 1 MB of files";
    } else {
        name[-1] = '\0'; /* rel is now the directory */
        if (!place(rel) || plat_stat(s->path, &info) != PLAT_OK || info.type != PLAT_DIR)
            status = "404 Not Found", why = "no such directory";
    }
    if (!why) {
        strcpy(dir, s->path);
        int err = free_name(dir, name);
        if (err == PLAT_OK)
            err = fs_begin(&s->file, s->path);
        while (err == PLAT_OK && s->todo > 0) {
            long got = body_read(s->io, CHUNK);
            if (got < 0) {
                why = "cut off";
                break;
            }
            fs_put(&s->file, s->io, (size_t)got);
            err = s->file.err;
        }
        if (err == PLAT_OK && !why)
            err = fs_commit(&s->file);
        else
            fs_abort(&s->file);
        if (err != PLAT_OK)
            why = fs_error(err);
        if (why)
            status = "500 Failed";
        else
            name = strrchr(s->path, '/') + 1;
    }
    line("got ", name, length < 0 ? 0 : length, why);
    begin(status, "text/plain; charset=utf-8");
    say("\r\n");
    say(name);
    say(": ");
    say(why ? why : "saved");
}

static void serve(void)
{
    struct request r;
    s->len = s->extra_len = 0;
    s->todo = 0;
    s->lost = 0;
    if (!read_head())
        return;
    if (!parse(s->head, &r)) {
        reply("400 Bad Request", "bad request");
        return;
    }
    s->last = plat_millis();
    s->todo = r.length > 0 ? r.length : 0;
    int in = has_cookie(r.cookie), get = !strcmp(r.method, "GET");
    int ours = http_begins(r.origin, "http://") && !strcmp(r.origin + 7, s->authority); /* no other web page posts */
    if (strcmp(r.host, s->authority)) { /* nor gets in under another name */
        reply("403 Forbidden", "open the address on the Pico's screen");
    } else if (!get && !ours) {
        reply("403 Forbidden", "not from this page");
    } else if (!strcmp(r.method, "POST") && !strcmp(r.target, "/")) {
        login(&r);
    } else if (!in) {
        page(get && !strcmp(r.target, "/") ? "200 OK" : "403 Forbidden");
        say(login_page);
    } else if (!get && strcmp(r.method, "PUT")) {
        reply("405 Method Not Allowed", "no");
    } else if (!clean(r.target)) {
        reply("404 Not Found", "not found (names with a dot are private)");
    } else if (get) {
        download(r.target);
    } else {
        upload(r.target, r.length);
    }
}

static int private_path(const char *p)
{
    return strstr(p, "/.") != NULL;
}

void share_cmd(const char *path, const char *shown)
{
    static const char hexes[] = "0123456789abcdef";
    plat_info info;
    unsigned char random[20];
    int err = plat_stat(path, &info);
    s = plat_lent();
    memset(s, 0, sizeof *s);
    if (err == PLAT_OK && info.type != PLAT_FILE && info.type != PLAT_DIR)
        err = PLAT_EINVAL;
    if (err != PLAT_OK || private_path(path)) {
        term_error(1);
        term_puts("share: ");
        term_text(shown);
        term_puts(": ");
        term_puts(err != PLAT_OK ? fs_error(err) : "names with a dot are private");
        term_puts("\n");
        term_error(0);
        return;
    }
    strcpy(s->base, path);
    if (info.type == PLAT_FILE) {
        char *slash = strrchr(s->base, '/');
        snprintf(s->only, sizeof s->only, "%s", slash + 1);
        slash[slash == s->base] = '\0';
    }
    unsigned number = 4294000000u; /* above this the low digits would not be even */
    while (number >= 4294000000u && plat_random(random, sizeof random) == PLAT_OK)
        memcpy(&number, random + 16, sizeof number);
    if (number >= 4294000000u) {
        term_puts("share: no random numbers\n");
        return;
    }
    snprintf(s->code, sizeof s->code, "%06u", number % 1000000u);
    for (int i = 0; i < 32; i++)
        s->cookie[i] = hexes[(random[i / 2] >> (i % 2 * 4)) & 15];
    s->idle_ms = IDLE_MS;
#ifdef ASK_TEST /* the tests do not wait 10 minutes */
    char ms[8] = "";
    if (fs_slurp("/.share_idle", ms, sizeof ms - 1) > 0)
        sscanf(ms, "%u", &s->idle_ms);
#endif
    char ip[16] = "";
    http_net_wait();
    int port = plat_tcp_listen(80, ip);
    if (port < 0) {
        term_puts(port == PLAT_ENODEV ? "share: not connected (see wifi)\n" : "share: cannot listen\n");
        return;
    }
    if (port == 80)
        snprintf(s->authority, sizeof s->authority, "%s", ip);
    else
        snprintf(s->authority, sizeof s->authority, "%s:%d", ip, port);
    term_puts("sharing ");
    term_text(path);
    term_puts("\nopen http://");
    term_puts(s->authority);
    term_puts("/ on the phone\ncode ");
    term_puts(s->code);
    term_puts("\nplain http: others on this Wi-Fi could read it\nq stops\n");
    term_flush();
    s->last = plat_millis();
    while (!stop_asked() && plat_millis() - s->last < s->idle_ms) {
        if (plat_tcp_accept(100) != 1)
            continue;
        serve();
        flush();
        unsigned from = plat_millis(); /* take what the phone still sends, or closing throws the answer away */
        if (s->todo <= DRAIN_MAX)
            while (s->todo > 0 && !s->lost && plat_millis() - from < 60000 && body_read(s->io, CHUNK) > 0)
                ;
        plat_tcp_close();
    }
    plat_tcp_unlisten();
    memset(s, 0, sizeof *s); /* the next one to borrow this does not find the cookie */
    term_puts("sharing stopped\n");
}
