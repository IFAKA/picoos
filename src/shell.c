#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "core.h"
#include "ytlink.h"
#include "nl.h"
#include "http.h"
#include "os.h"
#include "words.h"
#include "update.h"

#define ARGS_MAX 128 /* words in a line: a full line of a sentence for ask or note */
#define HIST_MAX 16
#define CTRL(c) ((c) & 31)

static struct {
    char cwd[OS_PATH_MAX];
    char line[OS_LINE_MAX];
    char draft[OS_LINE_MAX];          /* line being typed while browsing history */
    char hist[HIST_MAX][OS_LINE_MAX]; /* ring */
    int hist_count, hist_next;
    char words[OS_LINE_MAX + ARGS_MAX + 2];
    char *argv[ARGS_MAX + 1]; /* all the line's words, NULL for each | and at the end */
    int argc, all;            /* of the first command; of the line */
    char *redirect; /* target of > or >> */
    int append;
    char path[OS_PATH_MAX], path2[OS_PATH_MAX];
    int quit;
} sh;

/* what plain language leans on and was made into (say()) */
static struct {
    struct words_about about;
    struct plan plan;
    char sentence[OS_LINE_MAX], answer[80];
} plain;

/* Tab (complete(), below the commands) */
static struct {
    const char *begin; /* what is typed of the name */
    size_t n;
    int count, dir, print;
    char same[OS_NAME_MAX]; /* what all the names that begin so share */
    char word[OS_PATH_MAX]; /* the word before the cursor, without quotes and backslashes */
} tab;

size_t shell_ram(void)
{
    return sizeof sh + sizeof tab;
}

/* ---- line editing ---- */

/* Redraws "cwd$ line" on one row, scrolling sideways when it does not fit. */
static void show_line(const char *line, size_t len, size_t cur)
{
    int rows, cols;
    plat_screen_size(&rows, &cols);
    if (cols < 10) cols = 10;
    size_t cwd_len = strlen(sh.cwd);
    size_t cwd_cols = term_columns(sh.cwd, cwd_len);
    size_t cwd_room = (size_t)cols / 2;
    const char *cwd = cwd_cols > cwd_room ? sh.cwd + term_bytes(sh.cwd, cwd_len, cwd_cols - cwd_room) : sh.cwd;
    size_t prompt = term_columns(cwd, strlen(cwd)) + 2;
    size_t room = (size_t)cols - prompt - 1;
    size_t typed = term_columns(line, cur);
    size_t from = typed > room ? term_bytes(line, len, typed - room) : 0;

    term_putc('\r');
    term_text(cwd);
    term_puts("$ ");
    for (size_t at = from, n = 0, next; at < len && n < room; at = next, n++) {
        next = term_next(line, len, at);
        term_puts(term_cell(line + at, next - at));
    }
    term_puts("\x1b[K\r");
    char seq[24];
    snprintf(seq, sizeof seq, "\x1b[%uC", (unsigned)(prompt + term_columns(line + from, cur - from)));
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

static void complete(size_t *len, size_t *cur); /* Tab; below the commands */

/* Returns 1 with a line, 0 at end of input. */
static int read_line(void)
{
    size_t len = 0, cur = 0;
    int back = 0, overflow = 0;
    sh.line[0] = '\0';
    for (;;) {
        show_line(sh.line, len, cur);
        int k = term_key_or(net_bt_idle);
        if (k != KEY_NONE)
            net_bt_typed();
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
            if (cur > 0) cur = term_back(sh.line, cur);
        } else if (k == KEY_RIGHT) {
            if (cur < len) cur = term_next(sh.line, len, cur);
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
                cur = term_back(sh.line, cur);
            else if (k == KEY_BACKSPACE)
                continue;
            if (cur < len) {
                size_t n = term_next(sh.line, len, cur) - cur;
                memmove(sh.line + cur, sh.line + cur + n, len - cur - n + 1);
                len -= n;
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
        } else if (k == '\t') {
            complete(&len, &cur);
        } else {
            char typed[3];
            size_t n = term_typed(k, typed);
            if (len + n >= OS_LINE_MAX) {
                overflow = 1;
                continue;
            }
            memmove(sh.line + cur + n, sh.line + cur, len - cur + 1);
            memcpy(sh.line + cur, typed, n);
            cur += n;
            len += n;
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

/* A letter or a digit; a byte of a letter like ñ counts too */
static int in_word(char c)
{
    return isalnum((unsigned char)c) || (unsigned char)c >= 0x80;
}

/* Splits the line into words, handling '...', "..." and backslash. A ' right after
 * a letter is an apostrophe (what's, James'), not a quote; inside '...' it closes
 * unless a letter follows too. Unquoted > and >> set the redirect target, | starts
 * the next command. */
static int parse(void)
{
    const char *p = sh.line;
    char *out = sh.words;
    int want_target = 0;
    sh.argc = -1;
    sh.all = 0;
    sh.redirect = NULL;
    sh.append = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        if (*p == '|') {
            if (!sh.all || !sh.argv[sh.all - 1] || want_target) {
                term_puts("error: | needs a command on both sides\n");
                return 0;
            }
            if (sh.all == ARGS_MAX)
                break; /* too many: said below */
            if (sh.argc < 0)
                sh.argc = sh.all;
            sh.argv[sh.all++] = NULL;
            p++;
            continue;
        }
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
        while (*p && (quote || (*p != ' ' && *p != '\t' && *p != '>' && *p != '|'))) {
            int apostrophe = *p == '\'' && p > sh.line && in_word(p[-1]);
            if (quote) {
                if (*p == quote && !(apostrophe && in_word(p[1])))
                    quote = 0;
                else if (quote == '"' && *p == '\\' && (p[1] == '"' || p[1] == '\\'))
                    *out++ = *++p;
                else
                    *out++ = *p;
            } else if ((*p == '\'' && !apostrophe) || *p == '"') {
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
        } else if (sh.all < ARGS_MAX) {
            sh.argv[sh.all++] = word;
        } else {
            term_puts("error: too many arguments\n");
            return 0;
        }
    }
    if (want_target) {
        term_puts("error: missing file name after >\n");
        return 0;
    }
    if (*p == '|') {
        term_puts("error: too many arguments\n");
        return 0;
    }
    if (sh.all && !sh.argv[sh.all - 1]) {
        term_puts("error: | needs a command on both sides\n");
        return 0;
    }
    sh.argv[sh.all] = NULL;
    if (sh.argc < 0)
        sh.argc = sh.all;
    return 1;
}

/* ---- commands ---- */

static void fail(const char *cmd, const char *what, const char *why)
{
    term_error(1);
    term_puts(cmd);
    term_puts(": ");
    if (what) {
        term_text(what);
        term_puts(": ");
    }
    term_puts(why);
    term_putc('\n');
    term_error(0);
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

const char shell_help[] =
    "help [NAME|all]      short list, one command, all\n"
    "ls [PATH]            list files\n"
    "cd [DIR]             change directory\n"
    "pwd                  show current directory\n"
    "cat FILE...          show files\n"
    "echo TEXT            print it\n"
    "COMMAND > FILE       write it to a file (>> adds)\n"
    "COMMAND | FILTER     grep [-v] WORD, head N, wc, more\n"
    "COMMAND | ask WORDS  ask Claude about it\n"
    "ask [WORDS|key]      Claude; runs these commands\n"
    "cp SRC DST           copy a file\n"
    "mv SRC DST           move or rename\n"
    "rm PATH...           remove files or empty dirs\n"
    "mkdir DIR...         make directories\n"
    "edit FILE            text editor (^s save, ^q quit)\n"
    "clear                clear the screen\n"
    "mem                  static RAM used by the OS\n"
    "wifi [NAME|off]      show, join or forget Wi-Fi\n"
    "bt [pair|off]        connect a Bluetooth keyboard\n"
    "bt sound [off]       pair headphones or a speaker\n"
    "                     (or hold the white button 3 s)\n"
    "ping HOST            check the network\n"
    "yt [WORDS|LINK]      YouTube search or link (q stops)\n"
    "play WORDS           a song, or a video of WORDS\n"
    "pins [WORDS]         Pinterest pictures, zoom, pan\n"
    "music [WORDS]        YouTube Music songs (n next)\n"
    "music album|artist|playlist WORDS\n"
    "apps                 programs in flash\n"
    "ssh NAME@HOST|key    log in to a computer (~. ends)\n"
    "tg [N|WORDS]         Telegram chats; N: open one\n"
    "tg login|logout      sign in once, or end it\n"
    "do WORDS             or just type what you want:\n"
    "                     copy a.txt to work and delete it\n"
    "date [YYYY-MM-DD] [HH:MM]  tz +1 eu  brightness 50\n"
    "timer 10m [TEXT]     30s, 1h30m; remove: alarm rm N\n"
    "alarm HH:MM [daily] [TEXT]   alarm rm N\n"
    "cal [add YYYY-MM-DD HH:MM TEXT]\n"
    "stopwatch            space lap, q stop\n"
    "say TEXT             speak Spanish (Esc stops)\n"
    "note [TEXT]          add a line, or edit notes\n"
    "calc 2*(3+4)         calculator\n"
    "web [ADDRESS]        read a page as text\n"
    "search WORDS         search the web\n"
    "get ADDRESS [FILE]   download a file\n"
    "share [PATH]         files to and from a phone\n"
    "update [FILE]        install a new picoos\n"
    "mail [N]             newest mail, or read number N\n"
    "mail thread N        all of its thread\n"
    "mail new|reply N|send|login\n"
    "find WORDS           search your files\n"
    "run FILE             run a program (^C stops)\n"
    "Ctrl-O               letters on files and links\n"
    "Alt+n a e i o u y / 1   ñ á é í ó ú ü ¿ ¡\n"
    "Shift+Up/Down        older lines (also PageUp/Down)\n"
    "Shift+Up/Down        read what scrolled away\n"
    "exit                 leave\n";

/* `help` on the screen: one screen of 53 x 30, grouped by what you want to do */
static const char help_short[] =
    "Files   ls  cd  cat FILE  cp  mv  rm  mkdir\n"
    "        find WORDS\n"
    "Write   edit FILE  note [TEXT]  COMMAND > FILE\n"
    "Web     web ADDRESS  search WORDS  get ADDRESS\n"
    "Talk    mail  tg  ssh NAME@HOST  share  say TEXT\n"
    "Watch   play WORDS  music WORDS  pins WORDS\n"
    "Time    date  timer 10m  alarm 7:30  cal  stopwatch\n"
    "Ask     ask WORDS (Claude), or type what you want\n"
    "Device  wifi NAME  bt  bt sound  brightness 50\n"
    "        update\n"
    "More    calc 2+2  run FILE  apps  mem  clear  exit\n"
    "\n"
    "Keys    Ctrl-O   letters on files, links, IPs\n"
    "        Alt+n a e i o u y / 1   ñ á é í ó ú ü ¿ ¡\n"
    "        Ctrl-C   stops; q/Esc leave (editor: Ctrl-Q)\n"
    "        Tab      completes a name\n"
    "        Shift+Up/Down  read what scrolled away\n"
    "\n"
    "help mail  how one command works\n"
    "help all   every line\n";

/* the lines of shell_help that start with the word, with their continuation lines; how many */
static int help_lines(const char *word, int anywhere)
{
    size_t n = strlen(word);
    int found = 0, on = 0;
    for (const char *p = shell_help, *end; (end = strchr(p, '\n')); p = end + 1) {
        const char *at = strstr(p, word);
        if (anywhere)
            on = at && at < end;
        else if (*p != ' ')
            on = !strncmp(p, word, n) && (p[n] == ' ' || p[n] == '|');
        if (on)
            term_data(p, (size_t)(end + 1 - p)), found++;
    }
    return found;
}

static void cmd_help(void)
{
    const char *word = sh.argc > 1 ? sh.argv[1] : NULL;
    if (word && strcmp(word, "all")) {
        if (!help_lines(word, 0) && !help_lines(word, 1))
            fail("help", word, "no such command");
    } else
        term_puts(word || term_captured() ? shell_help : help_short); /* a pipe and `ask` get every line */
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
    if (sh.argc < 2)
        fail("cat", NULL, "needs a FILE");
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
            term_data(buf, (size_t)n);
            last = buf[n - 1];
        }
        plat_close(h);
        if (last != '\n' && !term_captured())
            term_putc('\n');
        if (n < 0)
            fail("cat", sh.argv[i], fs_error((int)n));
    }
}

static void cmd_echo(void)
{
    for (int i = 1; i < sh.argc; i++) {
        if (i > 1) term_putc(' ');
        term_data(sh.argv[i], strlen(sh.argv[i]));
    }
    term_putc('\n');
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
    int r = fs_copy(sh.path, sh.path2);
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
    if (sh.argc < 2)
        fail("rm", NULL, "needs a PATH");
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
    if (sh.argc < 2)
        fail("mkdir", NULL, "needs a DIR");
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
    size_t shell = shell_ram() + pipe_ram(), edit = edit_ram(), term = term_ram(), net = net_ram() + link_ram(), ssh = ssh_ram();
    size_t nlram = nl_ram() + words_ram() + sizeof plain, clk = clock_ram(), lang = lang_ram(), files = fs_ram(), web = web_ram(), find = find_ram();
    char text[400];
    snprintf(text, sizeof text,
             "static RAM (bytes)\n  shell  %u\n  screen %u\n  net    %u\n  ssh    %u\n  words  %u\n  clock  %u\n  lang   %u\n  files  %u\n  find   %u\n  mail   %u\n  tg     %u\n  total  %u\nborrowed only while open\n  editor %u\n  web    %u\n  mail   %u\n  ask    %u\n  tg     %u\n",
             (unsigned)shell, (unsigned)term,
             (unsigned)net, (unsigned)ssh, (unsigned)nlram,
             (unsigned)clk, (unsigned)lang, (unsigned)files, (unsigned)find, (unsigned)mail_ram(), (unsigned)tg_ram(),
             (unsigned)(shell + term + net + ssh + nlram + clk + lang + files + find + mail_ram() + tg_ram()), (unsigned)edit, (unsigned)web,
             (unsigned)mail_lent(), (unsigned)ask_ram(), (unsigned)tg_lent());
    term_puts(text);
    size_t room, most = plat_heap_most(&room);
    if (most) {
        snprintf(text, sizeof text, "heap in the last video: %u of %u\n", (unsigned)most, (unsigned)room);
        term_puts(text);
    }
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

static void cmd_tg(void)
{
    tg_cmd(sh.argc, sh.argv);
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

/* `play`, `yt`, `music` and `pins` are one app inside picoos (the player repo's play.c): the search box, the grid and the
 * playing are all there. A first byte of \x02 marks a music search, \x03 pictures. */
static void play(const char *name, char mark)
{
    const char *url = sh.argc == 2 ? sh.argv[1] : "";
    char words[128] = { mark };
    if (plat_wifi_state() == PLAT_ENODEV) {
        term_puts(name);
        term_puts(": needs the Pico\n");
        return;
    }
    if (mark != '\x03' && !strncmp(url, "https://", 8)) {
        if (!ytlink(url, words, sizeof words)) {
            term_puts(name);
            term_puts(": not a YouTube video link\n");
            return;
        }
    } else {
        static const char *const kinds[] = { "album", "artist", "playlist" }; /* the player's ytsearch.h: \x03, \x04, \x05 */
        for (int i = 0; mark == '\x02' && sh.argc > 2 && i < 3; i++)
            if (!strcmp(sh.argv[1], kinds[i])) {
                words[1] = (char)(3 + i);
                sh.argv[1] = sh.argv[0];
                sh.argc--;
                memmove(sh.argv, sh.argv + 1, (size_t)sh.argc * sizeof sh.argv[0]);
            }
        join_words(words, 96); /* the app's search takes no more */
    }
    int err = plat_app_run(APP_PLAY, words);
    if (err != PLAT_OK) {
        term_puts(name);
        term_puts(err == PLAT_ENOENT ? ": not on the board (update or picoos install)\n" : ": could not start\n");
    }
}
static void cmd_play(void) { play("play", '\0'); }
static void cmd_yt(void) { play("yt", '\0'); }
static void cmd_music(void) { play("music", '\x02'); }
static void cmd_pins(void) { play("pins", '\x03'); }

static void run_line(void);
/* ---- plain language: words.c makes the lines, here they are asked about and run ---- */

struct names {
    char *to, *end;
};

static void add_name(const char *name, const plat_info *info, void *ctx)
{
    struct names *n = ctx;
    size_t len = strlen(name);
    if (name[0] == '.' || n->to + len + 3 > n->end)
        return;
    *n->to++ = info->type == PLAT_DIR ? 'd' : 'f';
    memcpy(n->to, name, len + 1);
    n->to += len + 1;
}

static void look_around(void)
{
    char *names = plat_lent(); /* nothing else has it at the prompt; the plan does not need it any more once it is made */
    struct names n = { names, names + 16 * 1024 };
    plat_list(sh.cwd, add_name, &n);
    *n.to = '\0';
    plain.about.names = names;
    plain.about.now = plat_time();
    clock_numbers(&plain.about.timer, &plain.about.alarm, &plain.about.brightness);
}

static int yes(const char *question)
{
    term_puts(question);
    term_puts(" y/n ");
    int k = term_key();
    term_puts(k == 'y' || k == 'Y' || k == KEY_ENTER ? "y\n" : "n\n");
    return k == 'y' || k == 'Y' || k == KEY_ENTER;
}

static int starts(const char *line, const char *const *names, size_t n)
{
    size_t len = strcspn(line, " ");
    while (n--)
        if (strlen(names[n]) == len && !memcmp(names[n], line, len))
            return 1;
    return 0;
}

/* Is it over at once and has nothing to do with the files? Then it need not wait behind a player that fills the screen. */
static int quick(const char *line)
{
    static const char *const names[] = { "timer", "alarm", "brightness", "note", "cal", "tz" };
    return starts(line, names, sizeof names / sizeof *names) && strchr(line, ' ') && !strpbrk(line, ">|");
}

static int stays(const char *line) /* it keeps the screen until the owner leaves it */
{
    static const char *const names[] = { "yt", "music", "pins", "edit", "web", "search", "mail", "tg", "ssh", "share", "stopwatch", "note" };
    return starts(line, names, sizeof names / sizeof *names) && !quick(line) && !strpbrk(line, ">|");
}

/* Does what the sentence says; 0: it is not an order. */
static int say(const char *words, int guess)
{
    struct plan *p = &plain.plan;
    snprintf(plain.sentence, sizeof plain.sentence, "%s", words); /* words is in sh.line, which the lines overwrite */
    look_around();
    words_plan(plain.sentence, &plain.about, p);
    if (!p->n || p->step[0].sure < guess)
        return 0;
    if (p->n == 1 && p->step[0].missing) { /* a detail was not said: ask, then read it all as one sentence */
        term_puts(p->step[0].missing);
        term_putc(' ');
        if (term_line("", plain.answer, sizeof plain.answer, 0) <= 0)
            return 1;
        const char *line = p->step[0].line;
        const char *form = !strncmp(line, "timer", 5) ? "set a timer for %s" : !strncmp(line, "alarm", 5) ? "set an alarm at %s"
                           : !strncmp(line, "tz", 2) ? "set the time zone to %s" : !strncmp(line, "brightness", 10) ? "set the brightness to %s"
                           : !strncmp(line, "calc", 4) ? "what is %s" : NULL;
        if (form) {
            snprintf(plain.sentence, sizeof plain.sentence, form, plain.answer);
            words_plan(plain.sentence, &plain.about, p);
            if (!p->n || p->step[0].missing) {
                term_puts("not sure what you mean (try help)\n");
                return 1;
            }
        } else {
            size_t n = strlen(line);
            snprintf(p->step[0].line + n, sizeof p->step[0].line - n, " %s", plain.answer);
            p->step[0].missing = NULL;
        }
    }
    int order[PLAN_MOST], n = 0, unsure = 0;
    for (int i = 0; i < p->n; i++) {
        int at = n++;
        if (quick(p->step[i].line))
            while (at && stays(p->step[order[at - 1]].line)) {
                order[at] = order[at - 1];
                at--;
            }
        order[at] = i;
        unsure |= p->step[i].sure < 45;
    }
    term_failed();
    for (int i = 0; i < n; i++) {
        int k = order[i];
        if (p->step[k].missing) { /* one of several: the command itself says what it wants */
            term_puts("skipped, a detail is missing: ");
            term_text(p->step[k].line);
            term_putc('\n');
            continue;
        }
        term_puts("> ");
        term_text(p->step[k].line);
        term_putc('\n');
        if ((unsure || p->step[k].ask) && !yes(unsure ? "is that what you mean?" : "sure?"))
            return 1;
        snprintf(sh.line, sizeof sh.line, "%s", p->step[k].line);
        run_line();
        if (term_failed() && i + 1 < n) { /* "copy it and delete the old one": not when the copy failed */
            term_puts("stopped there\n");
            return 1;
        }
    }
    return 1;
}

/* A line that starts with a command's name: is it that command, or a sentence ("play some music", "find my notes about...")? */
static int is_sentence(const char *line)
{
    static const char small[] = " the my it a an this that me to for about some all in on and your of please them those what how with from at up is do i no any ";
    static const char *const always[] = { "clear", "mem", "pwd", "apps", "stopwatch", "exit", "play" }, *const never[] = { "echo", "say", "yt", "music", "pins", "ask", "do", "grep" };
    char cmd[12] = "", one[OS_NAME_MAX] = "", spaced[OS_NAME_MAX + 3];
    int count = 0;
    sscanf(line, "%11s %63s", cmd, one);
    for (const char *p = line; *p; p += strspn(p, " ")) {
        p += strcspn(p, " ");
        count++;
    }
    count--; /* words behind the command */
    if (!count || strchr(line, '"') || starts(cmd, never, sizeof never / sizeof *never))
        return 0;
    if (starts(cmd, always, sizeof always / sizeof *always))
        return !strstr(line, "https://");
    snprintf(spaced, sizeof spaced, " %s ", one);
    int little = strstr(small, spaced) != NULL && (one[1] ? count > 1 || strstr(" it this that them all ", spaced) : count > 2), digit = isdigit((unsigned char)one[0]);
    plat_info info;
    int file = fs_resolve(sh.cwd, one, sh.path) == PLAT_OK && plat_stat(sh.path, &info) == PLAT_OK;
#define IS(name) !strcmp(cmd, name)
#define ONE(name) !strcmp(one, name)
    if (IS("note"))
        return ONE("that") || ONE("down") || ONE("to");
    if (IS("search") || IS("find"))
        return little || ONE("youtube") || ONE("google") || strstr(line, " on youtube") || strstr(line, " my ") || strstr(line, "video") || strstr(line, "song") ||
               strstr(line, "picture") || strstr(line, "photo") || strstr(line, " in ") || strstr(line, " and ") || strstr(line, "artist") || strstr(line, "album");
    if (IS("timer")) {
        size_t n = strspn(one, "0123456789");
        return !digit ? !ONE("rm") : !one[n] && count > 1;
    }
    if (IS("alarm"))
        return !(ONE("rm") || (digit && strchr(one, ':') && !strstr(line, " am") && !strstr(line, " pm") && !strpbrk(one, "amp")));
    if (IS("date"))
        return !digit && !ONE("sync");
    if (IS("cal"))
        return !ONE("add") || !strpbrk(line, "0123456789") || !strstr(line, "-");
    if (IS("tz"))
        return !digit && one[0] != '+' && one[0] != '-';
    if (IS("brightness"))
        return !digit;
    if (IS("calc"))
        return strstr(line, " times ") || strstr(line, " plus ") || strstr(line, " minus ") || strstr(line, " divided ") || strstr(line, " by ") || strstr(line, " of ");
    if (IS("wifi"))
        return little || count > 1;
    if (IS("bt"))
        return !(count == 1 && (ONE("pair") || ONE("off") || ONE("sound"))) && !(count == 2 && !strcmp(line, "bt sound off"));
    if (IS("ssh"))
        return !strchr(one, '@') && !ONE("key");
    if (IS("mail"))
        return !(digit || ONE("thread") || ONE("reply") || ONE("new") || ONE("send") || ONE("login"));
    if (IS("web") || IS("get"))
        return !strchr(one, '.') && !strchr(one, ':');
    if (IS("update"))
        return !file;
    if (IS("help"))
        return little || count > 1;
    if (IS("more") || IS("head") || IS("wc"))
        return !file && !digit;
    if (IS("share") || IS("edit") || IS("run") || IS("ping"))
        return little || (count > 1 && (file || !IS("run")));
    return little; /* ls cd cat cp mv rm mkdir tg */
#undef IS
#undef ONE
}

static void cmd_do(void)
{
    term_puts("just type what you want, for example: play some jazz and set a timer for 10 minutes\n");
}

static void cmd_say(void) /* a quoted "say"; the plain one takes its line whole, in run_line() */
{
    char text[OS_LINE_MAX] = "";
    join_words(text, sizeof text);
    say_cmd(text);
}

static void cmd_clock(void)
{
    clock_cmd(sh.argc, sh.argv);
}

static void end_pipe(const char *shown)
{
    int r = pipe_end();
    if (r != PLAT_OK)
        fail(shown, NULL, r == PIPE_FAILED ? "not written" : fs_error(r));
}

static void cmd_note(void) /* echo WORDS >> /notes.txt */
{
    if (sh.argc == 1) {
        edit_run("/notes.txt", "notes.txt");
    } else if (pipe_active()) {
        fail("note", NULL, "not inside | or >");
    } else {
        pipe_start("/notes.txt", 1);
        cmd_echo();
        end_pipe("notes.txt");
    }
}

static void cmd_ask(void)
{
    ask_cmd(sh.argc, sh.argv);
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

static void cmd_get(void)
{
    char name[OS_NAME_MAX] = "";
    if (sh.argc < 2 || sh.argc > 3) {
        fail("get", NULL, "needs ADDRESS [FILE]");
    } else if (sh.argc == 2 && term_captured() == 1) {
        web_get(sh.argv[1], NULL);
    } else {
        if (sh.argc == 2) { /* the last part of the address, or page.html */
            const char *p = strstr(sh.argv[1], "://");
            p = strchr(p ? p + 3 : sh.argv[1], '/');
            size_t n = p ? strcspn(p, "?#") : 0;
            const char *end = p + n;
            while (n && end[-1] != '/')
                end--, n--;
            n = p ? strcspn(end, "?#") : 0;
            snprintf(name, sizeof name, "%.*s", (int)n, end);
            if (!name[0] || name[0] == '.')
                snprintf(name, sizeof name, "page.html");
        }
        if (resolve("get", name[0] ? name : sh.argv[2], sh.path))
            web_get(sh.argv[1], sh.path);
    }
}

static void cmd_share(void)
{
    if (sh.argc > 2)
        fail("share", NULL, "needs one PATH or none");
    else if (sh.argc == 1)
        share_cmd(sh.cwd, sh.cwd);
    else if (resolve("share", sh.argv[1], sh.path))
        share_cmd(sh.path, sh.argv[1]);
}

static void cmd_update(void)
{
    if (sh.argc > 2)
        fail("update", NULL, "needs one FILE or none");
    else if (sh.argc == 1)
        update_cmd(NULL, NULL);
    else if (resolve("update", sh.argv[1], sh.path))
        update_cmd(sh.path, sh.argv[1]);
}

static void cmd_mail(void)
{
    mail_cmd(sh.argc, sh.argv);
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

/* how: '-' only reads, so `ask` may run it unasked; '1' only reads when it stands alone;
 * '!' needs the screen, so it cannot stand in a pipe; ' ' the rest */
static const struct {
    const char *name;
    void (*run)(void);
    char how;
} commands[] = {
    { "apps", cmd_apps, '-' },
    { "help", cmd_help, '-' }, { "ls", cmd_ls, '-' }, { "cd", cmd_cd, '-' },
    { "pwd", cmd_pwd, '-' }, { "cat", cmd_cat, '-' }, { "echo", cmd_echo, '-' },
    { "cp", cmd_cp, ' ' }, { "mv", cmd_mv, ' ' }, { "rm", cmd_rm, ' ' },
    { "mkdir", cmd_mkdir, ' ' }, { "edit", cmd_edit, '!' }, { "clear", cmd_clear, '!' },
    { "mem", cmd_mem, '-' }, { "wifi", cmd_wifi, '1' }, { "bt", cmd_bt, '!' }, { "ping", cmd_ping, ' ' },
    { "play", cmd_play, '!' }, { "yt", cmd_yt, '!' }, { "music", cmd_music, '!' }, { "pins", cmd_pins, '!' }, { "ssh", cmd_ssh, '!' }, { "tg", cmd_tg, '!' },
    { "do", cmd_do, '!' }, { "exit", cmd_exit, '!' }, { "ask", cmd_ask, '!' },
    { "date", cmd_clock, '1' }, { "tz", cmd_clock, '1' }, { "timer", cmd_clock, ' ' }, { "alarm", cmd_clock, '1' },
    { "cal", cmd_clock, '1' }, { "stopwatch", cmd_clock, '!' }, { "brightness", cmd_clock, ' ' }, { "note", cmd_note, ' ' },
    { "find", cmd_find, '-' }, { "web", cmd_web, ' ' }, { "search", cmd_web, ' ' }, { "get", cmd_get, ' ' },
    { "mail", cmd_mail, ' ' }, { "share", cmd_share, '!' }, { "update", cmd_update, '!' },
    { "calc", cmd_calc, '-' }, { "say", cmd_say, '!' }, { "run", cmd_script, ' ' },
};
enum { COMMANDS = sizeof commands / sizeof commands[0] };

static int find_command(const char *name, size_t n)
{
    int i = 0;
    while (i < COMMANDS && (strlen(commands[i].name) != n || memcmp(name, commands[i].name, n)))
        i++;
    return i < COMMANDS ? i : -1;
}

/* ---- Tab ---- */

static void tab_name(const char *name, int dir)
{
    if (strncmp(name, tab.begin, tab.n) || (name[0] == '.' && !tab.n))
        return;
    if (tab.print) {
        term_text(name);
        term_puts(dir ? "/  " : "  ");
    } else if (!tab.count++) {
        snprintf(tab.same, sizeof tab.same, "%s", name);
        tab.dir = dir;
    } else {
        size_t i = 0;
        while (tab.same[i] && tab.same[i] == name[i])
            i++;
        while (i && (tab.same[i] & 0xC0) == 0x80) /* not half a letter */
            i--;
        tab.same[i] = '\0';
    }
}

static void tab_file(const char *name, const plat_info *info, void *ctx)
{
    (void)ctx;
    tab_name(name, info->type == PLAT_DIR);
}

/* The first word of a command is completed to a command, any other to a file or directory */
static void tab_names(int first)
{
    static const char *const filters[] = { "grep", "head", "wc", "more" };
    if (first) {
        for (int i = 0; i < COMMANDS; i++)
            tab_name(commands[i].name, 0);
        for (int i = 0; i < 4; i++)
            tab_name(filters[i], 0);
    } else {
        plat_list(sh.path, tab_file, NULL);
    }
}

/* The word before the cursor grows as far as the names that begin so agree; when that adds nothing, they are listed */
static void complete(size_t *len, size_t *cur)
{
    char quote = 0;
    int words = 0, in = 0;
    size_t w = 0;
    for (size_t i = 0; i < *cur; i++) { /* as parse() splits */
        char c = sh.line[i];
        int apostrophe = c == '\'' && i && in_word(sh.line[i - 1]);
        if (quote && c == quote && !(apostrophe && in_word(sh.line[i + 1]))) {
            quote = 0;
            continue;
        }
        if (!quote && (c == ' ' || c == '>' || c == '|')) {
            words = c == '|' ? 0 : words + (in || c == '>');
            in = 0;
            w = 0;
            continue;
        }
        in = 1;
        if (!quote && (c == '"' || (c == '\'' && !apostrophe))) {
            quote = c;
            continue;
        }
        if (!quote && c == '\\' && i + 1 < *cur)
            c = sh.line[++i];
        if (w + 1 < sizeof tab.word)
            tab.word[w++] = c;
    }
    tab.word[w] = '\0';
    char *slash = strrchr(tab.word, '/');
    int first = !words && !slash;
    tab.begin = slash ? slash + 1 : tab.word;
    tab.n = strlen(tab.begin);
    if (first && !tab.n)
        return;
    if (slash) {
        char kept = slash[1];
        slash[1] = '\0';
        int r = fs_resolve(sh.cwd, tab.word, sh.path);
        slash[1] = kept;
        if (r != PLAT_OK)
            return;
    } else {
        memcpy(sh.path, sh.cwd, sizeof sh.path);
    }
    tab.count = tab.print = 0;
    tab_names(first);
    if (!tab.count)
        return;
    char add[2 * OS_NAME_MAX + 3];
    size_t n = 0, same = strlen(tab.same);
    for (size_t i = tab.n; i < same; i++) {
        char c = tab.same[i];
        if (!quote && (strchr(" \"\\|>", c) || (c == '\'' && !(i && in_word(tab.same[i - 1])))))
            add[n++] = '\\';
        add[n++] = c;
    }
    if (tab.count == 1) {
        if (tab.dir)
            add[n++] = '/';
        else {
            if (quote)
                add[n++] = quote;
            add[n++] = ' ';
        }
    }
    if (n && *len + n < OS_LINE_MAX) {
        memmove(sh.line + *cur + n, sh.line + *cur, *len - *cur + 1);
        memcpy(sh.line + *cur, add, n);
        *cur += n;
        *len += n;
    } else if (!n) {
        show_line(sh.line, *len, *len);
        term_putc('\n');
        tab.print = 1;
        tab_names(first);
        term_putc('\n');
    }
}

static int is_filter(const char *name) /* with a file after it, it can come first */
{
    return !strcmp(name, "grep") || !strcmp(name, "head") || !strcmp(name, "wc") || !strcmp(name, "more");
}

/* A typed line that is plain language, not a command. It is taken before parse(), so that an apostrophe (don't) is not an
   open quote. The lines it becomes are run as commands, never read as a sentence again. */
static int plain_words(void)
{
    const char *p = sh.line + strspn(sh.line, " ");
    size_t n = strcspn(p, " ");
    const char *rest = p + n + strspn(p + n, " ");
    if (!*p || strpbrk(p, ">|"))
        return 0;
    if (n == 2 && !memcmp(p, "do", 2) && *rest) {
        if (!say(rest, 0))
            term_puts("not sure what you mean (try help)\n");
        return 1;
    }
    char first[8] = "";
    if (n < sizeof first)
        memcpy(first, p, n), first[n] = '\0';
    if (is_filter(first) || find_command(p, n) >= 0)
        return is_sentence(p) && say(p, 0);
    if (find_app(p, n) >= 0 && !is_sentence(p))
        return 0;
    if (!*rest)
        return say(p, 60); /* one word: "calendar", or a command with a slip in it */
    if (!say(p, 0))
        term_puts("not sure what you mean (try help)\n");
    return 1;
}

static void run_command(void)
{
    const char *name = sh.argv[0];
    int i = find_command(name, strlen(name));
    int app = i < 0 ? find_app(name, strlen(name)) : -1;
    if (i < 0 && app < 0)
        fail(name, NULL, "unknown command (try help)");
    else if (term_captured() && (i < 0 || commands[i].how == '!' || (commands[i].run == cmd_note && sh.argc == 1) ||
                                 (commands[i].run == cmd_mail && !mail_reads(sh.argc, sh.argv))))
        fail(name, NULL, "needs the screen, so it cannot stand here");
    else if (i >= 0)
        commands[i].run();
    else
        run_app(app);
}

static int add_filter(int at, int n) /* the words at.. as a filter */
{
    const char *why = pipe_filter(n, sh.argv + at);
    if (why)
        fail(sh.argv[at], NULL, why);
    return !why;
}

static void run_line(void)
{
    static char cat[] = "cat";
    const char *p = sh.line + strspn(sh.line, " ");
    if (!strncmp(p, "say", 3) && (p[3] == ' ' || !p[3])) {
        say_cmd(p + 3); /* all of it is spoken: no quotes, no |, no > */
        return;
    }
    if (!parse())
        return;
    if (sh.all == 0) {
        if (sh.redirect)
            term_puts("error: > needs a command before it\n");
        return;
    }
    int first = is_filter(sh.argv[0]); /* grep WORD FILE is cat FILE | grep WORD */
    if (!first && sh.argc == sh.all && !sh.redirect) {
        run_command();
        return;
    }
    if (pipe_active()) {
        fail(sh.argv[0], NULL, "no | or > inside another one");
        return;
    }
    if (first && (sh.argc < 2 || !add_filter(0, sh.argc - 1))) {
        if (sh.argc < 2)
            fail(sh.argv[0], NULL, "needs a FILE");
        return;
    }
    for (int at = sh.argc + 1, n; at < sh.all; at += n + 1) {
        for (n = 0; sh.argv[at + n]; n++)
            ;
        if (!add_filter(at, n)) {
            pipe_drop();
            return;
        }
    }
    if (sh.redirect && !resolve(sh.argv[0], sh.redirect, sh.path)) {
        pipe_drop();
        return;
    }
    char shown[OS_NAME_MAX];
    snprintf(shown, sizeof shown, "%s", sh.redirect ? sh.redirect : "");
    if (first) {
        sh.argv[0] = cat;
        sh.argv[1] = sh.argv[sh.argc - 1];
        sh.argc = 2;
    }
    pipe_start(sh.redirect ? sh.path : NULL, sh.append);
    run_command();
    end_pipe(shown);
}

/* Any part of a path that starts with a dot: /.ssh_key, /.ask_key */
static int hidden(const char *s)
{
    for (int start = 1; *s; start = *s++ == '/')
        if (start && s[0] == '.' && s[1] && s[1] != '/' && !(s[1] == '.' && (!s[2] || s[2] == '/')))
            return 1;
    return 0;
}

int shell_check(const char *line)
{
    snprintf(sh.line, sizeof sh.line, "%s", line);
    if (!parse() || !sh.all)
        return SHELL_UNKNOWN;
    int safe = !sh.redirect;
    for (int i = 0; i < sh.all; i++)
        if (sh.argv[i] && hidden(sh.argv[i]))
            safe = 0;
    if (!is_filter(sh.argv[0])) {
        int i = find_command(sh.argv[0], strlen(sh.argv[0]));
        if (i < 0)
            return SHELL_UNKNOWN;
        if (commands[i].how == '!' || (commands[i].run == cmd_mail && !mail_reads(sh.argc, sh.argv)))
            return SHELL_UNKNOWN; /* `ask` can read mail when the user says yes; it can never send one */
        if (commands[i].how != '-' && (commands[i].how != '1' || sh.argc != 1))
            safe = 0;
    }
    return safe ? SHELL_SAFE : SHELL_ASK;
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
    term_puts("picoos - type help, or say what you want\n");
    update_boot(); /* before anything that may save a file */
    clock_load();
    net_bt_alone();
    while (!sh.quit && read_line()) {
        if (plain_words())
            continue;
        snprintf(plain.sentence, sizeof plain.sentence, "%s", sh.line); /* parse() cuts sh.line */
        run_line();
        if (plain.sentence[0])
            words_remember(&plain.about, plain.sentence); /* "delete it" may come next */
    }
    term_flush();
}
