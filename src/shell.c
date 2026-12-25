#include <stdio.h>
#include <string.h>

#include "picoapp.h"
#include "nl.h"
#include "link.h"
#include "os.h"

#define ARGS_MAX 32
#define HIST_MAX 16
#define CTRL(c) ((c) & 31)

static struct {
    char cwd[OS_PATH_MAX];
    char line[OS_LINE_MAX];
    char draft[OS_LINE_MAX];          /* line being typed while browsing history */
    char hist[HIST_MAX][OS_LINE_MAX]; /* ring */
    int hist_count, hist_next;
    char words[OS_LINE_MAX + ARGS_MAX + 2];
    char *argv[ARGS_MAX];
    int argc;
    char *redirect; /* target of > or >> */
    int append;
    char path[OS_PATH_MAX], path2[OS_PATH_MAX];
    fs_writer writer;
    int quit;
} sh;

size_t shell_ram(void)
{
    return sizeof sh;
}

/* ---- line editing ---- */

/* Redraws "cwd$ line" on one row, scrolling sideways when it does not fit. */
static void show_line(const char *line, size_t len, size_t cur)
{
    int rows, cols;
    plat_screen_size(&rows, &cols);
    if (cols < 10) cols = 10;
    size_t cwd_len = strlen(sh.cwd);
    size_t cwd_room = (size_t)cols / 2;
    const char *cwd = cwd_len > cwd_room ? sh.cwd + cwd_len - cwd_room : sh.cwd;
    size_t prompt = strlen(cwd) + 2;
    size_t room = (size_t)cols - prompt - 1;
    size_t from = cur > room ? cur - room : 0;
    size_t n = len - from < room ? len - from : room;

    term_putc('\r');
    term_text(cwd);
    term_puts("$ ");
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)line[from + i];
        term_putc(c >= 127 ? '?' : (char)c);
    }
    term_puts("\x1b[K\r");
    char seq[24];
    snprintf(seq, sizeof seq, "\x1b[%uC", (unsigned)(prompt + cur - from));
    term_puts(seq);
}

static char *history(int back) /* 1 = newest */
{
    return sh.hist[(sh.hist_next - back + HIST_MAX) % HIST_MAX];
}

static size_t word_left(const char *s, size_t at)
{
    while (at && s[at - 1] == ' ') at--;
    while (at && s[at - 1] != ' ') at--;
    return at;
}

/* Returns 1 with a line, 0 at end of input. */
static int read_line(void)
{
    size_t len = 0, cur = 0;
    int back = 0, overflow = 0;
    sh.line[0] = '\0';
    for (;;) {
        show_line(sh.line, len, cur);
        int k = term_key();
        if (k == KEY_EOF || (k == CTRL('d') && len == 0))
            return 0;
        if (k == KEY_ENTER)
            break;
        if (k == CTRL('o')) {
            char got[OS_LINE_MAX];
            int at = 0, what = hints_run(sh.cwd, got, sizeof got, &at);
            size_t n = what ? strlen(got) : 0;
            if (what == HINT_RUN) {
                edit_at(at);
                memcpy(sh.line, got, n + 1);
                len = n;
                overflow = 0;
                break;
            }
            if (n && len + n < OS_LINE_MAX) {
                memmove(sh.line + cur + n, sh.line + cur, len - cur + 1);
                memcpy(sh.line + cur, got, n);
                cur += n;
                len += n;
            }
        } else if (k == CTRL('c')) {
            term_puts("^C\n");
            len = cur = 0;
            sh.line[0] = '\0';
            overflow = back = 0;
        } else if (k == KEY_LEFT) {
            if (cur > 0) cur--;
        } else if (k == KEY_RIGHT) {
            if (cur < len) cur++;
        } else if (k == KEY_HOME || k == CTRL('a')) {
            cur = 0;
        } else if (k == KEY_END || k == CTRL('e')) {
            cur = len;
        } else if (k == KEY_WORD_LEFT) {
            cur = word_left(sh.line, cur);
        } else if (k == KEY_WORD_RIGHT) {
            while (cur < len && sh.line[cur] == ' ') cur++;
            while (cur < len && sh.line[cur] != ' ') cur++;
        } else if (k == CTRL('u') || k == CTRL('w')) { /* delete back to the start, or one word */
            size_t to = k == CTRL('u') ? 0 : word_left(sh.line, cur);
            memmove(sh.line + to, sh.line + cur, len - cur + 1);
            len -= cur - to;
            cur = to;
        } else if (k == CTRL('k')) {
            sh.line[len = cur] = '\0';
        } else if (k == KEY_BACKSPACE || k == KEY_DELETE) {
            if (k == KEY_BACKSPACE && cur > 0)
                cur--;
            else if (k == KEY_BACKSPACE)
                continue;
            if (cur < len) {
                memmove(sh.line + cur, sh.line + cur + 1, len - cur);
                len--;
            }
        } else if (k == KEY_UP || k == KEY_DOWN) {
            int to = back + (k == KEY_UP ? 1 : -1);
            if (to < 0 || to > sh.hist_count)
                continue;
            if (back == 0)
                memcpy(sh.draft, sh.line, len + 1);
            back = to;
            const char *src = back ? history(back) : sh.draft;
            len = cur = strlen(src);
            memcpy(sh.line, src, len + 1);
            overflow = 0;
        } else if (k == '\t' || (k >= 32 && k < 256)) {
            if (len + 1 >= OS_LINE_MAX) {
                overflow = 1;
                continue;
            }
            memmove(sh.line + cur + 1, sh.line + cur, len - cur + 1);
            sh.line[cur++] = k == '\t' ? ' ' : (char)k;
            len++;
        }
    }
    show_line(sh.line, len, len);
    term_putc('\n');
    if (overflow) {
        /* running a cut-off command could hit the wrong file */
        term_puts("error: line too long, nothing was run\n");
        sh.line[0] = '\0';
    } else if (len && (sh.hist_count == 0 || strcmp(history(1), sh.line) != 0)) {
        memcpy(sh.hist[sh.hist_next], sh.line, len + 1);
        sh.hist_next = (sh.hist_next + 1) % HIST_MAX;
        if (sh.hist_count < HIST_MAX)
            sh.hist_count++;
    }
    return 1;
}

/* ---- parsing ---- */

/* Splits the line into words, handling '...', "..." and backslash. Unquoted
 * > and >> set the redirect target. */
static int parse(void)
{
    const char *p = sh.line;
    char *out = sh.words;
    int want_target = 0;
    sh.argc = 0;
    sh.redirect = NULL;
    sh.append = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        if (*p == '>') {
            if (want_target || sh.redirect) {
                term_puts("error: only one redirect per line\n");
                return 0;
            }
            p++;
            if (*p == '>') {
                sh.append = 1;
                p++;
            }
            want_target = 1;
            continue;
        }
        char *word = out;
        char quote = 0;
        while (*p && (quote || (*p != ' ' && *p != '\t' && *p != '>'))) {
            if (quote) {
                if (*p == quote)
                    quote = 0;
                else if (quote == '"' && *p == '\\' && (p[1] == '"' || p[1] == '\\'))
                    *out++ = *++p;
                else
                    *out++ = *p;
            } else if (*p == '\'' || *p == '"') {
                quote = *p;
            } else if (*p == '\\' && p[1]) {
                *out++ = *++p;
            } else {
                *out++ = *p;
            }
            p++;
        }
        if (quote) {
            term_puts("error: missing closing quote\n");
            return 0;
        }
        *out++ = '\0';
        if (want_target) {
            sh.redirect = word;
            want_target = 0;
        } else if (sh.argc < ARGS_MAX) {
            sh.argv[sh.argc++] = word;
        } else {
            term_puts("error: too many arguments\n");
            return 0;
        }
    }
    if (want_target) {
        term_puts("error: missing file name after >\n");
        return 0;
    }
    return 1;
}

/* ---- commands ---- */

static void fail(const char *cmd, const char *what, const char *why)
{
    term_puts(cmd);
    term_puts(": ");
    if (what) {
        term_text(what);
        term_puts(": ");
    }
    term_puts(why);
    term_putc('\n');
}

static int resolve(const char *cmd, const char *arg, char *out)
{
    int r = fs_resolve(sh.cwd, arg, out);
    if (r == PLAT_EINVAL)
        fail(cmd, arg, "path goes outside the root");
    else if (r != PLAT_OK)
        fail(cmd, arg, fs_error(r));
    return r == PLAT_OK;
}

static void cmd_help(void)
{
    term_puts("help                 this list\n"
              "ls [PATH]            list files\n"
              "cd [DIR]             change directory\n"
              "pwd                  show current directory\n"
              "cat FILE...          show files\n"
              "echo TEXT [> FILE]   print, write (>) or append (>>)\n"
              "cp SRC DST           copy a file\n"
              "mv SRC DST           move or rename\n"
              "rm PATH...           remove files or empty dirs\n"
              "mkdir DIR...         make directories\n"
              "edit FILE            text editor (^S save, ^Q quit)\n"
              "clear                clear the screen\n"
              "mem                  static RAM used by the OS\n"
              "wifi [NAME|off]      show, join or forget Wi-Fi\n"
              "bt [pair|off]        connect a Bluetooth keyboard\n"
              "ping HOST            check the network\n"
              "yt [WORDS|LINK]      search YouTube or play a link (q stops)\n"
              "pins [WORDS]         Pinterest pictures: grid, zoom, pan\n"
              "music [WORDS]        songs from YouTube Music (n next)\n"
              "apps                 programs in flash\n"
              "ssh NAME@HOST|key    log in to a computer (~. ends)\n"
              "do WORDS             or just type what you want\n"
              "date [YYYY-MM-DD] [HH:MM]  tz +1  brightness 50\n"
              "timer 10m [TEXT]     also 30s, 1h30m\n"
              "alarm HH:MM [daily] [TEXT]   alarm rm N\n"
              "cal [add YYYY-MM-DD HH:MM TEXT]\n"
              "stopwatch            space lap, q stop\n"
              "note [TEXT]          add a line, or edit notes\n"
              "calc 2*(3+4)         calculator\n"
              "web [ADDRESS]        read a page as text\n"
              "search WORDS         search the web\n"
              "find WORDS           search your files\n"
              "run FILE             run a program (^C stops)\n"
              "Ctrl-O               letters on files, links, IPs (Shift: open)\n"
              "exit                 leave\n");
}

static void print_entry(const char *name, const plat_info *info, void *ctx)
{
    (void)ctx;
    char size[24];
    if (info->type == PLAT_DIR)
        snprintf(size, sizeof size, "%10s  ", "<dir>");
    else if (info->type == PLAT_FILE)
        snprintf(size, sizeof size, "%10ld  ", info->size);
    else
        snprintf(size, sizeof size, "%10s  ", "<other>");
    term_puts(size);
    term_text(name);
    term_putc('\n');
}

static void cmd_ls(void)
{
    const char *arg = sh.argc > 1 ? sh.argv[1] : ".";
    if (!resolve("ls", arg, sh.path))
        return;
    plat_info info;
    int r = plat_stat(sh.path, &info);
    if (r == PLAT_OK && info.type != PLAT_DIR) {
        print_entry(arg, &info, NULL);
        return;
    }
    if (r == PLAT_OK)
        r = plat_list(sh.path, print_entry, NULL);
    if (r != PLAT_OK)
        fail("ls", arg, fs_error(r));
}

static void cmd_cd(void)
{
    const char *arg = sh.argc > 1 ? sh.argv[1] : "/";
    if (!resolve("cd", arg, sh.path))
        return;
    plat_info info;
    int r = plat_stat(sh.path, &info);
    if (r == PLAT_OK && info.type != PLAT_DIR)
        r = PLAT_ENOTDIR;
    if (r != PLAT_OK)
        fail("cd", arg, fs_error(r));
    else
        memcpy(sh.cwd, sh.path, sizeof sh.cwd);
}

static void cmd_pwd(void)
{
    term_text(sh.cwd);
    term_putc('\n');
}

static void cmd_cat(void)
{
    for (int i = 1; i < sh.argc; i++) {
        if (!resolve("cat", sh.argv[i], sh.path))
            continue;
        int h = plat_open(sh.path, PLAT_READ);
        if (h < 0) {
            fail("cat", sh.argv[i], fs_error(h));
            continue;
        }
        char buf[256];
        long n;
        char last = '\n';
        while ((n = plat_read(h, buf, sizeof buf)) > 0) {
            for (long j = 0; j < n; j++) {
                unsigned char c = (unsigned char)buf[j];
                /* a file must not be able to drive the terminal */
                int control = (c < 32 && c != '\n' && c != '\t') || c == 127;
                term_putc(control ? '?' : (char)c);
            }
            last = buf[n - 1];
        }
        plat_close(h);
        if (last != '\n')
            term_putc('\n');
        if (n < 0)
            fail("cat", sh.argv[i], fs_error((int)n));
    }
}

static void cmd_echo(void)
{
    if (!sh.redirect) {
        for (int i = 1; i < sh.argc; i++) {
            if (i > 1) term_putc(' ');
            term_text(sh.argv[i]);
        }
        term_putc('\n');
        return;
    }
    if (!resolve("echo", sh.redirect, sh.path))
        return;
    fs_writer *w = &sh.writer;
    int r = fs_begin(w, sh.path);
    if (r == PLAT_OK && sh.append) {
        r = fs_append_file(w, sh.path);
        if (r == PLAT_ENOENT)
            w->err = PLAT_OK;
    }
    for (int i = 1; i < sh.argc; i++) {
        if (i > 1) fs_put(w, " ", 1);
        fs_put(w, sh.argv[i], strlen(sh.argv[i]));
    }
    fs_put(w, "\n", 1);
    r = fs_commit(w);
    if (r != PLAT_OK)
        fail("echo", sh.redirect, fs_error(r));
}

/* Resolves SRC into path and DST into path2; a directory DST means "into". */
static int two_paths(const char *cmd, plat_info *src)
{
    if (sh.argc != 3) {
        fail(cmd, NULL, "needs SRC and DST");
        return 0;
    }
    if (!resolve(cmd, sh.argv[1], sh.path) || !resolve(cmd, sh.argv[2], sh.path2))
        return 0;
    int r = plat_stat(sh.path, src);
    if (r != PLAT_OK) {
        fail(cmd, sh.argv[1], fs_error(r));
        return 0;
    }
    plat_info dst;
    r = plat_stat(sh.path2, &dst);
    if (r == PLAT_OK && dst.type == PLAT_DIR) {
        const char *name = strrchr(sh.path, '/') + 1;
        size_t n = strcmp(sh.path2, "/") ? strlen(sh.path2) : 0;
        if (n + strlen(name) + 2 > sizeof sh.path2) {
            fail(cmd, sh.argv[2], fs_error(PLAT_ENAMETOOLONG));
            return 0;
        }
        sh.path2[n] = '/';
        memcpy(sh.path2 + n + 1, name, strlen(name) + 1);
    }
    if (!strcmp(sh.path, sh.path2)) {
        fail(cmd, sh.argv[2], "source and destination are the same");
        return 0;
    }
    if (!fs_name_ok(sh.path2)) {
        fail(cmd, sh.argv[2], fs_error(PLAT_ENAMETOOLONG));
        return 0;
    }
    return 1;
}

static void cmd_cp(void)
{
    plat_info src;
    if (!two_paths("cp", &src))
        return;
    if (src.type != PLAT_FILE) {
        fail("cp", sh.argv[1], "only files can be copied");
        return;
    }
    fs_writer *w = &sh.writer;
    int r = fs_begin(w, sh.path2);
    if (r == PLAT_OK)
        r = fs_append_file(w, sh.path);
    if (r == PLAT_OK)
        r = fs_commit(w);
    else
        fs_abort(w);
    if (r != PLAT_OK)
        fail("cp", sh.argv[2], fs_error(r));
}

/* True if path is dir itself or something inside it. */
static int inside(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    return !strncmp(path, dir, n) && (path[n] == '\0' || path[n] == '/');
}

static void cmd_mv(void)
{
    plat_info src;
    if (!two_paths("mv", &src))
        return;
    if (!strcmp(sh.path, "/") || inside(sh.cwd, sh.path)) {
        fail("mv", sh.argv[1], "cannot move the current or root directory");
        return;
    }
    int r = plat_rename(sh.path, sh.path2);
    if (r != PLAT_OK)
        fail("mv", sh.argv[2], fs_error(r));
}

static void cmd_rm(void)
{
    for (int i = 1; i < sh.argc; i++) {
        if (!resolve("rm", sh.argv[i], sh.path))
            continue;
        if (!strcmp(sh.path, "/") || inside(sh.cwd, sh.path)) {
            fail("rm", sh.argv[i], "cannot remove the current or root directory");
            continue;
        }
        int r = plat_remove(sh.path);
        if (r != PLAT_OK)
            fail("rm", sh.argv[i], fs_error(r));
    }
}

static void cmd_mkdir(void)
{
    for (int i = 1; i < sh.argc; i++) {
        if (!resolve("mkdir", sh.argv[i], sh.path))
            continue;
        int r = fs_name_ok(sh.path) ? plat_mkdir(sh.path) : PLAT_ENAMETOOLONG;
        if (r != PLAT_OK)
            fail("mkdir", sh.argv[i], fs_error(r));
    }
}

static void cmd_edit(void)
{
    if (sh.argc != 2) {
        fail("edit", NULL, "needs one FILE");
        return;
    }
    if (resolve("edit", sh.argv[1], sh.path))
        edit_run(sh.path, sh.argv[1]);
}

static void cmd_clear(void)
{
    term_puts("\x1b[H\x1b[2J\x1b[3J");
}

static void cmd_mem(void)
{
    size_t shell = shell_ram(), edit = edit_ram(), term = term_ram(), net = net_ram() + link_ram(), ssh = ssh_ram();
    size_t nlram = nl_ram(), clk = clock_ram(), lang = lang_ram(), files = fs_ram(), web = web_ram(), find = find_ram();
    char text[300];
    snprintf(text, sizeof text,
             "static RAM (bytes)\n  shell  %u\n  screen %u\n  net    %u\n  ssh    %u\n  words  %u\n  clock  %u\n  lang   %u\n  files  %u\n  find   %u\n  total  %u\nborrowed only while open\n  editor %u\n  web    %u\n",
             (unsigned)shell, (unsigned)term,
             (unsigned)net, (unsigned)ssh, (unsigned)nlram,
             (unsigned)clk, (unsigned)lang, (unsigned)files, (unsigned)find,
             (unsigned)(shell + term + net + ssh + nlram + clk + lang + files + find), (unsigned)edit, (unsigned)web);
    term_puts(text);
}

static void cmd_wifi(void)
{
    net_wifi(sh.argc, sh.argv);
}

static void cmd_bt(void)
{
    net_bt(sh.argc, sh.argv);
}

static void cmd_ping(void)
{
    net_ping(sh.argc, sh.argv);
}

static void cmd_ssh(void)
{
    ssh_cmd(sh.argc, sh.argv);
}

static void join_words(char *to, size_t n) /* the words typed after the command, added to what is there */
{
    for (int i = 1; i < sh.argc && strlen(to) + 2 < n; i++) {
        if (i > 1)
            strcat(to, " ");
        strncat(to, sh.argv[i], n - strlen(to) - 1);
    }
}

static void video(int music) /* `yt` and `music`: the search box, the grid and the playing are all in the player */
{
    const char *url = sh.argc == 2 ? sh.argv[1] : "";
    const char *name = music ? "music" : "yt";
    int link = !strncmp(url, "https://", 8), err = PLAT_ENOENT;
    char words[96] = "\x02"; /* marks a music search; plat_search takes no more */
    if (plat_wifi_state() == PLAT_ENODEV) {
        term_puts(name);
        term_puts(": needs the Pico\n");
        return;
    }
    if (music)
        plat_queue_clear(); /* a new `music` starts with an empty queue */
    if (sh.argc > 1) { /* with nothing to search yet, the player asks while Wi-Fi joins */
        for (int i = 0; i < 150 && plat_wifi_state() == PLAT_WIFI_JOINING; i++) /* just booted: give it up to 15 s */
            plat_sleep(100);
        if (plat_wifi_state() != PLAT_WIFI_UP) {
            term_puts(name);
            term_puts(": not connected (see wifi)\n");
            return;
        }
    }
    if (link) {
        term_puts("opening the video...\n");
        term_flush();
        err = plat_video(url);
    } else {
        words[music] = '\0';
        join_words(words, sizeof words);
        plat_search(words);
    }
    term_puts(name); /* still here: it could not start */
    term_puts(err == PLAT_ENOENT ? ": no player on the board (picoos install)\n"
              : err == PLAT_ETIMEDOUT ? ": no answer (run picoos on the computer)\n" : ": could not start\n");
}

/* Pinterest pictures: the search, the grid and the zoom are all in the player (its pins.h). \x03 marks the words. */
static void cmd_pins(void)
{
    char words[96] = "\x03"; /* plat_search takes no more */
    if (plat_wifi_state() == PLAT_ENODEV) {
        term_puts("pins: needs the Pico\n");
        return;
    }
    join_words(words, sizeof words);
    plat_search(words); /* returns only where there is no player */
    term_puts("pins: no player on the board (picoos install)\n");
}
static void cmd_yt(void) { video(0); }
static void cmd_music(void) { video(1); }

static void run_line(void);

/* what each action does: run it, show it for you to type, or run it when a file in the words exists */
static const struct {
    const char *intent, *line;
    int mode; /* 0 show, 1 run, 2 run with a file found, else show */
} actions[] = {
    { "wifi_state", "wifi", 1 }, { "wifi_leave", "wifi off", 1 }, { "list_files", "ls", 1 },
    { "help", "help", 1 }, { "video", "yt", 1 }, { "edit", "edit %s", 2 },
    { "wifi_join", "wifi NAME", 0 }, { "ping", "ping HOST", 0 }, { "ssh", "ssh NAME@HOST", 0 },
    { "mkdir", "mkdir DIR", 0 }, { "rename", "mv %s NEW", 0 }, { "remove", "rm %s", 0 },
};

/* first word of the sentence that names a file here, or NULL */
static const char *find_file(const char *sentence, char *name)
{
    size_t n = 0;
    for (const char *p = sentence;; p++) {
        if (*p && *p != ' ') {
            if (n + 1 < OS_NAME_MAX)
                name[n++] = *p;
            continue;
        }
        name[n] = '\0';
        plat_info info;
        if (n && fs_resolve(sh.cwd, name, sh.path) == PLAT_OK && plat_stat(sh.path, &info) == PLAT_OK)
            return name;
        n = 0;
        if (!*p)
            return NULL;
    }
}

/* "where did i write about the dentist" -> "find dentist": drops the words that only ask */
static void find_line(const char *s)
{
    static const char asking[] = " find search look mention mentions mentioned write wrote written save saved put jot note "
                                 "noted notes file files document documents text folder stuff word words say says "
                                 "which anything something did i me in my the through inside for where about ";
    size_t n = (size_t)snprintf(sh.line, sizeof sh.line, "find");
    while (*s) {
        size_t len = strcspn(s, " ");
        char spaced[OS_NAME_MAX + 3];
        snprintf(spaced, sizeof spaced, " %.*s ", (int)(len < OS_NAME_MAX ? len : OS_NAME_MAX), s);
        if (len && !strstr(asking, spaced) && n + len + 2 < sizeof sh.line) {
            sh.line[n++] = ' ';
            for (size_t i = 0; i < len; i++)
                if (!strchr("'\"\\>?", s[i]))
                    sh.line[n++] = s[i];
            sh.line[n] = '\0';
        }
        s += len + strspn(s + len, " ");
    }
}

/* ---- the apps' details, lifted out of the sentence ---- */

/* what follows the first of these phrases, or NULL */
static const char *after(const char *s, const char *const *phrases)
{
    for (; *phrases; phrases++) {
        const char *at = strstr(s, *phrases);
        if (at && at[strlen(*phrases)] == ' ')
            return at + strlen(*phrases) + 1;
    }
    return NULL;
}

/* "cmd text", without the characters the command line would read */
static void with_text(const char *cmd, const char *text)
{
    size_t n = (size_t)snprintf(sh.line, sizeof sh.line, "%s ", cmd);
    for (; *text && n + 1 < sizeof sh.line; text++)
        if (!strchr("'\"\\>", *text))
            sh.line[n++] = *text;
    sh.line[n] = '\0';
}

static int how_long(const char *s)
{
    static const char *const words[] = { "a", "one", "two", "three", "four", "five", "six", "seven", "eight",
                                         "nine", "ten", "fifteen", "twenty", "thirty", "forty", "an" };
    static const int values[] = { 1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 15, 20, 30, 40, 1 };
    int number = 0;
    while (*s) {
        size_t n = strcspn(s, " ");
        if (*s >= '0' && *s <= '9')
            sscanf(s, "%d", &number);
        for (size_t i = 0; i < sizeof values / sizeof values[0]; i++)
            if (strlen(words[i]) == n && !strncmp(s, words[i], n))
                number = values[i];
        const char *unit = !strncmp(s, "sec", 3) ? "s" : !strncmp(s, "min", 3) ? "m" : !strncmp(s, "hour", 4) ? "h" : NULL;
        if (unit && number > 0 && number < 100000) {
            snprintf(sh.line, sizeof sh.line, "timer %d%s", number, unit);
            return 1;
        }
        s += n;
        while (*s == ' ')
            s++;
    }
    return 0;
}

/* digits and operators ("12 times 15") as a calc line */
static int sum(const char *s)
{
    static const struct {
        const char *word, *op;
    } ops[] = { { "plus", "+" }, { "minus", "-" }, { "times", "*" }, { "divided by", "/" }, { "over", "/" }, { "x", "*" } };
    size_t n = (size_t)snprintf(sh.line, sizeof sh.line, "calc ");
    int digits = 0, operators = 0;
    while (*s && n + 4 < sizeof sh.line) {
        size_t i = 0, len = 0;
        for (; i < sizeof ops / sizeof ops[0]; i++) {
            len = strlen(ops[i].word);
            if (!strncmp(s, ops[i].word, len) && (s[len] == ' ' || !s[len]))
                break;
        }
        if (i < sizeof ops / sizeof ops[0]) {
            sh.line[n++] = *ops[i].op;
            operators++;
            s += len;
        } else if (strchr("0123456789.+-*/()^%", *s)) {
            digits += *s >= '0' && *s <= '9';
            operators += strchr("+-*/^%", *s) != NULL;
            sh.line[n++] = *s++;
        } else {
            s += strcspn(s, " ");
            s += *s == ' ';
        }
    }
    sh.line[n] = '\0';
    return digits > 1 && operators;
}

/* Writes the line for an app's intent: 1 run it, 0 only show it, -1 not an app. */
static int app_line(const char *intent, const char *s)
{
    static const char *const notes[] = { "note down", "note that", "write down that", "write down", "jot down",
                                         "remember to", "remember that", "remind me to", "forget to", "forget",
                                         "i remember", "keep in mind", "take a note", "note", NULL };
    static const char *const searches[] = { "search the web for", "search for", "web search", "search", "look up",
                                            "google", "find information about", NULL };
    const char *rest;
    if (!strcmp(intent, "time") || !strcmp(intent, "calendar") || !strcmp(intent, "stopwatch")) {
        snprintf(sh.line, sizeof sh.line, "%s",
                 intent[0] == 't' ? "date" : intent[0] == 'c' ? "cal" : "stopwatch");
        return 1;
    }
    if (!strcmp(intent, "timer")) {
        if (how_long(s))
            return 1;
        snprintf(sh.line, sizeof sh.line, "timer 10m");
        return 0;
    }
    if (!strcmp(intent, "alarm")) {
        int h, m;
        for (const char *p = s; *p; p++)
            if ((p == s || p[-1] == ' ') && sscanf(p, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60) {
                snprintf(sh.line, sizeof sh.line, "alarm %d:%02d", h, m);
                return 1;
            }
        snprintf(sh.line, sizeof sh.line, "alarm HH:MM");
        return 0;
    }
    if (!strcmp(intent, "find_text")) {
        find_line(s);
        return 1;
    }
    if (!strcmp(intent, "note")) {
        rest = after(s, notes);
        with_text("note", rest ? rest : strstr(s, "note") ? "" : s); /* "open my notes" has nothing to save */
        return 1; /* without text it opens the notes */
    }
    if (!strcmp(intent, "calc")) {
        if (sum(s))
            return 1;
        snprintf(sh.line, sizeof sh.line, "calc 2+2");
        return 0;
    }
    if (!strcmp(intent, "web")) {
        rest = after(s, searches);
        const char *dot = strchr(s, '.');
        if (rest) {
            with_text("search", rest);
        } else if (dot && dot > s && dot[1] > ' ') {
            const char *word = dot;
            while (word > s && word[-1] != ' ')
                word--;
            with_text("web", word);
            sh.line[4 + strcspn(word, " ")] = '\0';
        } else {
            snprintf(sh.line, sizeof sh.line, "web");
        }
        return 1;
    }
    return -1;
}

static void say(const char *words)
{
    char sentence[OS_LINE_MAX];
    snprintf(sentence, sizeof sentence, "%s", words); /* words is in sh.line, which an action overwrites */
    const char *intent = nl_intent(sentence);
    if (!intent) {
        term_puts("not sure what you mean (try help)\n");
        return;
    }
    int app = app_line(intent, sentence);
    if (app >= 0) {
        term_puts(app ? "> " : "type: ");
        term_text(sh.line);
        term_putc('\n');
        if (app)
            run_line();
        return;
    }
    for (size_t i = 0; i < sizeof actions / sizeof actions[0]; i++) {
        if (strcmp(intent, actions[i].intent))
            continue;
        char name[OS_NAME_MAX];
        const char *file = find_file(sentence, name);
        int run = actions[i].mode == 1 || (actions[i].mode == 2 && file);
        snprintf(sh.line, sizeof sh.line, actions[i].line, file ? file : "FILE");
        term_puts(run ? "> " : "type: ");
        term_text(sh.line);
        term_putc('\n');
        if (run)
            run_line();
        return;
    }
    term_puts("no action for that yet\n");
}

static void cmd_do(void)
{
    term_puts("do: say what you want, for example: do am i online\n"); /* only `do` alone: see plain_words */
}

static void cmd_clock(void)
{
    clock_cmd(sh.argc, sh.argv);
}

static void cmd_note(void)
{
    static const char path[] = "/notes.txt";
    if (sh.argc == 1) {
        edit_run(path, "notes.txt");
        return;
    }
    int r = fs_begin(&sh.writer, path);
    plat_info info;
    if (r == PLAT_OK && plat_stat(path, &info) == PLAT_OK)
        r = fs_append_file(&sh.writer, path);
    for (int i = 1; r == PLAT_OK && i < sh.argc; i++) {
        fs_put(&sh.writer, sh.argv[i], strlen(sh.argv[i]));
        fs_put(&sh.writer, i + 1 < sh.argc ? " " : "\n", 1);
    }
    r = fs_commit(&sh.writer);
    if (r != PLAT_OK)
        fail("note", NULL, fs_error(r));
}

static void cmd_find(void)
{
    find_cmd(sh.argc, sh.argv);
}

static void cmd_calc(void)
{
    calc_cmd(sh.argc, sh.argv);
}

static void cmd_script(void)
{
    if (sh.argc != 2)
        fail("run", NULL, "needs one FILE");
    else if (resolve("run", sh.argv[1], sh.path))
        run_cmd(sh.path, sh.argv[1]);
}

static void cmd_web(void)
{
    web_cmd(sh.argc, sh.argv);
}

static void cmd_exit(void)
{
    sh.quit = 1;
}

/* The slot of the app with this name (the n bytes of it), or -1. */
static int find_app(const char *name, size_t n)
{
    struct app_label l;
    for (int i = 0; i < PLAT_APPS; i++) {
        if (!plat_app(i, &l))
            continue;
        for (const char *w = l.names; *w; w += strspn(w, " ")) {
            size_t len = strcspn(w, " ");
            if (len == n && !memcmp(w, name, n))
                return i;
            w += len;
        }
    }
    return -1;
}

static void cmd_apps(void)
{
    struct app_label l;
    int any = 0;
    for (int i = 0; i < PLAT_APPS; i++) {
        if (!plat_app(i, &l))
            continue;
        any = 1;
        term_puts(l.names);
        term_puts(": ");
        term_puts(l.help);
        term_puts("\n");
    }
    if (!any)
        term_puts("no apps on the board\n");
}

/* A name that is no command: an app gets the words as typed (after quotes), its own name first. */
static void run_app(int slot)
{
    char words[250] = "";
    for (int i = 0; i < sh.argc; i++) {
        if (strlen(words) + strlen(sh.argv[i]) + 2 > sizeof words) {
            fail(sh.argv[0], NULL, "too many words");
            return;
        }
        if (i)
            strcat(words, " ");
        strcat(words, sh.argv[i]);
    }
    term_flush();
    if (plat_app_run(slot, words) != PLAT_OK)
        fail(sh.argv[0], NULL, "could not start");
}

static const struct {
    const char *name;
    void (*run)(void);
} commands[] = {
    { "apps", cmd_apps },
    { "help", cmd_help }, { "ls", cmd_ls }, { "cd", cmd_cd },
    { "pwd", cmd_pwd }, { "cat", cmd_cat }, { "echo", cmd_echo },
    { "cp", cmd_cp }, { "mv", cmd_mv }, { "rm", cmd_rm },
    { "mkdir", cmd_mkdir }, { "edit", cmd_edit }, { "clear", cmd_clear },
    { "mem", cmd_mem }, { "wifi", cmd_wifi }, { "bt", cmd_bt }, { "ping", cmd_ping },
    { "yt", cmd_yt }, { "music", cmd_music }, { "pins", cmd_pins }, { "ssh", cmd_ssh }, { "do", cmd_do }, { "exit", cmd_exit },
    { "date", cmd_clock }, { "tz", cmd_clock }, { "timer", cmd_clock }, { "alarm", cmd_clock },
    { "cal", cmd_clock }, { "stopwatch", cmd_clock }, { "brightness", cmd_clock }, { "note", cmd_note },
    { "find", cmd_find }, { "web", cmd_web }, { "search", cmd_web }, { "calc", cmd_calc }, { "run", cmd_script },
};

/* A line of 2+ words that starts with `do` or with no command is plain language. It is taken before parse(), so that
   an apostrophe (don't) is not an open quote. */
static int plain_words(void)
{
    const char *p = sh.line + strspn(sh.line, " ");
    size_t n = strcspn(p, " ");
    const char *rest = p + n + strspn(p + n, " ");
    if (!*rest || strchr(p, '>'))
        return 0;
    if (n != 2 || memcmp(p, "do", 2)) {
        for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
            if (strlen(commands[i].name) == n && !memcmp(p, commands[i].name, n))
                return 0;
        if (find_app(p, n) >= 0)
            return 0;
        rest = p;
    }
    say(rest);
    return 1;
}

static void run_line(void)
{
    if (plain_words() || !parse())
        return;
    if (sh.argc == 0) {
        if (sh.redirect)
            term_puts("error: redirect needs a command (use echo)\n");
        return;
    }
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++) {
        if (strcmp(sh.argv[0], commands[i].name))
            continue;
        if (sh.redirect && commands[i].run != cmd_echo)
            term_puts("error: > and >> only work with echo\n");
        else
            commands[i].run();
        return;
    }
    int app = find_app(sh.argv[0], strlen(sh.argv[0]));
    if (app >= 0) {
        run_app(app);
        return;
    }
    fail(sh.argv[0], NULL, "unknown command (try help)");
}

void shell_exec(const char *line)
{
    snprintf(sh.line, sizeof sh.line, "%s", line);
    run_line();
}

void shell_run(void)
{
    strcpy(sh.cwd, "/");
    sh.quit = 0; /* on the Pico, exit starts a new shell */
    term_puts("picoos - type help\n");
    clock_load();
    while (!sh.quit && read_line())
        run_line();
    term_flush();
}
