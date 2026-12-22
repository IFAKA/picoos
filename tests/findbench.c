/* Speed and answers of src/find.c over 512 KB of made-up files in memory. `findbench` prints CPU microseconds for all
 * the searches (best of 30); `findbench out` prints what they answer, to compare before and after a change. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "os.h"
#include "plat.h"

#define FILES 20
#define SIZE 26000
static char data[FILES][SIZE];
static size_t at[FILES];
static int show;

void term_puts(const char *s) { if (show) fputs(s, stdout); }
void term_text(const char *s) { term_puts(s); }
void term_putc(char c) { if (show) putchar(c); }

int plat_list(const char *path, plat_list_fn fn, void *ctx)
{
    (void)path;
    for (int i = 0; i < FILES; i++) {
        char name[8];
        plat_info info = { PLAT_FILE, SIZE };
        snprintf(name, sizeof name, "f%02d", i);
        fn(name, &info, ctx);
    }
    return PLAT_OK;
}

int plat_open(const char *path, int mode)
{
    (void)mode;
    int i = (path[2] - '0') * 10 + path[3] - '0';
    at[i] = 0;
    return i;
}

long plat_read(int h, void *buf, size_t n)
{
    size_t left = SIZE - at[h];
    if (n > left)
        n = left;
    memcpy(buf, data[h] + at[h], n);
    at[h] += n;
    return (long)n;
}

int plat_close(int h) { (void)h; return PLAT_OK; }

int main(int argc, char **argv)
{
    static const char *const words[] = { "milk", "rent", "note", "call", "buy", "screen", "Wires", "flight", "hotel",
        "car", "soup", "board", "flash", "coffee", "friday", "march", "the", "a", "to", "and", "meting", "milestone" };
    unsigned seed = 1;
    for (int i = 0; i < FILES; i++)
        for (size_t n = 0, col = 0; n < SIZE; col++) {
            seed = seed * 1103515245u + 12345u;
            const char *w = words[(seed >> 16) % (sizeof words / sizeof *words)];
            for (; *w && n < SIZE; w++)
                data[i][n++] = *w;
            if (n < SIZE)
                data[i][n++] = col % 8 == 7 ? '\n' : ' ';
        }
    memcpy(data[7] + 9000, "\ncall the dentist on friday\n", 28);
    memcpy(data[12] + 500, "\nthe meeting with the landlord\n", 31);
    static char *queries[][5] = {
        { "find", "dentist" }, { "find", "dentsit" }, { "find", "coffee" }, { "find", "cofee" },
        { "find", "meeting", "landlord" }, { "find", "car", "insurance", "june" }, { "find", "zzqxv" },
        { "find", "milk", "rent", "friday" }, { "find", "f07" }, { "find", "met" },
    };
    show = argc > 1;
    double best = 1e18;
    for (int round = 0; round < (show ? 1 : 30); round++) {
        clock_t a = clock();
        for (size_t q = 0; q < sizeof queries / sizeof *queries; q++) {
            int n = 0;
            while (n < 5 && queries[q][n])
                n++;
            find_cmd(n, queries[q]);
        }
        double us = (double)(clock() - a) * 1e6 / CLOCKS_PER_SEC;
        if (us < best)
            best = us;
    }
    if (!show)
        printf("%.0f\n", best);
    return 0;
}
