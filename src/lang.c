/* A small language for `run FILE`, and `calc` (its expressions). No recursion
 * over the program: blocks use a stack of line numbers, so the Pico's 4 KB
 * stack is safe. Everything is static.
 *
 *   # comment
 *   x = 2 * (3 + 4)
 *   input name
 *   print "hi ", name
 *   while x > 0 ... end        if x == 1 ... else ... end
 *   func hello ... end         hello
 *   run "date"   sleep 0.5   clear   stop
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"

#define SOURCE 8192
#define LINES 400
#define VARS 32
#define NAME 16
#define STR 80
#define VALUES 16
#define BLOCKS 16
#define NEST 8 /* brackets inside brackets */

typedef struct {
    double n;
    int str;
    char s[STR];
} value;

enum { LOOP, IF, CALL };

static struct {
    char source[SOURCE + 1];
    unsigned short line[LINES];
    int lines;
    struct {
        char name[NAME];
        value v;
    } var[VARS];
    int vars;
    value stack[VALUES];
    int sp, nest;
    value spare, result;            /* overflow sink; what the running statement computed */
    char out[STR + 2];
    char calc[OS_LINE_MAX];
    struct {
        int kind, line;
    } block[BLOCKS];
    int blocks, running;
    const char *at; /* what is being read */
    const char *err;
} lg;

size_t lang_ram(void)
{
    return sizeof lg;
}

/* ---- expressions: each level pushes one value on lg.stack ---- */

static void expr(void);

static void fault(const char *why)
{
    if (!lg.err)
        lg.err = why;
}

static void space(void)
{
    while (*lg.at == ' ' || *lg.at == '\t' || *lg.at == '\r')
        lg.at++;
}

static int letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int digit(char c)
{
    return c >= '0' && c <= '9';
}

/* Takes op if it is next; a word must not run into more letters. */
static int take(const char *op)
{
    space();
    size_t n = strlen(op);
    if (strncmp(lg.at, op, n) || (letter(*op) && (letter(lg.at[n]) || digit(lg.at[n]))))
        return 0;
    lg.at += n;
    return 1;
}

static int word(char *out)
{
    space();
    size_t n = 0;
    if (!letter(*lg.at))
        return 0;
    while (letter(*lg.at) || digit(*lg.at)) {
        if (n + 1 < NAME)
            out[n++] = *lg.at;
        lg.at++;
    }
    out[n] = '\0';
    return 1;
}

static value *push(void)
{
    if (lg.sp >= VALUES) {
        fault("expression too long");
        return &lg.spare;
    }
    value *v = &lg.stack[lg.sp++];
    v->n = 0;
    v->str = 0;
    v->s[0] = '\0';
    return v;
}

static value *top(void)
{
    return &lg.stack[lg.sp > 0 ? lg.sp - 1 : 0];
}

static double number(const value *v)
{
    return v->str ? strtod(v->s, NULL) : v->n;
}

static void text_of(const value *v, char *out, size_t n)
{
    if (v->str)
        snprintf(out, n, "%s", v->s);
    else {
        snprintf(out, n, "%.10g", v->n);
        if (strchr(out, '.') && !strchr(out, 'e')) { /* the Pico's printf leaves the zeros: 12.00000000 */
            size_t len = strlen(out);
            while (out[len - 1] == '0')
                len--;
            out[len - (out[len - 1] == '.')] = '\0';
        }
    }
}

static value *find(const char *name, int make)
{
    for (int i = 0; i < lg.vars; i++)
        if (!strcmp(lg.var[i].name, name))
            return &lg.var[i].v;
    if (!make)
        return NULL;
    if (lg.vars >= VARS) {
        fault("too many variables");
        return NULL;
    }
    snprintf(lg.var[lg.vars].name, NAME, "%s", name);
    memset(&lg.var[lg.vars].v, 0, sizeof(value));
    return &lg.var[lg.vars++].v;
}

static void call_function(const char *name)
{
    if (!take("(")) {
        fault("needs (");
        push();
        return;
    }
    if (!strcmp(name, "time")) {
        push()->n = (double)plat_time();
    } else {
        expr();
        value *v = top();
        double x = number(v), r = 0;
        if (!strcmp(name, "sqrt"))
            r = sqrt(x);
        else if (!strcmp(name, "abs"))
            r = fabs(x);
        else if (!strcmp(name, "int"))
            r = trunc(x);
        else if (!strcmp(name, "len"))
            r = v->str ? (double)strlen(v->s) : 0;
        else if (!strcmp(name, "rnd")) {
            unsigned bits = 0;
            plat_random(&bits, sizeof bits);
            r = x >= 1 ? (double)(bits % (unsigned)x) + 1 : 0; /* 1..x */
        } else
            fault("unknown function");
        v->str = 0;
        v->n = r;
    }
    if (!take(")"))
        fault("needs )");
}

static void primary(void)
{
    space();
    if (++lg.nest > NEST) {
        fault("too many brackets");
        push();
    } else if (take("(")) {
        expr();
        if (!take(")"))
            fault("needs )");
    } else if (take("-")) {
        primary();
        value *v = top();
        v->n = -number(v);
        v->str = 0;
    } else if (take("not")) {
        primary();
        value *v = top();
        v->n = !number(v);
        v->str = 0;
    } else if (*lg.at == '"') {
        value *v = push();
        v->str = 1;
        size_t n = 0;
        for (lg.at++; *lg.at && *lg.at != '"' && *lg.at != '\n'; lg.at++)
            if (n + 1 < STR)
                v->s[n++] = *lg.at;
        v->s[n] = '\0';
        if (*lg.at == '"')
            lg.at++;
        else
            fault("missing quote");
    } else if (digit(*lg.at) || *lg.at == '.') {
        char *end;
        double x = strtod(lg.at, &end);
        if (end == lg.at)
            fault("bad number");
        lg.at = end > lg.at ? end : lg.at + 1;
        push()->n = x;
    } else {
        char name[NAME];
        if (!word(name)) {
            fault("needs a value");
            push();
        } else {
            space();
            if (*lg.at == '(') {
                call_function(name);
            } else {
                value *from = find(name, 0), *v = push();
                if (from)
                    *v = *from;
                else
                    fault("unknown name");
            }
        }
    }
    lg.nest--;
}

/* Binary operators, weakest first. */
enum { OR, AND, EQ, NE, LE, GE, LT, GT, ADD, SUB, MUL, DIV, MOD, POW };
static const struct {
    const char *op;
    int id, level;
} ops[] = {
    { "or", OR, 1 }, { "and", AND, 2 }, { "==", EQ, 3 }, { "!=", NE, 3 }, { "<=", LE, 3 }, { ">=", GE, 3 },
    { "<", LT, 3 }, { ">", GT, 3 }, { "+", ADD, 4 }, { "-", SUB, 4 }, { "*", MUL, 5 }, { "/", DIV, 5 },
    { "%", MOD, 5 }, { "^", POW, 6 },
};

static void apply(int op)
{
    if (lg.sp < 2)
        return;
    value *b = &lg.stack[--lg.sp], *a = top();
    int strings = a->str || b->str;
    if (op == ADD && strings) {
        static char left[STR], right[STR];
        text_of(a, left, sizeof left);
        text_of(b, right, sizeof right);
        if (strlen(left) + strlen(right) >= STR)
            fault("text too long");
        snprintf(a->s, STR, "%.79s", left);
        snprintf(a->s + strlen(a->s), STR - strlen(a->s), "%s", right);
        a->str = 1;
        return;
    }
    double x = number(a), y = number(b), r = 0;
    int order = a->str && b->str ? strcmp(a->s, b->s) : (x > y) - (x < y);
    if ((op == DIV || op == MOD) && y == 0)
        fault("division by zero");
    switch (op) {
    case OR: r = x || y; break;
    case AND: r = x && y; break;
    case EQ: r = order == 0; break;
    case NE: r = order != 0; break;
    case LE: r = order <= 0; break;
    case GE: r = order >= 0; break;
    case LT: r = order < 0; break;
    case GT: r = order > 0; break;
    case ADD: r = x + y; break;
    case SUB: r = x - y; break;
    case MUL: r = x * y; break;
    case DIV: r = y ? x / y : 0; break;
    case MOD: r = y ? fmod(x, y) : 0; break;
    case POW: r = pow(x, y); break;
    }
    a->n = r;
    a->str = 0;
}

/* Precedence climbing with an explicit operator stack: one C frame for all levels. */
static void expr(void)
{
    unsigned char held[8];
    int n = 0;
    primary();
    while (!lg.err) {
        space();
        size_t i = 0;
        while (i < sizeof ops / sizeof ops[0] && !take(ops[i].op))
            i++;
        if (i == sizeof ops / sizeof ops[0])
            break;
        while (n && ops[held[n - 1]].level >= ops[i].level)
            apply(ops[held[--n]].id);
        held[n++] = (unsigned char)i; /* levels only rise in here: at most 6 */
        primary();
    }
    while (n)
        apply(ops[held[--n]].id);
}

static void evaluate(value *out)
{
    lg.sp = lg.nest = 0;
    expr();
    *out = lg.stack[0];
}

/* ---- calc ---- */

int lang_running(void) { return lg.running; }

void calc_cmd(int argc, char **argv)
{
    char *line = lg.calc;
    size_t used = 0;
    line[0] = '\0';
    for (int i = 1; i < argc && used < sizeof lg.calc; i++)
        used += (size_t)snprintf(line + used, sizeof lg.calc - used, "%s ", argv[i]);
    if (lg.running) {
        term_puts("calc: not from a program\n");
        return;
    }
    if (argc < 2) {
        term_puts("calc: type a sum, like calc 2*(3+4)\n");
        return;
    }
    lg.vars = 0;
    lg.err = NULL;
    lg.at = line;
    evaluate(&lg.result);
    space();
    if (!lg.err && *lg.at)
        fault("did not understand the end");
    char *text = lg.out;
    text_of(&lg.result, text, sizeof lg.out);
    term_puts(lg.err ? "calc: " : "");
    term_text(lg.err ? lg.err : text);
    term_putc('\n');
}

/* ---- statements ---- */

static const char *start_of(int i)
{
    return lg.source + lg.line[i];
}

static int begins(int i, const char *w)
{
    lg.at = start_of(i);
    return take(w);
}

/* From a block's first line: the line of its `end`, or of its `else` when asked. -1 if none. */
static int closing(int from, int stop_at_else)
{
    int depth = 0;
    for (int i = from + 1; i < lg.lines; i++) {
        if (begins(i, "if") || begins(i, "while") || begins(i, "func"))
            depth++;
        else if (depth == 0 && stop_at_else && begins(i, "else"))
            return i;
        else if (begins(i, "end") && depth-- == 0)
            return i;
    }
    return -1;
}

static int open_block(int kind, int line)
{
    if (lg.blocks >= BLOCKS) {
        fault("blocks nested too deep");
        return 0;
    }
    lg.block[lg.blocks].kind = kind;
    lg.block[lg.blocks++].line = line;
    return 1;
}

static int function_line(const char *name)
{
    for (int i = 0; i < lg.lines; i++) {
        char w[NAME];
        if (begins(i, "func") && word(w) && !strcmp(w, name))
            return i;
    }
    return -1;
}

static int stopped(void)
{
    alerts_tick();
    return plat_poll_byte() == 3;
}

/* Runs line i; returns the next one (lg.lines ends the program). */
static int step(int i)
{
    value *const v = &lg.result; /* one at a time: statements never nest */
    char *const out = lg.out;
    char name[NAME];

    lg.at = start_of(i);
    space();
    if (!*lg.at || *lg.at == '\n' || *lg.at == '#')
        return i + 1;
    if (take("print")) {
        do {
            space();
            if (!*lg.at || *lg.at == '\n')
                break;
            evaluate(v);
            if (lg.err)
                break;
            text_of(v, out, sizeof lg.out);
            term_text(out);
        } while (!lg.err && take(","));
        if (!lg.err)
            term_putc('\n');
        term_flush();
    } else if (take("if") || take("while")) {
        int loop = start_of(i)[strspn(start_of(i), " \t")] == 'w';
        evaluate(v);
        if (lg.err)
            return i + 1;
        if (number(v) != 0 || (v->str && v->s[0])) {
            open_block(loop ? LOOP : IF, i);
        } else {
            int to = closing(i, !loop);
            if (to < 0)
                fault("missing end");
            else if (begins(to, "else"))
                open_block(IF, i);
            return to < 0 ? i + 1 : to + 1;
        }
    } else if (take("else")) { /* reached by running the true side: skip to end */
        int to = closing(i, 0);
        if (to < 0 || !lg.blocks || lg.block[lg.blocks - 1].kind != IF)
            fault("else without if");
        else
            lg.blocks--;
        return to < 0 ? i + 1 : to + 1;
    } else if (take("end")) {
        if (!lg.blocks) {
            fault("end without a block");
        } else {
            int kind = lg.block[--lg.blocks].kind, line = lg.block[lg.blocks].line;
            if (kind == LOOP)
                return line;
            if (kind == CALL)
                return line + 1;
        }
    } else if (take("func")) { /* only runs when called */
        int to = closing(i, 0);
        if (to < 0)
            fault("missing end");
        return to < 0 ? i + 1 : to + 1;
    } else if (take("stop")) {
        return lg.lines;
    } else if (take("clear")) {
        term_puts("\x1b[H\x1b[2J");
    } else if (take("sleep")) {
        evaluate(v);
        term_flush();
        for (double left = number(v); left > 0; left -= 0.1) {
            plat_sleep(left < 0.1 ? (unsigned)(left * 1000) : 100);
            if (stopped())
                return lg.lines;
        }
    } else if (take("input")) {
        if (!word(name)) {
            fault("input needs a name");
            return i + 1;
        }
        int n = term_line("", out, STR, 0);
        if (n < 0)
            return lg.lines;
        value *to = find(name, 1);
        if (to) {
            char *end;
            double x = strtod(out, &end);
            to->str = !n || *end;
            to->n = to->str ? 0 : x;
            snprintf(to->s, STR, "%.79s", out);
        }
    } else if (take("run")) {
        evaluate(v);
        if (!lg.err) {
            text_of(v, out, sizeof lg.out);
            shell_exec(out);
        }
    } else {
        if (!word(name)) {
            fault("did not understand");
            return i + 1;
        }
        space();
        if (*lg.at == '=' && lg.at[1] != '=') {
            lg.at++;
            evaluate(v);
            value *to = lg.err ? NULL : find(name, 1);
            if (to)
                *to = *v;
        } else {
            int f = function_line(name);
            if (f < 0)
                fault("unknown command or function");
            else
                open_block(CALL, i);
            return f < 0 ? i + 1 : f + 1;
        }
    }
    space();
    if (*lg.at && *lg.at != '\n' && *lg.at != '#')
        fault("did not understand the end of the line");
    return i + 1;
}

void run_cmd(const char *path, const char *shown_name)
{
    if (lg.running) {
        term_puts("run: a program cannot run another\n");
        return;
    }
    long n = fs_slurp(path, lg.source, sizeof lg.source);
    if (n < 0 || n >= SOURCE) {
        term_puts("run: ");
        term_text(shown_name);
        term_puts(n < 0 ? ": " : ": larger than 8 KB");
        if (n < 0)
            term_puts(fs_error((int)n));
        term_putc('\n');
        return;
    }
    lg.source[n] = '\0';
    lg.lines = 0;
    for (long at = 0; at < n; lg.lines++) {
        if (lg.lines == LINES) {
            term_puts("run: more than 400 lines\n");
            return;
        }
        lg.line[lg.lines] = (unsigned short)at;
        const char *nl = strchr(lg.source + at, '\n');
        at = nl ? nl - lg.source + 1 : n;
    }
    lg.vars = lg.blocks = 0;
    lg.err = NULL;
    lg.running = 1;
    unsigned steps = 0;
    int i = 0, was = 0;
    while (i < lg.lines && !lg.err) {
        was = i;
        i = step(i);
        if (++steps % 64 == 0 && stopped()) {
            term_puts("stopped\n");
            break;
        }
    }
    lg.running = 0;
    if (lg.err) {
        char line[96];
        snprintf(line, sizeof line, "run: line %d: %s\n", was + 1, lg.err);
        term_puts(line);
    }
}
