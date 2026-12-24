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
int term_key(void);            /* flushes, then waits for a key */
void term_flush(void);
size_t term_ram(void);

/* clock.c: date, alerts (timers, alarms, calendar) and the apps around them */
void clock_load(void);
int alerts_tick(void);    /* 1 while a banner is up */
void alerts_dismiss(void);
void clock_sync(const char *http_date); /* "Tue, 22 Dec 2026 10:00:00 GMT" */
void clock_cmd(int argc, char **argv); /* date tz timer alarm cal stopwatch brightness */
size_t clock_ram(void);

/* lang.c: calc, and the small language `run` executes */
void calc_cmd(int argc, char **argv);
void find_cmd(int argc, char **argv); /* find.c: search the files */
size_t find_ram(void);
void run_cmd(const char *path, const char *shown_name);
size_t lang_ram(void);

/* web.c: a text browser. `web [ADDRESS]`, `search WORDS`, `date sync` */
void web_cmd(int argc, char **argv);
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
size_t fs_ram(void);

void edit_run(const char *path, const char *shown_name);
void edit_at(int line); /* the next edit_run starts on this line */
size_t edit_ram(void);

/* net.c: the wifi and ping commands */
void net_wifi(int argc, char **argv);
void net_ping(int argc, char **argv);
void net_bt(int argc, char **argv); /* the Bluetooth keyboard */
void net_boot(void); /* joins the saved network, does not wait */
void net_tick(void); /* call while idle: rejoins when the network is lost */
size_t net_ram(void);

/* ssh.c */
void ssh_cmd(int argc, char **argv);
size_t ssh_ram(void);

/* hints.c: letters on the things on the screen. out: text to type or a command to run */
enum { HINT_NONE, HINT_TYPE, HINT_RUN };
int hints_run(const char *cwd, char *out, size_t n, int *line);

void shell_run(void);
void shell_exec(const char *line); /* one command line, for scripts */
size_t shell_ram(void);

#endif
