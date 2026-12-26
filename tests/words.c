/* "sentence => line ; line || other right answer" from stdin against words_plan(); "-": nothing may run. words [-v] */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "nl.h"
#include "words.h"

static int cmp(const void *a, const void *b) { return strcasecmp(a, b); }
#include <stdlib.h>

static int split(char *s, char out[][PLAN_LINE]) /* the lines, in any order (a player goes last, see shell.c) */
{
    int n = 0;
    while (s && n < PLAN_MOST) {
        char *end = strstr(s, " ; ");
        if (end)
            *end = '\0';
        snprintf(out[n++], PLAN_LINE, "%s", s);
        s = end ? end + 3 : NULL;
    }
    qsort(out, (size_t)n, PLAN_LINE, cmp);
    return n;
}

int main(int argc, char **argv)
{
    char in[700];
    int all = 0, right = 0, quiet = 0, loud = 0, asked = 0, show = argc < 2 || strcmp(argv[1], "-q");
    int need = argc > 2 ? atoi(argv[2]) : 0;
    while (fgets(in, sizeof in, stdin)) {
        in[strcspn(in, "\n")] = '\0';
        char *want = strstr(in, " => ");
        if (!want || *in == '#')
            continue;
        *want = '\0';
        want += 4;
        struct words_about a = { "fnotes\0ftodo.txt\0frecipe.txt\0freport.txt\0fbudget.csv\0fgame.bas\0dphotos\0dtrips\0dwork\0",
                                 1798279200LL, 1, 2, 50, "report.txt", "", "", "", "music queen", "" };
        struct plan p;
        char got[1000] = "", mine[PLAN_MOST][PLAN_LINE], theirs[PLAN_MOST][PLAN_LINE], wanted[700];
        words_plan(in, &a, &p);
        for (int i = 0; i < p.n; i++)
            snprintf(got + strlen(got), sizeof got - strlen(got), "%s%s", i ? " ; " : "", p.step[i].line);
        int low = p.n && p.step[0].sure < 45, ok = 0;
        snprintf(wanted, sizeof wanted, "%s", want);
        if (!strcmp(want, "-")) {
            quiet += ok = !p.n;
            asked += p.n && low;
            loud += p.n && !low;
        } else {
            char copy[1000];
            snprintf(copy, sizeof copy, "%s", got);
            memset(mine, 0, sizeof mine);
            int n = split(copy, mine);
            for (char *w = want; w && !ok;) {
                char *next = strstr(w, " || ");
                if (next)
                    *next = '\0';
                memset(theirs, 0, sizeof theirs);
                int m = split(w, theirs);
                ok = p.n && n == m;
                for (int i = 0; i < n && ok; i++)
                    ok = !strcasecmp(mine[i], theirs[i]);
                w = next ? next + 4 : NULL;
            }
            all++;
            right += ok;
        }
        if (!ok && show)
            printf("%-60s want %-36s got %s (%d%%)\n", in, wanted, *got ? got : "-", p.n ? p.step[0].sure : 0);
    }
    printf("orders: %d of %d right (%d%%); not orders: %d quiet, %d asked first, %d ran\n", right, all, all ? right * 100 / all : 0, quiet, asked, loud);
    return all && right * 100 < all * need;
}
