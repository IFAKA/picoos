/* Portable parts of the OS. Only plat.h and the C library's string/format
 * functions are used here: no heap, no host headers. */
#ifndef OS_H
#define OS_H

#include <stddef.h>

#include "plat.h"

#define OS_PATH_MAX 256      /* including the final NUL */
#define OS_NAME_MAX 64       /* longest name the OS will create */
#define OS_LINE_MAX 512      /* command line, including NUL */
#define EDIT_MAX (64 * 1024) /* largest file the editor opens */

/* term.c: buffered console output */
void term_put(const char *s, size_t n);
void term_puts(const char *s);
void term_putc(char c);
void term_text(const char *s); /* control bytes shown as '?' */
const char *term_ascii(unsigned u); /* the nearest thing the font has, as UTF-8; good until the next call */
/* text is UTF-8: one character is one column on the screen */
size_t term_next(const char *s, size_t n, size_t at); /* where the character after the one at `at` begins */
size_t term_back(const char *s, size_t at);           /* where the character before `at` begins */
size_t term_columns(const char *s, size_t n);         /* characters in n bytes */
size_t term_bytes(const char *s, size_t n, size_t columns); /* bytes of the first `columns` characters */
void term_dots(char *s, size_t columns);              /* a longer one is cut and ends in ".." */
void term_cut(char *s, size_t columns);               /* no longer than that; half a letter at the end goes too */
size_t term_typed(int key, char *to);                /* the bytes a key types (to holds 3); 0: it types none */
const char *term_cell(const char *s, size_t len);     /* what to print for one character of a file: one column */
char term_plain(char c);       /* '?' for a control byte; new line and tab stay */
void term_data(const char *s, size_t n); /* a file's bytes: plain on the screen, untouched in a pipe */
int term_key(void);            /* flushes, then waits for a key */
int term_key_or(int (*idle)(void)); /* the same; idle runs while no key comes and no alarm rings, 1 from it = KEY_NONE (it printed) */
int term_line(const char *prompt, char *to, size_t size, int secret); /* its length, -1 on Esc or ^C, -2 a secret that is too long */
void term_flush(void);
/* While something loads: was it asked to stop? ^C, Esc, and with `q` also the key q. */
int term_stop_key(int q);
int term_key_ready(int ms); /* plat_key_ready, with all that was printed sent first: for loops that wait and tell */
/* All text of all commands passes here, so a pipe, a > or `ask` can take any command's. */
typedef void term_sink(const char *s, size_t n);
void term_pipe(term_sink *to);    /* the shell's | and >; NULL ends it */
void term_capture(term_sink *to); /* instead of the screen; NULL ends it */
int term_captured(void);          /* 0 on the screen, 1 in a pipe, 2 captured */
void term_raw(const char *s, size_t n); /* past the pipe, to the screen or the capture */
/* The bar of DESIGN.md, from where the cursor is: left is what goes on (may come from outside), keys ("o go  q quit")
 * stand on the right. When both do not fit, the last key, the way out, stays. */
void term_bar(term_sink *to, int cols, const char *left, const char *keys);
void term_error(int on);          /* 1: this is an error message, it skips the pipe; 0: over */
int term_failed(void);            /* was there one? forgets it */
size_t term_ram(void);

/* pipe.c: what stands after a command, | and > */
#define PIPE_FAILED (-100)      /* the command said an error, so the file was left as it was */
const char *pipe_filter(int argc, char **argv); /* adds one after the others; NULL, or what is wrong with it */
void pipe_drop(void);           /* forgets them, when the line turns out wrong */
void pipe_start(const char *path, int append); /* path: of >, or NULL for the screen */
int pipe_end(void);
int pipe_active(void);
size_t pipe_ram(void);

/* ask.c: Claude, with the shell as its tool */
void ask_cmd(int argc, char **argv);
void ask_begin(void);                    /* | ask: a text comes, */
void ask_feed(const char *s, size_t n);
void ask_piped(const char *question);    /* and this is asked about it */
size_t ask_ram(void);                    /* borrowed, above what the web borrows */

/* Who has which part of the lent RAM. `ask` runs `web` and `mail`, and `mail` uses the page of `web`, so these three do
 * not overlap; the editor and the apps take all of it. */
enum { LENT_MAIL = 40 * 1024, LENT_ASK = 48 * 1024 };

/* mail.c: reads over IMAP, sends over SMTP */
void mail_cmd(int argc, char **argv);
int mail_reads(int argc, char **argv); /* 0: this one writes, sends or asks for a password */
size_t mail_ram(void);                 /* static */
size_t mail_lent(void);

/* say.c */
void say_cmd(const char *text);

/* clock.c: date, alerts (timers, alarms, calendar) and the apps around them */
void clock_load(void);
int alerts_tick(void);    /* 1 while a banner is up */
void alerts_dismiss(void);
void clock_sync(const char *http_date); /* "Tue, 22 Dec 2026 10:00:00 GMT" */
void clock_stamp(char *out, size_t n); /* the same way, with the hours from UTC; "" while the clock is not set */
long long clock_local(long long utc, char *day, size_t n); /* in local seconds; day: "24 Dec" */
void clock_numbers(int *timer, int *alarm, int *light);
void clock_cmd(int argc, char **argv); /* date tz timer alarm cal stopwatch brightness */
size_t clock_ram(void);

/* lang.c: calc, and the small language `run` executes */
int lang_running(void);
void calc_cmd(int argc, char **argv);
void find_cmd(int argc, char **argv); /* find.c: search the files */
size_t find_ram(void);
void run_cmd(const char *path, const char *shown_name);
size_t lang_ram(void);

/* web.c: a text browser. `web [ADDRESS]`, `search WORDS`, `date sync` */
void web_cmd(int argc, char **argv);
void web_get(const char *address, const char *path); /* path NULL: to the pipe */
/* a text of another command (mail.c) in the same page, pager and pipe */
void web_text_new(void);
void web_text_kind(int is_html);        /* what the next bytes are; they are UTF-8 */
void web_text_hang(void);               /* the second and later rows of a long line stand two columns in */
int web_text_byte(unsigned char c);     /* 0: the page is full */
char *web_text(size_t *len);
void web_text_cut(size_t len);          /* forgets what is after it */
void web_text_show(const char *note);
/* the screen lines of that text: where one ends and the next starts, the one before, and a screen of them from `top` */
size_t web_line_end(size_t at, int cols, size_t *next);
size_t web_line_before(size_t top, int cols);
void web_draw(size_t top, int rows, int cols, const char *note, const char *keys); /* the bar (term_bar); NULL never */
int web_time(void); /* asks a server for the time; 1 on success */
size_t web_ram(void);

/* fs.c: paths and safe writing */
const char *fs_error(int err);
/* Resolves arg against cwd into out[OS_PATH_MAX]. Fails on ".." above "/". */
int fs_resolve(const char *cwd, const char *arg, char *out);
int fs_name_ok(const char *path);

/* A file is written to a temporary name and renamed into place only when
 * every byte is safely stored, so a failure leaves the old file intact. */
typedef struct {
    int h;
    int err;
    const char *dest;
    char tmp[OS_PATH_MAX];
} fs_writer;
int fs_begin(fs_writer *w, const char *dest);
void fs_put(fs_writer *w, const void *data, size_t n);
int fs_append_file(fs_writer *w, const char *path);
int fs_commit(fs_writer *w);
void fs_abort(fs_writer *w);

long fs_slurp(const char *path, char *buf, size_t n); /* bytes read (cut at n), or error */
int fs_save(const char *path, const void *data, size_t n);
int fs_copy(const char *from, const char *to);
size_t fs_ram(void);

void edit_run(const char *path, const char *shown_name);
void edit_at(int line); /* the next edit_run starts on this line */
size_t edit_ram(void);

/* net.c: the wifi and ping commands */
void net_wifi(int argc, char **argv);
void net_ping(int argc, char **argv);
void net_bt(int argc, char **argv); /* the Bluetooth keyboard */
void net_bt_alone(void); /* at the start: with no keyboard saved and nothing typed, pairs one by itself */
int net_bt_idle(void);   /* for the prompt: the white button pairs a new keyboard; 1 = it printed */
void net_bt_typed(void); /* a key has come: no more keyboard hint */
void net_boot(void); /* joins the saved network, does not wait */
void net_tick(void); /* call while idle: rejoins when the network is lost */
size_t net_ram(void);

/* ssh.c */
void ssh_cmd(int argc, char **argv);
size_t ssh_ram(void);

/* share.c: files to and from a phone, over a web page */
void share_cmd(const char *path, const char *shown_name);

/* tg.c: Telegram: the sign-in, the list of chats and one chat */
void tg_cmd(int argc, char **argv);
size_t tg_lent(void); /* borrowed while it runs, above the text page of web */
size_t tg_ram(void);  /* static */

/* hints.c: letters on the things on the screen. out: text to type or a command to run */
enum { HINT_NONE, HINT_TYPE, HINT_RUN };
int hints_run(const char *cwd, char *out, size_t n, int *line);

void shell_run(void);
void shell_exec(const char *line); /* one command line, for scripts */
enum { SHELL_UNKNOWN, SHELL_ASK, SHELL_SAFE };
extern const char shell_help[];
int shell_check(const char *line); /* SAFE: only reads, and no hidden file; UNKNOWN: no command; else ASK */
size_t shell_ram(void);

#endif
