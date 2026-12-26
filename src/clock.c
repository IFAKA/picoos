/* Date and time, and one list of alerts: timers, alarms and calendar events.
 * term_key() calls alerts_tick() while any app waits for a key, so they ring everywhere. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"

#define ALERTS 24
#define TEXT 40
#define DAY 86400LL
#define SET_FROM 1000000000LL /* below: the date was never set */

enum { TIMER, ALARM, DAILY, EVENT };
enum { NETWORK = 1, HAND };
static const char *const kinds[] = { "timer", "alarm", "daily", "event" };

static struct {
    struct {
        long long due;
        int kind, used;
        char text[TEXT];
    } a[ALERTS];
    int tz;     /* hours from UTC */
    int eu;     /* one more in summer, on Europe's dates */
    int ahead;  /* that hour is in the clock now */
    int loaded; /* the time zone is known */
    int from;   /* who set the clock since the start: 0 nobody, NETWORK or HAND */
    int ringing;
    int light;  /* the screen's brightness, 0: never set */
    char banner[64];
    char file[ALERTS * (TEXT + 32) + 32];
} ck;

size_t clock_ram(void)
{
    return sizeof ck;
}

/* ---- calendar arithmetic (proleptic Gregorian, years from March) ---- */

static long long days_from(int y, int m, int d)
{
    y -= m <= 2;
    long long era = y / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void date_of(long long days, int *y, int *m, int *d)
{
    days += 719468;
    long long era = days / 146097;
    int doe = (int)(days - era * 146097);
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)(yoe + era * 400) + (*m <= 2);
}

/* 1 in Europe's summer time: from the last Sunday of March to the last one of October, 01:00 UTC. */
static int summer(long long utc)
{
    int y, m, d;
    date_of(utc / DAY, &y, &m, &d);
    long long from = days_from(y, 3, 31), to = days_from(y, 10, 31);
    from -= (from + 4) % 7; /* day 0 was a Thursday */
    to -= (to + 4) % 7;
    return ck.eu && utc >= from * DAY + 3600 && utc < to * DAY + 3600;
}

/* From UTC to the clock on the wall, in seconds. */
static long long zone(void)
{
    return (ck.tz + ck.ahead) * 3600LL;
}

/* A clock that set_utc() did not set: is the summer hour in it? (The hour that comes twice counts as the first.) */
static void look_ahead(void)
{
    ck.ahead = summer(plat_time() - (ck.tz + 1) * 3600LL);
}

static void stamp(long long t, char *out, size_t n)
{
    int y, m, d;
    date_of(t / DAY, &y, &m, &d);
    int s = (int)(t % DAY);
    snprintf(out, n, "%04d-%02d-%02d %02d:%02d", y, m, d, s / 3600, s / 60 % 60);
}

static void span(long long s, char *out, size_t n)
{
    if (s < 0)
        s = 0;
    if (s >= 3600)
        snprintf(out, n, "%lldh %02lldm", s / 3600, s / 60 % 60);
    else
        snprintf(out, n, "%lldm %02llds", s / 60, s % 60);
}

static void say(const char *s)
{
    term_puts(s);
    term_putc('\n');
}

/* ---- storage ---- */

static void save(void)
{
    size_t n = (size_t)snprintf(ck.file, sizeof ck.file, "tz %d%s\n", ck.tz, ck.eu ? " eu" : "");
    for (int i = 0; i < ALERTS; i++)
        if (ck.a[i].used)
            n += (size_t)snprintf(ck.file + n, sizeof ck.file - n, "%lld %d %s\n",
                                  ck.a[i].due, ck.a[i].kind, ck.a[i].text);
    if (fs_save("/.alarms", ck.file, n) != PLAT_OK)
        say("clock: could not save");
}

void clock_load(void)
{
    memset(ck.a, 0, sizeof ck.a);
    ck.tz = ck.eu = 0;
    ck.loaded = 1;
    long n = fs_slurp("/.alarms", ck.file, sizeof ck.file - 1);
    if (n <= 0)
        return;
    ck.file[n] = '\0';
    int i = 0;
    for (char *line = ck.file, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        long long due;
        int kind, at = 0;
        if (sscanf(line, "tz %d", &kind) == 1) {
            ck.tz = kind;
            ck.eu = strstr(line, " eu") != NULL;
            look_ahead();
        } else if (i < ALERTS && sscanf(line, "%lld %d %n", &due, &kind, &at) >= 2 && kind >= 0 && kind <= EVENT) {
            ck.a[i].due = due;
            ck.a[i].kind = kind;
            ck.a[i].used = 1;
            snprintf(ck.a[i].text, TEXT, "%s", line + at);
            i++;
        }
    }
}

/* A new time: timers move with it, and before the date was known all that was counted from power-on. */
static void set_time(long long to)
{
    long long was = plat_time();
    plat_time_set(to);
    int moved = 0;
    for (int i = 0; i < ALERTS && to != was; i++)
        if (ck.a[i].used && (was < SET_FROM ? ck.a[i].due < SET_FROM : ck.a[i].kind == TIMER)) {
            ck.a[i].due += to - was;
            moved = 1;
        }
    if (moved)
        save();
}

static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";

void clock_stamp(char *out, size_t n)
{
    static const char days[] = "ThuFriSatSunMonTueWed"; /* 1970 began on a Thursday */
    long long t = plat_time();
    int y, m, d, s = (int)(t % DAY);
    out[0] = '\0';
    if (t < SET_FROM)
        return;
    date_of(t / DAY, &y, &m, &d);
    snprintf(out, n, "%.3s, %d %.3s %d %02d:%02d:%02d %c%02d00", days + t / DAY % 7 * 3, d, months + (m - 1) * 3, y,
             s / 3600, s / 60 % 60, s % 60, zone() < 0 ? '-' : '+', abs((int)zone()) / 3600);
}

long long clock_local(long long utc, char *day, size_t n)
{
    int y, m, d;
    long long t = utc + (ck.tz + summer(utc)) * 3600LL;
    date_of(t / DAY, &y, &m, &d);
    snprintf(day, n, "%d %.3s", d, months + (m - 1) * 3);
    return t;
}

static void set_utc(long long utc)
{
    ck.ahead = summer(utc);
    set_time(utc + zone());
}

void clock_sync(const char *s)
{
    int d, y, h, mi, sec;
    char mon[4];
    if (plat_time() >= SET_FROM || sscanf(s, "%*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &h, &mi, &sec) != 6)
        return;
    const char *m = strstr(months, mon);
    if (m) {
        ck.from = NETWORK;
        set_utc(days_from(y, (int)(m - months) / 3 + 1, d) * DAY + h * 3600 + mi * 60 + sec);
    }
}

/* ---- ringing ---- */

int alerts_tick(void)
{
    long long now = plat_time(), utc = ck.loaded && ck.from != HAND ? plat_net_time() : 0; /* a server's, once a day */
    int changed = 0;
    if (utc > 0)
        ck.from = NETWORK;
    else if (now >= SET_FROM && summer(now - zone()) != ck.ahead)
        utc = now - zone(); /* summer time begins or ends */
    if (utc > 0) {
        set_utc(utc);
        now = plat_time();
    }
    for (int i = 0; i < ALERTS; i++) {
        if (!ck.a[i].used || ck.a[i].due > now)
            continue;
        snprintf(ck.banner, sizeof ck.banner, " %s: %s - press a key", kinds[ck.a[i].kind], ck.a[i].text);
        if (ck.a[i].kind == DAILY)
            ck.a[i].due += ((now - ck.a[i].due) / DAY + 1) * DAY;
        else
            ck.a[i].used = 0;
        changed = 1;
    }
    if (changed) {
        save();
        ck.ringing = 1;
        plat_banner(ck.banner);
    }
    return ck.ringing;
}

void alerts_dismiss(void)
{
    ck.ringing = 0;
    plat_banner(NULL);
}

/* ---- commands ---- */

static void join(int argc, char **argv, int from, char *out, size_t n)
{
    size_t used = 0;
    out[0] = '\0';
    for (int i = from; i < argc && used < n; i++)
        used += (size_t)snprintf(out + used, n - used, "%s%s", i > from ? " " : "", argv[i]);
}

static void add(long long due, int kind, int argc, char **argv, int from)
{
    for (int i = 0; i < ALERTS; i++) {
        if (ck.a[i].used)
            continue;
        ck.a[i].due = due;
        ck.a[i].kind = kind;
        ck.a[i].used = 1;
        join(argc, argv, from, ck.a[i].text, TEXT);
        save();
        char line[80], when[24];
        int dated = due >= SET_FROM && kind != TIMER;
        if (dated)
            stamp(due, when, sizeof when);
        else
            span(due - plat_time(), when, sizeof when);
        snprintf(line, sizeof line, "%s %d set: %s%s", kinds[kind], i + 1, dated ? "" : "in ", when);
        say(line);
        return;
    }
    say("full: remove one with alarm rm N");
}

static void list(int only_timers)
{
    long long now = plat_time();
    int any = 0;
    for (int i = 0; i < ALERTS; i++) {
        if (!ck.a[i].used || (only_timers && ck.a[i].kind != TIMER))
            continue;
        char when[24], line[96];
        if (ck.a[i].kind == TIMER || ck.a[i].due < SET_FROM)
            span(ck.a[i].due - now, when, sizeof when);
        else
            stamp(ck.a[i].due, when, sizeof when);
        snprintf(line, sizeof line, "%2d %-5s %-16s %s", i + 1, kinds[ck.a[i].kind], when, ck.a[i].text);
        term_text(line);
        term_putc('\n');
        any = 1;
    }
    say(any ? "alarm rm N removes one" : "nothing set");
}

/* "90", "10m", "1h30m": seconds (a bare number is minutes), or -1 */
static long long duration(const char *s)
{
    long long total = 0;
    while (*s) {
        long long v = 0;
        if (*s < '0' || *s > '9')
            return -1;
        while (*s >= '0' && *s <= '9' && v < 1000000)
            v = v * 10 + *s++ - '0';
        if (*s == 'h')
            total += v * 3600, s++;
        else if (*s == 'm' || !*s)
            total += v * 60, s += *s != '\0';
        else if (*s == 's')
            total += v, s++;
        else
            return -1;
    }
    return total > 0 ? total : -1;
}

static int parse_time(const char *s, int *secs)
{
    int h, m, end = 0;
    if (sscanf(s, "%d:%d%n", &h, &m, &end) != 2 || s[end] || h < 0 || h > 23 || m < 0 || m > 59)
        return 0;
    *secs = h * 3600 + m * 60;
    return 1;
}

static int parse_date(const char *s, long long *days)
{
    int y, m, d, end = 0, y2, m2, d2;
    if (sscanf(s, "%d-%d-%d%n", &y, &m, &d, &end) != 3 || s[end] || y < 2002 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31)
        return 0;
    *days = days_from(y, m, d);
    date_of(*days, &y2, &m2, &d2);
    return d2 == d; /* no 31 February */
}

static void month_view(long long now)
{
    static const char *const names[] = { "January", "February", "March", "April", "May", "June", "July",
                                         "August", "September", "October", "November", "December" };
    int y, m, d;
    date_of(now / DAY, &y, &m, &d);
    long long first = days_from(y, m, 1);
    int length = (int)(days_from(y + (m == 12), m % 12 + 1, 1) - first);
    int column = (int)((first + 3) % 7); /* Monday first; day 0 was a Thursday */
    char line[48];
    snprintf(line, sizeof line, "%s %d\nMo  Tu  We  Th  Fr  Sa  Su", names[m - 1], y);
    say(line);
    for (int i = 0; i < column; i++)
        term_puts("    ");
    for (int day = 1; day <= length; day++) {
        snprintf(line, sizeof line, "%2d%s", day, day == d ? "* " : "  ");
        term_puts(line);
        if (++column % 7 == 0 || day == length)
            term_putc('\n');
    }
}

static void stopwatch(void)
{
    unsigned start = plat_millis();
    int laps = 0;
    say("space lap  q stop");
    term_flush();
    for (;;) {
        unsigned ms = plat_millis() - start;
        char line[48];
        snprintf(line, sizeof line, "\r%u:%02u.%u\x1b[K", ms / 60000, ms / 1000 % 60, ms / 100 % 10);
        term_puts(line);
        alerts_tick();
        if (!term_key_ready(100))
            continue;
        int k = plat_read_key();
        if (k == 'q' || k == 3 || k == 27 || k == KEY_EOF)
            break;
        alerts_dismiss();
        if (k == ' ') {
            snprintf(line, sizeof line, "  lap %d\n", ++laps);
            term_puts(line);
        }
    }
    term_putc('\n');
}

static void date_cmd(int argc, char **argv)
{
    long long now = plat_time(), days = now / DAY;
    int secs = (int)(now % DAY), bad = 0;
    if (argc == 2 && !strcmp(argv[1], "sync")) {
        plat_time_set(0); /* forget the old one, so the server's counts */
        if (!web_time()) {
            plat_time_set(now);
            say("date: no answer from the network");
        }
        argc = 1;
        now = plat_time();
    }
    for (int i = 1; i < argc; i++)
        if (!parse_date(argv[i], &days) && !parse_time(argv[i], &secs))
            bad = 1;
    if (bad) {
        say("date: use date 2026-12-31 18:30");
        return;
    }
    if (argc > 1) {
        set_time(days * DAY + secs);
        ck.from = HAND;
        look_ahead();
    }
    now = plat_time();
    if (now < SET_FROM) {
        say("date not set: date 2026-12-31 18:30");
        return;
    }
    char when[24];
    stamp(now, when, sizeof when);
    say(when);
}

/* For words.c: the only timer and the only alarm (0: none or several), and the light. */
void clock_numbers(int *timer, int *alarm, int *light)
{
    int timers = 0, alarms = 0;
    *timer = *alarm = 0;
    for (int i = 0; i < ALERTS; i++)
        if (ck.a[i].used && ck.a[i].kind == TIMER)
            *timer = i + 1, timers++;
        else if (ck.a[i].used && ck.a[i].kind != EVENT)
            *alarm = i + 1, alarms++;
    if (timers != 1)
        *timer = 0;
    if (alarms != 1)
        *alarm = 0;
    *light = ck.light ? ck.light : 100;
}

void clock_cmd(int argc, char **argv)
{
    const char *cmd = argv[0];
    long long now = plat_time();
    if (!strcmp(cmd, "date")) {
        date_cmd(argc, argv);
    } else if (!strcmp(cmd, "tz")) {
        int h = 0, end = 0, eu = argc == 3 && !strcmp(argv[2], "eu");
        if (argc == 2 + eu && sscanf(argv[1], "%d%n", &h, &end) == 1 && !argv[1][end] && h >= -12 && h <= 14) {
            long long utc = now - zone();
            ck.tz = h;
            ck.eu = eu;
            if (ck.from == NETWORK)
                set_utc(utc);
            else
                look_ahead();
            save();
        }
        char line[48];
        snprintf(line, sizeof line, "UTC%+d%s", ck.tz, ck.eu ? ", one more in summer (Europe)" : "");
        say(line);
    } else if (!strcmp(cmd, "brightness")) {
        int p = 0;
        if (argc != 2 || sscanf(argv[1], "%d", &p) != 1 || p < 5 || p > 100)
            say("brightness: a number from 5 to 100");
        else if (plat_brightness(p) != PLAT_OK)
            say("brightness: needs the Pico");
        else
            ck.light = p;
    } else if (!strcmp(cmd, "stopwatch")) {
        stopwatch();
    } else if (argc == 3 && !strcmp(argv[1], "rm")) {
        int n = 0;
        if (sscanf(argv[2], "%d", &n) != 1 || n < 1 || n > ALERTS || !ck.a[n - 1].used) {
            say("no such number");
        } else {
            ck.a[n - 1].used = 0;
            save();
        }
    } else if (!strcmp(cmd, "timer")) {
        long long s = argc > 1 ? duration(argv[1]) : -1;
        if (argc == 1)
            list(1);
        else if (s < 0)
            say("timer: use timer 10m, 30s or 1h30m; remove: alarm rm N");
        else
            add(now + s, TIMER, argc, argv, 2);
    } else if (!strcmp(cmd, "alarm")) {
        int secs, daily = argc > 2 && !strcmp(argv[2], "daily");
        if (argc == 1)
            list(0);
        else if (!parse_time(argv[1], &secs))
            say("alarm: use alarm 07:30 wake up; remove: alarm rm N");
        else if (now < SET_FROM)
            say("alarm: set the date first (date)");
        else
            add(now / DAY * DAY + secs + (secs <= now % DAY ? DAY : 0), daily ? DAILY : ALARM, argc, argv, 2 + daily);
    } else { /* cal */
        long long days;
        int secs;
        if (argc > 4 && !strcmp(argv[1], "add") && parse_date(argv[2], &days) && parse_time(argv[3], &secs)) {
            add(days * DAY + secs, EVENT, argc, argv, 4);
        } else if (argc != 1) {
            say("cal: use cal add 2026-12-31 20:00 dinner");
        } else {
            if (now >= SET_FROM)
                month_view(now);
            list(0);
        }
    }
}
