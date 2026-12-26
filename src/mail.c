/* `mail`: reads over IMAP and sends over SMTP, both inside TLS with the server's certificate checked, because the
 * password goes with them. A message is read as it comes, into the page of the text web, and the rest of it is not
 * fetched once its text is there. What is written stands in /mail.txt, so the editor and a second try work on it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "os.h"

#define ACCOUNT "/.mail" /* address, password, IMAP server, SMTP server: one a line */
#define DRAFT "/mail.txt"
#define ROWS 15
#define WAIT_MS 30000
#define DEPTH 4              /* parts inside parts */
#define DRAFT_MAX (32 * 1024)
#define QUOTE 1500           /* of the message in a reply */
#define KEPT 24              /* newest messages of a thread, from each of the two mailboxes */
#define PART 65536           /* of each message of a thread; its text comes before its files */
#define PEOPLE 900           /* all the addresses of To or Cc; a line of a mail has at most 998 */

static unsigned uids[ROWS]; /* of the last list, so that `mail 3` is the third of what was shown */
static int listed;

struct row {
    unsigned uid;
    int here, unread;
    char day[8], from[28], subject[90];
};

struct piece { /* of a thread */
    unsigned uid, when;
    unsigned size : 30, sent : 1, unread : 1;
};

struct talk {
    unsigned uid;            /* of the message it was asked with */
    int n, more;             /* more: older ones were left out */
    char gmail[24], sent[100], subject[90], refs[200], parent[200];
    struct piece list[2 * KEPT];
};

static struct mail {
    char address[128], pass[128], imap[96], smtp[96], host[96];
    unsigned char raw[1024]; /* came, or (in out()) goes */
    size_t at, got;
    char line[1024];
    size_t n;                /* of line */
    int eol;                 /* the line came to its end */
    long left;               /* bytes of a literal still to come; -1: not in one */
    const char *why;
    char said[160];          /* what the server answered to an error */
    int brief;               /* a message of a thread: sender and date are its only headers */

    /* the message */
    char head[900];          /* one header, its lines joined */
    size_t head_len;
    int in_head, bol, depth, reading, found, full;
    int coding, latin;       /* of the part */
    unsigned bits;
    int bit_count;
    size_t mark;             /* where its text starts in the page */
    char bound[DEPTH][72];
    char from[256], reply_to[256], to[256], cc[256], subject[256], date[48], id[200], type[200], encoding[24],
        disposition[24];
    union {
        struct row rows[ROWS];
        struct talk talk;
    };
} *open_m;
#define m (*open_m)
_Static_assert(LENT_MAIL + sizeof m <= LENT_ASK, "ask stands above mail in the lent RAM");
_Static_assert(LENT_ASK + DRAFT_MAX <= PLAT_LENT, "the draft must fit in the lent RAM");

size_t mail_ram(void)
{
    return sizeof uids + sizeof listed + sizeof open_m + sizeof(void *); /* and d */
}

/* Not merged into mail_cmd: its frame stays under all the others, down to TLS, on a 4 KB stack. */
#define APART __attribute__((noinline))

size_t mail_lent(void)
{
    return sizeof m;
}

static void borrow(void)
{
    open_m = (struct mail *)((char *)plat_lent() + LENT_MAIL);
    memset(open_m, 0, sizeof m);
    m.left = -1;
}

static void failed(const char *why)
{
    term_error(1);
    term_puts("mail: ");
    term_text(why);
    term_putc('\n');
    term_error(0);
}

static void say(const char *s)
{
    term_puts(s);
    term_putc('\n');
}

/* ---- the connection ---- */

/* "HOST" or "HOST:PORT" */
static const char *dial(const char *server, int port, int secure)
{
    size_t n = strcspn(server, ":");
    snprintf(m.host, sizeof m.host, "%.*s", (int)n, server);
    if (server[n])
        port = atoi(server + n + 1);
    const struct root *roots = link_roots;
#ifdef ASK_TEST /* the server of the tests; never in what goes on the board */
    if (!strcmp(m.host, "127.0.0.1"))
        roots = NULL;
#endif
    m.at = m.got = 0;
    m.left = -1;
    int r = link_open(m.host, port, secure, roots, LINK_ROOTS);
    return r == PLAT_OK ? NULL : http_why(r);
}

static char sending;

/* One byte from the server, or -1 and m.why. */
static int get(void)
{
    if (m.at == m.got) {
        long n = 0;
        m.at = m.got = 0;
        for (int waited = 0; !n; waited += 250) {
            if (sending ? plat_poll_byte() == 3 : term_stop_key(1)) /* a mail on its way: only ^C */
                return m.why = "stopped", -1;
            if (waited >= WAIT_MS)
                return m.why = "no answer", -1;
            n = link_recv(m.raw, sizeof m.raw, 250);
        }
        if (n < 0)
            return m.why = "the connection was cut", -1;
        m.got = (size_t)n;
    }
    return m.raw[m.at++];
}

/* A line, or as much of it as fits (then m.eol is 0), in m.line. 0: the connection failed. */
static int line(void)
{
    m.n = 0;
    m.eol = 0;
    while (m.n + 1 < sizeof m.line && m.left && !m.eol) {
        int c = get();
        if (c < 0)
            return 0;
        if (m.left > 0)
            m.left--;
        if (c == '\n')
            m.eol = 1;
        else
            m.line[m.n++] = (char)c;
    }
    if (m.eol && m.n && m.line[m.n - 1] == '\r')
        m.n--;
    m.line[m.n] = '\0';
    return 1;
}

static const char *refused(const char *text)
{
    snprintf(m.said, sizeof m.said, "the server says: %.140s", text);
    return m.said;
}

/* ---- reading a message ---- */

static void byte(unsigned c) /* of the text, in its own character set */
{
    static const unsigned short windows[32] = { /* 0x80.. of windows-1252, which is also what many call latin-1 */
        0x20AC, '?', '\'', 'f', '"', 0x2026, '+', '+', '^', '%', 'S', '<', 'O', '?', 'Z', '?',
        '?', '\'', '\'', '"', '"', 0x2022, 0x2013, 0x2014, '~', '?', 's', '>', 'o', '?', 'z', 'Y' };
    if (!m.latin || c < 128) {
        m.full |= !web_text_byte((unsigned char)c);
        return;
    }
    if (c < 160)
        c = windows[c - 128];
    if (c >= 0x800) {
        web_text_byte((unsigned char)(0xE0 | c >> 12));
        web_text_byte((unsigned char)(0x80 | (c >> 6 & 63)));
    } else if (c >= 128) {
        web_text_byte((unsigned char)(0xC0 | c >> 6));
    }
    m.full |= !web_text_byte((unsigned char)(c < 128 ? c : 0x80 | (c & 63)));
}

static void base64(char c)
{
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *p = c ? strchr(set, c) : NULL;
    if (!p)
        return;
    m.bits = m.bits << 6 | (unsigned)(p - set);
    if ((m.bit_count += 6) >= 8)
        byte(m.bits >> (m.bit_count -= 8) & 255);
}

static int hex(const char *s) /* two digits, or -1 */
{
    int v = 0;
    for (int i = 0; i < 2; i++) {
        int c = s[i] | 32, d = s[i] >= '0' && s[i] <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0)
            return -1;
        v = v * 16 + d;
    }
    return v;
}

static int is_latin(const char *charset)
{
    return http_begins(charset, "iso-8859-1") || http_begins(charset, "windows-1252") || http_begins(charset, "cp1252");
}

/* A header's text goes to the page, with its =?utf-8?q?...?= words decoded. No control byte comes out of it. */
static void words(const char *s)
{
    int was = m.latin;
    while (*s) {
        const char *set = s + 2, *how = s[0] == '=' && s[1] == '?' ? strchr(set, '?') : NULL;
        const char *text = how && how[1] && how[2] == '?' ? how + 3 : NULL, *end = text ? strstr(text, "?=") : NULL;
        m.latin = end && is_latin(set);
        if (!end) {
            byte((unsigned char)*s < 32 ? ' ' : (unsigned char)*s);
            s++;
            continue;
        }
        size_t from, to;
        web_text(&from);
        m.bits = 0;
        m.bit_count = 0;
        for (const char *p = text; p < end; p++) {
            int v = *p == '=' && end - p > 2 ? hex(p + 1) : -1;
            if ((how[1] | 32) == 'b')
                base64(*p);
            else if (v >= 0)
                byte((unsigned)v), p += 2;
            else
                byte(*p == '_' ? ' ' : (unsigned char)*p);
        }
        for (char *page = web_text(&to); from < to; from++)
            if ((unsigned char)page[from] < 32)
                page[from] = ' ';
        s = end + 2;
        size_t blank = strspn(s, " \t"); /* between two such words it is not part of the text */
        if (blank && s[blank] == '=' && s[blank + 1] == '?')
            s += blank;
    }
    m.latin = was;
}

/* The same into `out`; the page is only used on the way. */
static void words_to(const char *s, char *out, size_t size)
{
    size_t from, to;
    web_text(&from);
    web_text_kind(0);
    words(s);
    const char *page = web_text(&to);
    snprintf(out, size, "%.*s", (int)(to - from), page + from);
    web_text_cut(from);
}

/* The value of `name` in "text/plain; charset=utf-8; boundary="x y"" */
static void parameter(const char *s, const char *name, char *out, size_t size)
{
    size_t len = strlen(name), n = 0;
    out[0] = '\0';
    for (; (s = strchr(s, ';')); ) {
        s += 1 + strspn(s + 1, " \t");
        if (!http_begins(s, name) || s[len] != '=')
            continue;
        s += len + 1;
        int quoted = *s == '"';
        for (s += quoted; *s && (quoted ? *s != '"' : *s != ';' && *s != ' ' && *s != '\t') && n + 1 < size; s++) {
            if (quoted && *s == '\\' && s[1])
                s++;
            out[n++] = *s;
        }
        out[n] = '\0';
        return;
    }
}

static void header_done(void)
{
    static const struct {
        const char *name;
        size_t at, size;
        int part; /* 1: every part has its own; 0: the message's; 2: the same, and only a thread needs it */
    } known[] = {
#define FIELD(name, field, part) { name, offsetof(struct mail, field), sizeof m.field, part }
        FIELD("from:", from, 0), FIELD("reply-to:", reply_to, 0), FIELD("to:", to, 0), FIELD("cc:", cc, 0),
        FIELD("subject:", subject, 0), FIELD("date:", date, 0), FIELD("message-id:", id, 0),
        FIELD("references:", talk.refs, 2), FIELD("in-reply-to:", talk.parent, 2),
        FIELD("content-type:", type, 1), FIELD("content-transfer-encoding:", encoding, 1),
        FIELD("content-disposition:", disposition, 1),
#undef FIELD
    };
    m.head[m.head_len] = '\0';
    m.head_len = 0;
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) {
        size_t len = strlen(known[i].name);
        char *to = (char *)open_m + known[i].at;
        if (http_begins(m.head, known[i].name) && (known[i].part == 2 ? m.brief : known[i].part || !m.depth) && !*to)
            snprintf(to, known[i].size, "%s", m.head + len + strspn(m.head + len, " \t"));
    }
}

static void header_line(int start)
{
    const char *s = m.line;
    if (start && *s != ' ' && *s != '\t')
        header_done();
    for (; *s && m.head_len + 1 < sizeof m.head; s++)
        m.head[m.head_len++] = *s;
}

static void show_header(const char *name, const char *value)
{
    if (!*value)
        return;
    while (*name)
        web_text_byte((unsigned char)*name++);
    words(value);
    web_text_byte('\n');
}

static void part_starts(void) /* its headers are over */
{
    if (!m.found && !m.depth) { /* found is 0 only here: the message's own headers come first */
        m.found = 1;
        web_text_kind(0);
        show_header(m.brief ? "---- " : "From: ", m.from[0] || !m.brief ? m.from : "?");
        if (!m.brief) {
            show_header("To: ", m.to);
            show_header("Cc: ", m.cc);
        }
        show_header(m.brief ? "" : "Date: ", m.date);
        if (!m.brief)
            show_header("Subject: ", m.subject);
        web_text_byte('\n');
    }
    int html = http_begins(m.type, "text/html");
    m.reading = 0;
    if (http_begins(m.type, "multipart/")) {
        if (m.depth < DEPTH)
            parameter(m.type, "boundary", m.bound[m.depth], sizeof m.bound[0]);
        if (m.depth < DEPTH && m.bound[m.depth][0])
            m.depth++;
        return;
    }
    if ((m.type[0] && !html && !http_begins(m.type, "text/plain")) || http_begins(m.disposition, "attachment"))
        return;
    char charset[24];
    parameter(m.type, "charset", charset, sizeof charset);
    m.latin = is_latin(charset);
    m.coding = http_begins(m.encoding, "base64") ? 'b' : http_begins(m.encoding, "quoted-printable") ? 'q' : 0;
    m.bits = 0;
    m.bit_count = 0;
    web_text_kind(html);
    web_text(&m.mark);
    m.reading = 1;
}

static int part_ends(void) /* 1: its text is what the reader wants */
{
    size_t end, i = m.mark;
    const char *page = web_text(&end);
    if (!m.reading)
        return 0;
    m.reading = 0;
    while (i < end && (page[i] == ' ' || page[i] == '\n'))
        i++;
    if (i < end)
        return m.found = 2;
    web_text_cut(m.mark);
    return 0;
}

static void text_line(void)
{
    size_t n = m.n;
    if (m.coding == 'b') {
        for (size_t i = 0; i < n; i++)
            base64(m.line[i]);
        return;
    }
    int soft = 0;
    if (m.coding == 'q') {
        while (n && m.eol && (m.line[n - 1] == ' ' || m.line[n - 1] == '\t'))
            n--;
        soft = n && m.eol && m.line[n - 1] == '=';
        n -= (size_t)soft;
    }
    for (size_t i = 0; i < n; i++) {
        int v = m.coding == 'q' && m.line[i] == '=' && i + 2 < n ? hex(m.line + i + 1) : -1;
        byte(v >= 0 ? (unsigned)v : (unsigned char)m.line[i]);
        i += v >= 0 ? 2 : 0;
    }
    if (m.eol && !soft)
        byte('\n');
}

/* One line of the message. Returns 1 when its text is there, so the rest need not come. */
static int message_line(void)
{
    int start = m.bol;
    m.bol = m.eol;
    for (int d = m.depth; start && d-- && m.line[0] == '-' && m.line[1] == '-';) {
        size_t n = strlen(m.bound[d]);
        const char *rest = m.line + 2 + n;
        if (strncmp(m.line + 2, m.bound[d], n))
            continue;
        int last = rest[0] == '-' && rest[1] == '-';
        if (rest[last * 2 + strspn(rest + last * 2, " \t")])
            continue;
        if (part_ends())
            return 1;
        m.depth = d + !last;
        m.in_head = !last;
        m.head_len = 0;
        m.type[0] = m.encoding[0] = m.disposition[0] = '\0';
        return 0;
    }
    if (m.in_head) {
        if (start && !m.n) {
            header_done();
            m.in_head = 0;
            part_starts();
        } else {
            header_line(start);
        }
    } else if (m.reading) {
        text_line();
        return m.full;
    }
    return 0;
}

/* ---- IMAP ---- */

/* Sends "a WORDS" and leaves the answers to the caller. */
static const char *command(const char *words)
{
    char tag[] = "a ";
    return link_send(tag, 2) != PLAT_OK || link_send(words, strlen(words)) != PLAT_OK || link_send("\r\n", 2) != PLAT_OK
               ? "could not send"
               : NULL;
}

static unsigned number_after(const char *name)
{
    const char *p = strstr(m.line, name);
    return p ? (unsigned)strtoul(p + strlen(name), NULL, 10) : 0;
}

/* The next line that is not inside a literal. 1: an answer, 0: the last one, or m.why. A literal after it: m.left. */
static int answer(void)
{
    m.why = NULL;
    if (!line())
        return 0;
    if (!strncmp(m.line, "a ", 2)) {
        if (strncmp(m.line, "a OK", 4))
            m.why = refused(m.line + 2);
        return 0;
    }
    while (!m.eol) /* too long to matter */
        if (!line())
            return 0;
    const char *p = m.n && m.line[m.n - 1] == '}' ? strrchr(m.line, '{') : NULL;
    if (p)
        m.left = strtol(p + 1, NULL, 10);
    return 1;
}

static int literal_line(void) /* 0 at its end; m.why when the connection failed */
{
    if (m.left > 0)
        return line();
    m.left = -1;
    return 0;
}

static const char *finish(void)
{
    while (answer())
        while (literal_line())
            ;
    return m.why;
}

/* "..." of IMAP */
static size_t quoted(char *to, size_t n, size_t size, const char *s)
{
    if (n + 1 < size)
        to[n++] = '"';
    for (; *s && n + 3 < size; s++) {
        if (*s == '"' || *s == '\\')
            to[n++] = '\\';
        to[n++] = *s;
    }
    to[n++] = '"';
    to[n] = '\0';
    return n;
}

static int icloud(void)
{
    return http_begins(m.imap, "imap.mail.me.com");
}

/* Opens the inbox. *total: how many messages are in it. */
static const char *sign_in(unsigned *total)
{
    const char *why = dial(m.imap, 993, 1);
    if (why)
        return why;
    if (!line())
        return m.why;
    if (strncmp(m.line, "* OK", 4))
        return refused(m.line);
    char *to = m.line, *user = m.head; /* small frames from here down to TLS: the stack is 4 KB */
    snprintf(user, sizeof m.head, "%.*s", (int)strcspn(m.address, icloud() ? "@" : ""), m.address);
    size_t n = (size_t)snprintf(to, sizeof m.line, "LOGIN ");
    n = quoted(to, n, sizeof m.line, user);
    to[n++] = ' ';
    quoted(to, n, sizeof m.line, m.pass);
    why = command(to);
    memset(m.line, 0, sizeof m.line);
    if (why || (why = finish()))
        return why;
    if ((why = command("SELECT INBOX")))
        return why;
    while (answer())
        if (!strncmp(m.line, "* ", 2) && strstr(m.line, " EXISTS"))
            *total = (unsigned)strtoul(m.line + 2, NULL, 10);
    return m.why;
}

/* ---- the list ---- */

static void message_begins(void) /* forgets the last one */
{
    memset(m.head, 0, (size_t)((char *)m.rows - m.head));
    m.in_head = m.bol = 1;
}

/* "Ana Perez" of "Ana Perez" <ana@x.org>; without a name the address */
static void name_of(char *raw, char *out, size_t size)
{
    char *lt = strchr(raw, '<');
    if (lt && lt > raw + strspn(raw, " \"")) {
        *lt = '\0';
        for (char *p = raw; (p = strchr(p, '"')); )
            memmove(p, p + 1, strlen(p));
    }
    words_to(raw + strspn(raw, " <"), out, size);
    size_t n = strlen(out);
    while (n && (out[n - 1] == ' ' || out[n - 1] == '>'))
        out[--n] = '\0';
}

APART static const char *list(void)
{
    unsigned total = 0;
    const char *why = sign_in(&total);
    if (why)
        return why;
    listed = 0;
    if (!total) {
        say("no mail");
        return NULL;
    }
    unsigned from = total > ROWS ? total - ROWS + 1 : 1;
    char *text = m.head;
    snprintf(text, sizeof m.head, "FETCH %u:%u (UID FLAGS BODY.PEEK[HEADER.FIELDS (FROM SUBJECT DATE)])", from, total);
    if ((why = command(text)))
        return why;
    web_text_new();
    struct row *r = NULL;
    while (answer()) {
        if (!strncmp(m.line, "* ", 2)) {
            unsigned seq = (unsigned)strtoul(m.line + 2, NULL, 10);
            r = strstr(m.line, " FETCH ") && seq >= from && seq <= total ? &m.rows[total - seq] : NULL;
        }
        if (r && strstr(m.line, "UID "))
            r->uid = number_after("UID ");
        if (r && strstr(m.line, "FLAGS ("))
            r->unread = !strstr(m.line, "\\Seen");
        if (m.left < 0)
            continue;
        message_begins();
        while (literal_line())
            if (m.in_head && m.n)
                header_line(m.bol), m.bol = m.eol;
        if (m.why)
            return m.why;
        header_done();
        if (!r)
            continue;
        r->here = 1;
        const char *day = m.date + (strchr(m.date, ',') ? strcspn(m.date, ",") + 1 : 0);
        snprintf(r->day, sizeof r->day, "%2d %.3s", atoi(day), day + strcspn(day, "JFMASOND"));
        name_of(m.from, r->from, sizeof r->from);
        words_to(m.subject[0] ? m.subject : "(no subject)", r->subject, sizeof r->subject);
    }
    if (m.why)
        return m.why;
    int rows, cols;
    plat_screen_size(&rows, &cols);
    for (int i = 0; i < ROWS; i++) {
        r = &m.rows[i];
        uids[i] = r->uid;
        if (!r->here)
            continue;
        listed = i + 1;
        char *shown = m.line;
        int from = (int)term_bytes(r->from, strlen(r->from), 14); /* 14 characters, not bytes */
        int pad = 14 - (int)term_columns(r->from, (size_t)from);
        snprintf(shown, sizeof m.line, "%2d%c %-6s %.*s%*s %s", i + 1, r->unread ? '*' : ' ', r->day, from,
                         r->from, pad, "", r->subject);
        term_dots(shown, term_captured() || cols <= 0 ? sizeof m.line : (size_t)cols - 1);
        term_text(shown);
        term_putc('\n');
    }
    if (!term_captured())
        say("mail N opens one, also: mail thread N, mail reply N");
    return NULL;
}

/* ---- one message ---- */

/* Brings message number n of the list into the page of the text web. */
/* Asks for WHAT of message n of the list. */
static const char *ask_for(int n, unsigned total, const char *what)
{
    if (n <= listed && uids[n - 1])
        snprintf(m.head, sizeof m.head, "UID FETCH %u (%s)", uids[n - 1], what);
    else if ((unsigned)n <= total)
        snprintf(m.head, sizeof m.head, "FETCH %u (%s)", total - (unsigned)n + 1, what);
    else
        return "there is no message with that number";
    return command(m.head);
}

static const char gone[] = "that message is gone (mail: a new list)";

/* The message that was asked for goes to the page. more: other commands follow, so the rest of it is read too. */
static const char *receive(int more)
{
    message_begins();
    int came = 0, done = 0, cut = 0;
    while (!done && answer()) {
        came |= m.left >= 0;
        cut |= more && m.left == PART;
        while (!done && literal_line())
            done = message_line();
    }
    if (m.why)
        return m.why;
    if (!came)
        return gone;
    if (!done && !part_ends() && m.found < 2) {
        if (m.in_head) { /* not even an empty line after its headers */
            header_done();
            part_starts();
            m.reading = 0;
        }
        web_text_kind(0);
        for (const char *p = "(no text in this message)"; *p; p++)
            web_text_byte((unsigned char)*p);
    } else if (!done && cut) {
        for (const char *p = "\n(cut here)"; *p; p++)
            web_text_byte((unsigned char)*p);
    }
    if (done && more) {
        while (literal_line())
            ;
        return m.why ? m.why : finish();
    }
    return NULL;
}

APART static const char *fetch(int n)
{
    unsigned total = 0;
    const char *why = sign_in(&total);
    if (why || (why = ask_for(n, total, "BODY[]")))
        return why;
    web_text_new();
    return receive(0);
}

/* ---- a thread ---- */

static size_t next_line(const char *page, size_t at, size_t end)
{
    while (at < end && page[at++] != '\n')
        ;
    return at;
}

static size_t line_above(const char *page, size_t at, size_t from) /* at > from */
{
    for (at--; at > from && page[at - 1] != '\n'; at--)
        ;
    return at;
}

static int blank(const char *page, size_t at, size_t end)
{
    while (at < end && page[at] == ' ')
        at++;
    return at == end || page[at] == '\n';
}

static int starts(const char *page, size_t at, size_t end, const char *words) /* one of "a|b|c" */
{
    for (size_t n; *words; words += n + (words[n] == '|')) {
        n = strcspn(words, "|");
        if (end - at >= n && !memcmp(page + at, words, n))
            return 1;
    }
    return 0;
}

/* Where the copy of older messages starts that mail programs put under an answer, or `end`. Only what is surely one:
 * lines with > that end the text, Outlook's block of headers, and in HTML, which has no >, "On ... wrote:". */
static size_t copy_starts(const char *page, size_t from, size_t end)
{
    int html = http_begins(m.type, "text/html");
    int forward = http_begins(m.subject, "fw") || http_begins(m.subject, "rv:"); /* there the block is the news */
    size_t above = from;
    for (size_t at = from, next; at < end && !forward; above = blank(page, at, end) ? above : at, at = next) {
        next = next_line(page, at, end);
        if (starts(page, at, end, "-----") && end - at > 5 && (page[at + 5] | 32) >= 'a' && (page[at + 5] | 32) <= 'z')
            return at;
        if (starts(page, at, end, "From: |De: ") && starts(page, next, end, "Sent: |Date: |Enviado: |Enviado el: |Fecha: ") &&
            page[above] != '-')
            return page[above] == '_' ? above : at;
        if (html && starts(page, at, end, "On |El ")) {
            size_t stop = at;
            for (int i = 0; i < 3 && stop < end && !blank(page, stop, end); i++) {
                size_t line = stop, last = stop = next_line(page, stop, end);
                while (last > line && (page[last - 1] == '\n' || page[last - 1] == ' '))
                    last--;
                if (last - at > 6 && page[last - 1] == ':')
                    for (size_t k = last - at > 12 ? last - 12 : at; k < last; k++)
                        if (starts(page, k, last, "wrote:|escribi"))
                            return at;
            }
        }
    }
    size_t copy = end;
    for (size_t at = end; at > from;) {
        at = line_above(page, at, from);
        if (page[at] == '>')
            copy = at;
        else if (!blank(page, at, end))
            break;
    }
    if (copy == end)
        return end;
    size_t at = copy; /* "On ... Ana wrote:" above it, up to 3 lines, with a date or an address */
    while (at > from && blank(page, line_above(page, at, from), end))
        at = line_above(page, at, from);
    size_t last = at;
    while (last > from && (page[last - 1] == '\n' || page[last - 1] == ' '))
        last--;
    if (last == from || page[last - 1] != ':')
        return copy;
    size_t first = last;
    for (int i = 0; i < 4 && first > from; i++) {
        size_t line = line_above(page, first, from);
        if (blank(page, line, end))
            break;
        if (i == 3)
            return copy;
        first = line;
    }
    for (size_t k = first; k < last; k++)
        if (page[k] == '@' || (page[k] >= '0' && page[k] <= '9'))
            return first;
    return copy;
}

static void turn_round(char *s, size_t n)
{
    for (size_t i = 0; i < n / 2; i++) {
        char c = s[i];
        s[i] = s[n - 1 - i];
        s[n - 1 - i] = c;
    }
}

/* "17-Jul-2026 02:44:25 -0700" in seconds since 1970 */
static unsigned when_of(const char *s)
{
    static const char names[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char *p;
    long day = strtol(s, &p, 10), month = 0;
    if (strlen(p) < 23)
        return 0;
    while (month < 11 && strncmp(p + 1, names + month * 3, 3))
        month++;
    long year = strtol(p + 5, &p, 10), hour = strtol(p, &p, 10), minute = *p ? strtol(p + 1, &p, 10) : 0,
         second = *p ? strtol(p + 1, &p, 10) : 0, zone = strtol(p, NULL, 10);
    month -= 2; /* the year starts in March */
    if (month < 0)
        month += 12, year--;
    long days = year * 365 + year / 4 - year / 100 + year / 400 + (month * 153 + 2) / 5 + day - 1 - 719468;
    return (unsigned)days * 86400u + (unsigned)(hour * 3600 + minute * 60 + second - (zone / 100 * 60 + zone % 100) * 60);
}

/* Finds the messages in the open mailbox. The answer can be longer than m.line; of a long one the last uids, the newest. */
static const char *search(int sent)
{
    struct talk *t = &m.talk;
    int first = t->n, begins = 1, ours = 0;
    unsigned uid = 0;
    const char *why = command(m.head);
    while (!why) {
        if (!line())
            return m.why;
        const char *p = m.line;
        if (begins && !strncmp(p, "a ", 2)) {
            if (strncmp(p, "a OK", 4))
                return refused(p + 2);
            break;
        }
        if (begins) {
            ours = !strncmp(p, "* SEARCH", 8);
            p += ours ? 8 : 0;
        }
        for (begins = m.eol; ours; p++) {
            if (*p >= '0' && *p <= '9') {
                uid = uid * 10 + (unsigned)(*p - '0');
                continue;
            }
            if (!*p && !m.eol)
                break; /* the number may go on */
            if (uid && t->n - first == KEPT) {
                memmove(&t->list[first], &t->list[first + 1], (KEPT - 1) * sizeof t->list[0]);
                t->n--;
                t->more = 1;
            }
            if (uid)
                t->list[t->n++] = (struct piece){ .uid = uid, .sent = sent & 1 };
            uid = 0;
            if (!*p)
                break;
        }
    }
    return why;
}

/* Puts "WORDS 1,2,3" of the mailbox in m.head. 0: none. unread: only those. */
static size_t uid_list(const char *words_, int sent, int unread)
{
    size_t start = (size_t)snprintf(m.head, sizeof m.head, "%s ", words_), n = start;
    for (int i = 0; i < m.talk.n; i++)
        if (m.talk.list[i].sent == (unsigned)sent && (!unread || m.talk.list[i].unread))
            n += (size_t)snprintf(m.head + n, sizeof m.head - n, "%s%u", n > start ? "," : "", m.talk.list[i].uid);
    return n > start ? n : 0;
}
_Static_assert(KEPT * 11 + 80 < sizeof m.head, "a list of uids fits in m.head");

static const char *dates(int sent)
{
    size_t n = uid_list("UID FETCH", sent, 0);
    if (!n)
        return NULL;
    snprintf(m.head + n, sizeof m.head - n, " (UID FLAGS INTERNALDATE RFC822.SIZE)");
    const char *why = command(m.head);
    if (why)
        return why;
    while (answer()) {
        unsigned uid = number_after("UID ");
        const char *when = strstr(m.line, "INTERNALDATE \"");
        for (int i = 0; when && i < m.talk.n; i++) {
            struct piece *p = &m.talk.list[i];
            if ((int)p->sent != sent || p->uid != uid)
                continue;
            p->when = when_of(when + 14);
            p->size = number_after("RFC822.SIZE ") & 0x3FFFFFFF;
            p->unread = !strstr(m.line, "\\Seen");
        }
    }
    return m.why;
}

/* Which mailbox holds what was sent: the one the server marks so, else one with that name. */
static const char *find_sent(void)
{
    int marked = 0;
    const char *why = command("LIST \"\" \"*\"");
    if (why)
        return why;
    while (answer()) {
        const char *flag = strstr(m.line, "\\Sent"), *p = strstr(m.line, ") ");
        if (marked || strncmp(m.line, "* LIST (", 8) || !p || m.left >= 0)
            continue;
        flag = flag && flag < p ? flag : NULL;
        p = strchr(p + 2, ' '); /* after the sign between folders */
        if (!p || strlen(p + 1) >= sizeof m.talk.sent || (!flag && (m.talk.sent[0] || !strstr(p, "Sent"))))
            continue;
        marked = flag != NULL;
        snprintf(m.talk.sent, sizeof m.talk.sent, "%s", p + 1); /* as it came, with its quotes */
    }
    return m.why;
}

static const char *open_box(int sent)
{
    snprintf(m.head, sizeof m.head, sent ? "EXAMINE %s" : "SELECT INBOX", m.talk.sent);
    const char *why = command(m.head);
    return why ? why : finish();
}

/* What to look for: Gmail numbers its threads; elsewhere every answer names the first message. 0: nothing to go by. */
static int search_words(void)
{
    if (m.talk.gmail[0]) {
        snprintf(m.head, sizeof m.head, "UID SEARCH X-GM-THRID %s", m.talk.gmail);
        return 1;
    }
    const char *first = strchr(m.talk.refs[0] ? m.talk.refs : m.talk.parent[0] ? m.talk.parent : m.id, '<');
    size_t n = first ? strcspn(first, "> \t\"\\") : 0;
    if (!n || first[n] != '>')
        return 0;
    int len = (int)n + 1;
    snprintf(m.head, sizeof m.head,
             "UID SEARCH OR HEADER MESSAGE-ID \"%.*s\" OR HEADER REFERENCES \"%.*s\" HEADER IN-REPLY-TO \"%.*s\"", len, first,
             len, first, len, first);
    return 1;
}

/* Fills m.talk.list, the newest first. The inbox or the one of sent mail stays open: *open. */
APART static const char *find_thread(int n, int *open)
{
    struct talk *t = &m.talk;
    unsigned total = 0;
    int gmail = 0;
    const char *why = sign_in(&total);
    if (why || (why = command("CAPABILITY")))
        return why;
    while (answer())
        gmail |= strstr(m.line, " X-GM-EXT-1") != NULL;
    if (m.why)
        return m.why;
    why = ask_for(n, total, gmail ? "UID X-GM-THRID BODY.PEEK[HEADER.FIELDS (MESSAGE-ID REFERENCES IN-REPLY-TO SUBJECT)]"
                                  : "UID BODY.PEEK[HEADER.FIELDS (MESSAGE-ID REFERENCES IN-REPLY-TO SUBJECT)]");
    if (why)
        return why;
    message_begins();
    m.brief = 1;
    while (answer()) {
        const char *id = strstr(m.line, "X-GM-THRID ");
        if (id)
            snprintf(t->gmail, sizeof t->gmail, "%.*s", (int)strspn(id + 11, "0123456789"), id + 11);
        if (!t->uid)
            t->uid = number_after("UID ");
        while (literal_line())
            if (m.in_head && m.n)
                header_line(m.bol), m.bol = m.eol;
    }
    if (m.why)
        return m.why;
    header_done();
    if (!t->uid)
        return gone;
    words_to(m.subject[0] ? m.subject : "(no subject)", t->subject, sizeof t->subject);
    int known = search_words();
    if (known && (why = search(0)))
        return why;
    int here = 0;
    for (int i = 0; i < t->n; i++)
        here |= t->list[i].uid == t->uid;
    if (!here) /* a search that misses it still shows it */
        t->list[t->n < KEPT ? t->n++ : 0] = (struct piece){ .uid = t->uid };
    if ((why = dates(0)))
        return why;
    if (known && !(why = find_sent()) && t->sent[0]) {
        *open = 1;
        if ((why = open_box(1)))
            return why;
        search_words();
        if (!(why = search(1)))
            why = dates(1);
    }
    if (why)
        return why;
    for (int i = 1; i < t->n; i++)
        for (int k = i; k && t->list[k].when > t->list[k - 1].when; k--) {
            struct piece p = t->list[k];
            t->list[k] = t->list[k - 1];
            t->list[k - 1] = p;
        }
    int kept = 1;
    for (int i = 1; i < t->n; i++) { /* a mail to oneself stands in both */
        struct piece *a = &t->list[kept - 1], *b = &t->list[i];
        if (a->when != b->when || a->size != b->size || a->sent == b->sent)
            t->list[kept++] = *b;
    }
    t->n = kept;
    return NULL;
}

/* The message on the page from `begin` on loses its copy of older ones. 0: it does not fit. */
static int trim_piece(size_t begin)
{
    size_t end;
    char *page = web_text(&end);
    size_t copy = m.found == 2 ? copy_starts(page, m.mark, end) : end;
    int hidden = copy < end, full = m.full && !hidden;
    if (full)
        return 0;
    while (copy > begin && (page[copy - 1] == '\n' || page[copy - 1] == ' '))
        copy--;
    web_text_cut(copy);
    web_text_kind(0);
    int fits = 1;
    for (const char *p = hidden ? "\n[older text hidden]\n\n" : "\n\n"; *p; p++)
        fits = web_text_byte((unsigned char)*p);
    return fits;
}

/* The thread of message n on the page, oldest first. Read from the newest on, so that what does not fit is the oldest. */
APART static const char *thread(int n)
{
    static const char all[] = "oldest message first", some[] = "older ones not shown";
    _Static_assert(sizeof all == sizeof some, "one is written over the other");
    struct talk *t = &m.talk;
    int open = 0, shown = 0;
    web_text_new();
    const char *why = find_thread(n, &open);
    if (why)
        return why;
    web_text_new();
    web_text_kind(0);
    show_header("Subject: ", t->subject);
    size_t note, top, end;
    web_text(&note);
    show_header("", all);
    web_text_byte('\n');
    web_text(&top);
    for (int i = 0; i < t->n; i++) {
        struct piece *p = &t->list[i];
        size_t begin;
        web_text(&begin);
        if ((int)p->sent != open && (why = open_box(p->sent)))
            return why;
        open = p->sent;
        snprintf(m.head, sizeof m.head, "UID FETCH %u (BODY.PEEK[]<0.%d>)", p->uid, PART);
        if ((why = command(m.head)))
            return why;
        why = receive(1);
        if (why == gone)
            continue;
        if (why)
            return why;
        int fits = trim_piece(begin);
        if (!fits && shown) {
            web_text_cut(begin);
            t->more = 1;
            break;
        }
        web_text(&end);
        t->list[shown] = *p;
        t->list[shown++].size = (unsigned)(end - begin) & 0x3FFFFFFF;
        if (!fits) {
            t->more |= i + 1 < t->n;
            break;
        }
    }
    if (!shown)
        return gone;
    t->n = shown;
    size_t len = uid_list("UID STORE", 0, 1);
    if (len && (open == 0 || !open_box(0))) { /* what is on the page counts as read; no harm if that fails */
        len = uid_list("UID STORE", 0, 1);
        snprintf(m.head + len, sizeof m.head - len, " +FLAGS.SILENT (\\Seen)");
        if (!command(m.head))
            finish();
    }
    char *page = web_text(&end);
    if (t->more)
        memcpy(page + note, some, sizeof some - 1);
    turn_round(page + top, end - top); /* the messages change places, each keeps its own order */
    while (shown--) {
        turn_round(page + top, t->list[shown].size);
        top += t->list[shown].size;
    }
    return NULL;
}

/* ---- addresses ---- */

static int address_ok(const char *s)
{
    const char *at = strchr(s, '@');
    if (!at || at == s || !at[1] || strchr(at + 1, '@') || strlen(s) >= sizeof m.address)
        return 0;
    for (; *s; s++)
        if (*s <= 32 || *s == 127 || strchr("<>,;:\"\\()[]", *s))
            return 0;
    return 1;
}

/* The next address of "Ana <a@x.org>, b@y.org" into out. Returns what follows, NULL at the end, or "!" for a bad one. */
static const char *next_address(const char *s, char *out, size_t size)
{
    s += strspn(s, " \t,");
    if (!*s)
        return NULL;
    size_t n = strcspn(s, ",");
    const char *end = s + n, *lt = memchr(s, '<', n);
    if (lt) {
        s = lt + 1;
        n = strcspn(s, ">,");
        if (s[n] != '>' || s + n + 1 + strspn(s + n + 1, " \t") != end)
            return "!";
    }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    snprintf(out, size, "%.*s", (int)n, s);
    return n < size && address_ok(out) ? end : "!";
}

/* ---- sending ---- */

static struct draft {
    char *to, *cc, *subject, *answers, *body;
    char text[];
} *d; /* above ask's line: no talk is open while mail sends */

APART static const char *load_draft(void)
{
    d = (struct draft *)((char *)plat_lent() + LENT_ASK);
    size_t room = DRAFT_MAX - sizeof *d - 1;
    long n = fs_slurp(DRAFT, d->text, room);
    if (n == PLAT_ENOENT)
        return "nothing is written (mail new)";
    if (n < 0)
        return fs_error((int)n);
    if ((size_t)n == room)
        return "mail.txt is too long";
    d->text[n] = '\0';
    char *s = d->text;
    d->to = d->cc = d->subject = d->answers = s + n;
    while (*s && *s != '\n') {
        char *end = s + strcspn(s, "\n"), *next = *end ? end + 1 : end;
        *end = '\0';
        for (char *p = s; *p; p++)
            if ((unsigned char)*p < 32 || *p == 127)
                *p = ' ';
        char **to = http_begins(s, "to:")            ? &d->to
                    : http_begins(s, "cc:")          ? &d->cc
                    : http_begins(s, "subject:")     ? &d->subject
                    : http_begins(s, "in-reply-to:") ? &d->answers
                                                     : NULL;
        if (!to || end - s > PEOPLE)
            return "mail.txt must start with To:, Cc: and Subject: lines, then an empty line";
        *to = strchr(s, ':') + 1;
        *to += strspn(*to, " ");
        s = next;
    }
    d->body = *s ? s + 1 : s;
    if (d->answers[0] && (d->answers[0] != '<' || strcspn(d->answers, "> ") + 1 != strlen(d->answers)))
        d->answers = d->text + n;
    char one[sizeof m.address];
    int any = 0;
    for (int i = 0; i < 2; i++)
        for (const char *p = i ? d->cc : d->to; (p = next_address(p, one, sizeof one)); any++)
            if (*p == '!')
                return "an address in mail.txt is not right";
    return any ? NULL : "mail.txt has no address after To:";
}

static void people(const char *list, const char *before) /* the addresses that it really goes to */
{
    char one[sizeof m.address];
    for (const char *p = list; (p = next_address(p, one, sizeof one)); before = ", ") {
        term_puts(before);
        term_text(one);
    }
}

/* The answer to the last command. NULL when it starts with this digit. */
static const char *reply_of(char digit)
{
    do {
        if (!line())
            return m.why;
        while (!m.eol)
            if (!line())
                return m.why;
    } while (m.n > 3 && m.line[3] == '-');
    return m.line[0] == digit ? NULL : refused(m.line);
}

static const char *ask_server(const char *words, char digit)
{
    if (link_send(words, strlen(words)) != PLAT_OK || link_send("\r\n", 2) != PLAT_OK)
        return "could not send";
    return reply_of(digit);
}

static void out(const char *s, size_t n) /* the message, 1 KB at a time; m.why when it does not go */
{
    while (n && !m.why) {
        size_t part = sizeof m.raw - m.at < n ? sizeof m.raw - m.at : n;
        memcpy(m.raw + m.at, s, part);
        m.at += part;
        s += part;
        n -= part;
        if (m.at == sizeof m.raw) {
            m.at = 0;
            if (link_send(m.raw, sizeof m.raw) != PLAT_OK)
                m.why = "could not send";
        }
    }
}

static void outs(const char *s)
{
    out(s, strlen(s));
}

static void out_hex(unsigned char c)
{
    char text[4];
    snprintf(text, sizeof text, "=%02X", c);
    out(text, 3);
}

static void out_people(const char *name, const char *list)
{
    char one[sizeof m.address];
    for (const char *p = list; (p = next_address(p, one, sizeof one)); name = ",\r\n ") {
        outs(name);
        outs(one);
    }
    if (*list)
        outs("\r\n");
}

static void out_subject(const char *s)
{
    outs("Subject: ");
    int plain = !strstr(s, "=?");
    for (const char *p = s; *p; p++)
        plain &= (unsigned char)*p < 128;
    if (plain)
        outs(s);
    for (int n = 0; !plain && *s; n = 1) { /* words of at most 75, never cut inside a character */
        outs(n ? "\r\n =?utf-8?q?" : "=?utf-8?q?");
        for (n = 0; *s && (n < 40 || ((unsigned char)*s & 0xC0) == 0x80) && n < 60; s++) {
            int same = (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9');
            if (same)
                out(s, 1);
            else
                out_hex((unsigned char)*s);
            n += same ? 1 : 3;
        }
        outs("?=");
    }
    outs("\r\n");
}

static void out_body(const char *s) /* quoted-printable: short lines, no lone dot, any character */
{
    int col = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '\r')
            continue;
        if (c == '\n') {
            outs("\r\n");
            col = 0;
            continue;
        }
        if (col >= 70) {
            outs("=\r\n");
            col = 0;
        }
        int same = c > 32 && c < 127 && c != '=' && (col || c != '.');
        if (same || (c == ' ' && s[1] && s[1] != '\n' && s[1] != '\r'))
            out(s, 1), col++;
        else
            out_hex(c), col += 3;
    }
    outs("\r\n");
}

static const char *envelope(const char *list)
{
    char one[sizeof m.address], text[sizeof one + 16];
    for (const char *p = list; (p = next_address(p, one, sizeof one)); ) {
        snprintf(text, sizeof text, "RCPT TO:<%s>", one);
        const char *why = ask_server(text, '2');
        if (why)
            return why;
    }
    return NULL;
}

/* "AUTH PLAIN" and base64 of \0 address \0 password */
static void auth_line(void)
{
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned char *in = (unsigned char *)m.head;
    size_t a = strlen(m.address), b = strlen(m.pass), n = a + b + 2;
    memset(m.head, 0, sizeof m.head);
    memcpy(in + 1, m.address, a);
    memcpy(in + a + 2, m.pass, b);
    char *to = m.line + snprintf(m.line, sizeof m.line, "AUTH PLAIN ");
    for (size_t i = 0; i < n; i += 3) { /* what is past the end of in is 0 */
        unsigned v = (unsigned)in[i] << 16 | (unsigned)in[i + 1] << 8 | in[i + 2];
        for (int k = 0; k < 4; k++)
            *to++ = i + (size_t)k > n ? '=' : set[v >> (18 - 6 * k) & 63];
    }
    *to = '\0';
    memset(m.head, 0, sizeof m.head);
}

APART static const char *send_draft(void)
{
    static const char hello[] = "EHLO [127.0.0.1]";
    const char *port = strchr(m.smtp, ':'), *why;
    int later = port && (!strcmp(port, ":587") || strchr(port, '+')); /* plain first, then TLS; "+": at another port */
    if ((why = dial(m.smtp, 465, !later)) || (why = reply_of('2')) || (why = ask_server(hello, '2')))
        return why;
    if (later) {
        if ((why = ask_server("STARTTLS", '2')))
            return why;
        m.at = m.got = 0; /* what came before TLS is not to be believed */
        const struct root *roots = link_roots;
#ifdef ASK_TEST
        if (!strcmp(m.host, "127.0.0.1"))
            roots = NULL;
#endif
        if (link_secure(m.host, roots, LINK_ROOTS) != PLAT_OK)
            return http_why(PLAT_EIO);
        if ((why = ask_server(hello, '2')))
            return why;
    }
    auth_line();
    why = ask_server(m.line, '2');
    if (why)
        return why;
    char text[sizeof m.address + 16];
    snprintf(text, sizeof text, "MAIL FROM:<%s>", m.address);
    if ((why = ask_server(text, '2')) || (why = envelope(d->to)) || (why = envelope(d->cc)) ||
        (why = ask_server("DATA", '3')))
        return why;
    m.at = m.got = 0;
    m.why = NULL;
    outs("From: ");
    outs(m.address);
    outs("\r\n");
    out_people("To: ", d->to);
    out_people("Cc: ", d->cc);
    out_subject(d->subject);
    clock_stamp(m.date, sizeof m.date);
    if (m.date[0]) {
        outs("Date: ");
        outs(m.date);
        outs("\r\n");
    }
    unsigned char dice[8];
    if (!plat_random(dice, sizeof dice)) {
        outs("Message-ID: <");
        for (int i = 0; i < 8; i++) {
            snprintf(text, sizeof text, "%02x", dice[i]);
            outs(text);
        }
        outs(strchr(m.address, '@'));
        outs(">\r\n");
    }
    if (d->answers[0]) {
        outs("In-Reply-To: ");
        outs(d->answers);
        outs("\r\nReferences: ");
        outs(d->answers);
        outs("\r\n");
    }
    outs("MIME-Version: 1.0\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n");
    out_body(d->body);
    outs(".\r\n");
    if (!m.why && m.at && link_send(m.raw, m.at) != PLAT_OK)
        m.why = "could not send";
    m.at = 0;
    if (m.why)
        return m.why;
    if ((why = reply_of('2')))
        return why;
    link_send("QUIT\r\n", 6);
    return NULL;
}

static int yes(const char *question)
{
    term_puts(question);
    for (;;) {
        int k = term_key();
        if (k == 'y' || k == 'Y') {
            term_puts("yes\n");
            return 1;
        }
        if (k == 'n' || k == 'N' || k == 'q' || k == 3 || k == 27 || k == KEY_EOF) {
            term_puts("no\n");
            return 0;
        }
    }
}

/* ---- the account ---- */

static const struct provider {
    const char *domains; /* a name that ends in a dot has many endings */
    const char *imap, *smtp, *password;
} providers[] = {
    { " gmail.com googlemail.com ", "imap.gmail.com", "smtp.gmail.com",
      "Google wants an app password: myaccount.google.com/apppasswords" },
    { " icloud.com me.com mac.com ", "imap.mail.me.com", "smtp.mail.me.com:587",
      "Apple wants an app-specific password: account.apple.com" },
    { " yahoo. ymail.com rocketmail.com ", "imap.mail.yahoo.com", "smtp.mail.yahoo.com",
      "Yahoo wants an app password: login.yahoo.com/account/security" },
    { " fastmail.com fastmail.fm ", "imap.fastmail.com", "smtp.fastmail.com",
      "Fastmail wants an app password: its Settings, Privacy & Security" },
    { " outlook. hotmail. live. msn.com ", NULL, NULL, NULL },
};

static const struct provider *provider_of(const char *domain)
{
    char whole[100], start[100];
    snprintf(whole, sizeof whole, " %s ", domain);
    snprintf(start, sizeof start, " %.*s. ", (int)strcspn(domain, "."), domain);
    for (char *p = whole; *p; p++)
        *p = *p >= 'A' && *p <= 'Z' ? *p + 32 : *p;
    for (char *p = start; *p; p++)
        *p = *p >= 'A' && *p <= 'Z' ? *p + 32 : *p;
    for (size_t i = 0; i < sizeof providers / sizeof providers[0]; i++)
        if (strstr(providers[i].domains, whole) || strstr(providers[i].domains, start))
            return &providers[i];
    return NULL;
}

/* A password copied from a web page can bring spaces that cannot be seen (U+00A0, U+2000 to U+200F): take them out. */
static void drop_unseen(char *s)
{
    char *to = s;
    while (*s) {
        const unsigned char *u = (const unsigned char *)s;
        if (u[0] == 0xC2 && u[1] == 0xA0)
            s += 2;
        else if (u[0] == 0xE2 && u[1] == 0x80 && u[2] >= 0x80 && u[2] <= 0x8F)
            s += 3;
        else
            *to++ = *s++;
    }
    *to = '\0';
}

APART static const char *login(void)
{
    static const char microsoft[] = "Microsoft takes no password from mail programs any more, only its own web sign-in";
    if (term_line("your mail address: ", m.address, sizeof m.address, 0) <= 0)
        return NULL;
    if (!address_ok(m.address))
        return "that is not a mail address";
    const struct provider *p = provider_of(strchr(m.address, '@') + 1);
    if (p && !p->imap)
        return microsoft;
    if (p) {
        snprintf(m.imap, sizeof m.imap, "%s", p->imap);
        snprintf(m.smtp, sizeof m.smtp, "%s", p->smtp);
        say(p->password);
    } else if (term_line("IMAP server (HOST or HOST:PORT): ", m.imap, sizeof m.imap, 0) <= 0 ||
               term_line("SMTP server (HOST, or HOST:587): ", m.smtp, sizeof m.smtp, 0) <= 0) {
        return NULL;
    }
    if (strstr(m.imap, "outlook.") || strstr(m.imap, "office365."))
        return microsoft;
    int n = term_line("password (not shown): ", m.pass, sizeof m.pass, 1);
    if (n <= 0)
        return n == -2 ? "that is too long for a password" : NULL;
    drop_unseen(m.pass);
    if (p) /* they are shown in groups, the spaces are not part of them */
        for (char *s = m.pass; (s = strchr(s, ' ')); )
            memmove(s, s + 1, strlen(s));
    say("signing in...");
    term_flush();
    http_net_wait();
    unsigned total = 0;
    const char *why = sign_in(&total);
    if (why)
        return why;
    n = snprintf(m.line, sizeof m.line, "%s\n%s\n%s\n%s\n", m.address, m.pass, m.imap, m.smtp);
    int r = fs_save(ACCOUNT, m.line, (size_t)n);
    if (r != PLAT_OK)
        return fs_error(r);
    listed = 0;
    say("signed in. mail lists the newest, mail new writes one (rm /.mail forgets the account)");
    return NULL;
}

static const char *account(void)
{
    long n = fs_slurp(ACCOUNT, m.line, sizeof m.line - 1);
    if (n <= 0)
        return "no account yet, type: mail login";
    m.line[n] = '\0';
    char *to[] = { m.address, m.pass, m.imap, m.smtp }, *s = m.line;
    size_t size[] = { sizeof m.address, sizeof m.pass, sizeof m.imap, sizeof m.smtp };
    for (int i = 0; i < 4; i++) {
        size_t len = strcspn(s, "\r\n");
        snprintf(to[i], size[i], "%.*s", (int)len, s);
        s += len + strspn(s + len, "\r\n");
    }
    memset(m.line, 0, sizeof m.line);
    return address_ok(m.address) && m.smtp[0] ? NULL : "the account is not right, type: mail login";
}

/* ---- the commands ---- */

#define QUOTE_FILLS 10 /* this many quoted lines and more push the rest off the screen */

/* The lines of the body that are not a quote, and whether there are many that are */
static int own_lines(const char *body, int print)
{
    int quoted = 0;
    for (const char *p = body; *p;) {
        size_t n = strcspn(p, "\n");
        if (*p == '>')
            quoted++;
        else if (print && n)
            term_data(p, n), term_putc('\n');
        p += n + (p[n] == '\n');
    }
    return quoted >= QUOTE_FILLS;
}

/* Shows what is written in /mail.txt, asks, and only then sends it. */
APART static const char *offer(void)
{
    borrow(); /* the editor had all of it */
    const char *why = account();
    if (why || (why = load_draft()))
        return why;
    term_puts("\nFrom: ");
    term_text(m.address);
    people(d->to, "\nTo: ");
    people(d->cc, "\nCc: ");
    term_puts("\nSubject: ");
    term_text(d->subject);
    term_puts("\n\n");
    term_data(d->body, strlen(d->body));
    if (own_lines(d->body, 0)) { /* all of it was shown; what was written stands by the question again */
        term_puts("\n\n---- again, without the quoted lines ----\nSubject: ");
        term_text(d->subject);
        term_puts("\n\n");
        own_lines(d->body, 1);
    }
    people(d->to, "\n\nsend this to ");
    people(d->cc, ", ");
    if (!yes("? y yes, n no ")) {
        say("not sent. It is in mail.txt: edit it, then mail send");
        return NULL;
    }
    term_puts("sending...");
    term_flush();
    http_net_wait();
    if (plat_time() < 1000000000LL)
        web_time(); /* or the message has no date */
    sending = 1;
    why = send_draft();
    sending = 0;
    term_puts("\r\x1b[K");
    if (why)
        return why;
    plat_remove(DRAFT);
    say("sent");
    return NULL;
}

static const char written[] = ""; /* instead of a why: go on with offer(), when the frames above are gone */

/* The draft that is there may go? */
static int room_for_a_draft(void)
{
    plat_info info;
    return plat_stat(DRAFT, &info) != PLAT_OK ||
           yes("mail.txt holds a message that was not sent. Write over it? y yes, n no ");
}

APART static const char *write_draft(const char *to, const char *subject, const char *answers, const char *quote, size_t n)
{
    fs_writer w;
    int lines = 4 + (answers[0] != 0);
    fs_begin(&w, DRAFT);
    const char *part[] = { "To: ", to, "\nSubject: ", subject, answers[0] ? "\nIn-Reply-To: " : "", answers, "\n\n" };
    for (size_t i = 0; i < sizeof part / sizeof part[0]; i++)
        fs_put(&w, part[i], strlen(part[i]));
    for (size_t i = 0; i < n; i++) {
        if (!i)
            fs_put(&w, "\n\n> ", 4);
        fs_put(&w, quote + i, 1);
        if (quote[i] == '\n' && i + 1 < n)
            fs_put(&w, "> ", 2);
    }
    if (n && quote[n - 1] != '\n')
        fs_put(&w, "\n", 1);
    int r = fs_commit(&w);
    if (r != PLAT_OK)
        return fs_error(r);
    edit_at(lines);
    edit_run(DRAFT, "mail.txt");
    return written;
}

APART static const char *reply(int n)
{
    if (!room_for_a_draft())
        return NULL;
    http_net_wait();
    const char *why = fetch(n);
    link_close();
    if (why)
        return why;
    char to[sizeof m.address], subject[160];
    const char *from = m.reply_to[0] ? m.reply_to : m.from;
    const char *lt = strrchr(from, '<'); /* a name before it may hold a comma */
    const char *end = next_address(lt ? lt : from, to, sizeof to);
    if (!end || *end == '!')
        return "that message has no address to answer to";
    size_t len;
    const char *page = web_text(&len) + m.mark;
    len = m.found == 2 ? len - m.mark : 0;
    while (len && (*page == '\n' || *page == ' '))
        page++, len--;
    if (len > QUOTE)
        for (len = QUOTE; len && page[len] != '\n' && page[len] != ' '; len--)
            ;
    while (len && (page[len - 1] == '\n' || page[len - 1] == ' '))
        len--;
    words_to(http_begins(m.subject, "re:") ? "" : "Re: ", subject, sizeof subject);
    size_t used = strlen(subject);
    words_to(m.subject, subject + used, sizeof subject - used);
    if (m.id[0] != '<' || strcspn(m.id, "> ") + 1 != strlen(m.id))
        m.id[0] = '\0';
    return write_draft(to, subject, m.id, page, len);
}

APART static const char *new_mail(const char *address)
{
    char to[200], subject[160], one[sizeof m.address];
    if (!room_for_a_draft())
        return NULL;
    if (address)
        snprintf(to, sizeof to, "%s", address);
    else if (term_line("to: ", to, sizeof to, 0) <= 0)
        return NULL;
    const char *end = next_address(to, one, sizeof one);
    if (!end || *end == '!')
        return "that is not a mail address";
    if (term_line("subject: ", subject, sizeof subject, 0) < 0)
        return NULL;
    return write_draft(to, subject, "", "", 0);
}

static int number(const char *s) /* 1.., or 0 */
{
    size_t n = strspn(s, "0123456789");
    return n && n < 7 && !s[n] ? atoi(s) : 0;
}

int mail_reads(int argc, char **argv)
{
    return argc == 1 || (argc == 2 && number(argv[1])) || (argc == 3 && !strcmp(argv[1], "thread") && number(argv[2]));
}

void mail_cmd(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "", *why;
    int n = number(argv[argc - 1]);
    if (!mail_reads(argc, argv) && term_captured()) { /* the shell refuses it too: never without the y of the owner */
        failed("needs the screen, so it cannot stand here");
        return;
    }
    borrow();
    if (argc == 2 && !strcmp(what, "login")) {
        why = login();
    } else if ((why = account())) {
        ;
    } else if (argc == 1) {
        http_net_wait();
        why = list();
    } else if (n && (argc == 2 || (argc == 3 && !strcmp(what, "thread")))) {
        http_net_wait();
        why = argc == 2 ? fetch(n) : thread(n);
        link_close();
        if (!why) {
            memset(m.pass, 0, sizeof m.pass);
            char note[90];
            snprintf(note, sizeof note, "mail reply %d answers", n);
            web_text_show(note);
        }
    } else if (argc == 3 && n && !strcmp(what, "reply")) {
        why = reply(n);
    } else if ((argc == 2 || argc == 3) && !strcmp(what, "new")) {
        why = new_mail(argc == 3 ? argv[2] : NULL);
    } else if (argc == 2 && !strcmp(what, "send")) {
        why = offer();
    } else {
        why = "mail, mail N, mail thread N, mail reply N, mail new [ADDRESS], mail send or mail login";
    }
    if (why == written)
        why = offer();
    link_close();
    if (why) {
        web_text_new(); /* nothing half read stays */
        failed(why);
    }
    borrow(); /* the password goes */
}
