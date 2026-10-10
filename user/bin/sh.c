/* msh, the Monis shell.
 *
 * Interactive line editing (cursor keys, Home/End, Ctrl+A/E/K/U/W/L), history,
 * tab completion of commands and paths, pipelines (|), redirections (< > >> 2>
 * 2>> 2>&1), sequences (;), conditionals (&& ||), background jobs (&), quoting
 * ('...' "..." \x), $? and $$, comments (#), and scripts (sh file, sh -c cmd). */
#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <monis/utf8.h>
#include <ctype.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <monis.h>

#define LINE_LEN   512
#define MAX_TOKENS 128
#define MAX_CMDS   16
#define MAX_ARGS   32
#define HIST_MAX   64
#define HOME       "/home"

static int last_status;
static bool interactive;
static char *history[HIST_MAX];
static int hist_count;

/* ------------------------------------------------------------------ */
/* line editor                                                          */
/* ------------------------------------------------------------------ */

struct editor {
    char buf[LINE_LEN];
    int len, pos, oldpos, maxrows, plen, cols;
    const char *prompt;
};

static void out(const char *s)
{
    fputs(s, stdout);
}

static int visible_len(const char *s)
{
    int n = 0;
    while (*s) {
        if (*s == 0x1B) {
            s++;
            if (*s == '[') {
                s++;
                while (*s && !(*s >= 0x40 && *s <= 0x7E))
                    s++;
                if (*s)
                    s++;
            }
            continue;
        }
        n++;
        s++;
        while (((unsigned char)*s & 0xC0) == 0x80)     /* UTF-8 continuation bytes take no column */
            s++;
    }
    return n;
}

/* Redraws prompt + buffer; handles lines that wrap across several rows. */
static void refresh(struct editor *e)
{
    char seq[32];
    int cols = e->cols, plen = e->plen;
    int clen = utf8_count(e->buf, e->len), cpos = utf8_count(e->buf, e->pos);   /* columns (WP-290) */
    int rows = (plen + clen + cols - 1) / cols;
    int rpos = (plen + e->oldpos + cols) / cols;
    int old_rows = e->maxrows;
    if (rows > e->maxrows)
        e->maxrows = rows;

    if (old_rows - rpos > 0) {
        snprintf(seq, sizeof seq, "\x1b[%dB", old_rows - rpos);
        out(seq);
    }
    for (int j = 0; j < old_rows - 1; j++)
        out("\r\x1b[0K\x1b[1A");
    out("\r\x1b[0K");
    out(e->prompt);
    fwrite(e->buf, 1, (size_t)e->len, stdout);

    if (cpos && e->pos == e->len && (cpos + plen) % cols == 0) {
        out("\n");
        rows++;
        if (rows > e->maxrows)
            e->maxrows = rows;
    }
    int rpos2 = (plen + cpos + cols) / cols;
    if (rows - rpos2 > 0) {
        snprintf(seq, sizeof seq, "\x1b[%dA", rows - rpos2);
        out(seq);
    }
    int col = (plen + cpos) % cols;
    if (col) {
        snprintf(seq, sizeof seq, "\r\x1b[%dC", col);
        out(seq);
    } else {
        out("\r");
    }
    e->oldpos = cpos;                            /* a column, not a byte offset */
    fflush(stdout);
}

/* length in bytes of the character at the cursor */
static int next_len(struct editor *e)
{
    uint32_t cp;
    if (e->pos >= e->len)
        return 0;
    return utf8_next(e->buf + e->pos, e->len - e->pos, &cp);
}

static void insert_text(struct editor *e, const char *s, int n)
{
    if (e->len + n >= LINE_LEN - 1)
        return;
    memmove(e->buf + e->pos + n, e->buf + e->pos, (size_t)(e->len - e->pos));
    memcpy(e->buf + e->pos, s, (size_t)n);
    e->pos += n;
    e->len += n;
    e->buf[e->len] = 0;
}

static void delete_range(struct editor *e, int from, int to)
{
    if (from < 0)
        from = 0;
    if (to > e->len)
        to = e->len;
    if (from >= to)
        return;
    memmove(e->buf + from, e->buf + to, (size_t)(e->len - to));
    e->len -= to - from;
    e->buf[e->len] = 0;
    if (e->pos > to)
        e->pos -= to - from;
    else if (e->pos > from)
        e->pos = from;
}

static const char *builtins[] = { "cd", "pwd", "exit", "help", "history", "source", NULL };

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Tab completion: commands for the first word, paths everywhere else. */
static void complete(struct editor *e)
{
    int start = e->pos;
    while (start > 0 && !strchr(" \t|;&<>", e->buf[start - 1]))
        start--;
    int k = start - 1;
    while (k >= 0 && (e->buf[k] == ' ' || e->buf[k] == '\t'))
        k--;
    bool first_word = k < 0 || strchr("|;&", e->buf[k]);

    char word[LINE_LEN];
    int wlen = e->pos - start;
    memcpy(word, e->buf + start, (size_t)wlen);
    word[wlen] = 0;

    char dir[LINE_LEN], prefix[LINE_LEN];
    char *slash = strrchr(word, '/');
    bool commands = first_word && !slash;
    if (slash) {
        size_t dl = (size_t)(slash - word) + 1;
        memcpy(dir, word, dl);
        dir[dl] = 0;
        strcpy(prefix, slash + 1);
    } else {
        strcpy(dir, commands ? "/bin/" : "");
        strcpy(prefix, word);
    }

    static char *matches[256];
    static bool is_dir[256];
    int n = 0;
    size_t plen = strlen(prefix);
    if (commands)
        for (int i = 0; builtins[i] && n < 256; i++)
            if (!strncmp(builtins[i], prefix, plen)) {
                is_dir[n] = false;
                matches[n++] = strdup(builtins[i]);
            }
    DIR *d = opendir(dir[0] ? dir : ".");
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) && n < 256) {
            if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
                continue;
            if (ent->d_name[0] == '.' && prefix[0] != '.')
                continue;
            if (strncmp(ent->d_name, prefix, plen))
                continue;
            bool dup = false;
            for (int i = 0; i < n; i++)
                if (!strcmp(matches[i], ent->d_name))
                    dup = true;
            if (dup)
                continue;
            is_dir[n] = ent->d_type == DT_DIR;
            matches[n++] = strdup(ent->d_name);
        }
        closedir(d);
    }
    if (n == 0) {
        out("\a");
        return;
    }

    /* longest common prefix of all matches */
    size_t common = strlen(matches[0]);
    for (int i = 1; i < n; i++) {
        size_t j = 0;
        while (j < common && matches[i][j] == matches[0][j])
            j++;
        common = j;
    }
    if (common > plen) {
        insert_text(e, matches[0] + plen, (int)(common - plen));
        if (n == 1)
            insert_text(e, is_dir[0] ? "/" : " ", 1);
        refresh(e);
    } else if (n == 1) {
        insert_text(e, is_dir[0] ? "/" : " ", 1);
        refresh(e);
    } else {
        qsort(matches, (size_t)n, sizeof matches[0], cmp_str);
        size_t width = 0;
        for (int i = 0; i < n; i++)
            if (strlen(matches[i]) > width)
                width = strlen(matches[i]);
        width += 2;
        int per_row = (int)(e->cols / width);
        if (per_row < 1)
            per_row = 1;
        int saved = e->pos;
        e->pos = e->len;
        refresh(e);
        out("\n");
        for (int i = 0; i < n; i++) {
            printf("%-*s", (int)width, matches[i]);
            if ((i + 1) % per_row == 0 || i == n - 1)
                out("\n");
        }
        e->pos = saved;
        e->maxrows = 0;
        e->oldpos = 0;
        refresh(e);
    }
    for (int i = 0; i < n; i++)
        free(matches[i]);
}

static void history_add(const char *line)
{
    if (hist_count && !strcmp(history[hist_count - 1], line))
        return;
    if (hist_count == HIST_MAX) {
        free(history[0]);
        memmove(history, history + 1, sizeof history[0] * (HIST_MAX - 1));
        hist_count--;
    }
    history[hist_count++] = strdup(line);
}

static char *read_line(const char *prompt)
{
    static struct editor e;
    static char stash[LINE_LEN];
    int rows;

    memset(&e, 0, sizeof e);
    e.prompt = prompt;
    e.plen = visible_len(prompt);
    tty_winsize(&rows, &e.cols);
    if (e.cols < 20)
        e.cols = 80;
    int hidx = hist_count;
    int u8_pending = 0;

    int saved_mode = tty_getmode();
    tty_setmode(0);                                   /* raw, no echo, no signals */
    out(prompt);
    fflush(stdout);

    for (;;) {
        char c;
        ssize_t r = read(0, &c, 1);
        if (r <= 0) {
            tty_setmode(saved_mode);
            return NULL;
        }
        switch (c) {
        case '\r':
        case '\n':
            e.pos = e.len;
            refresh(&e);
            out("\n");
            fflush(stdout);
            tty_setmode(saved_mode);
            return e.buf;
        case 3:                                       /* Ctrl+C */
            e.pos = e.len;
            refresh(&e);
            out("^C\n");
            fflush(stdout);
            tty_setmode(saved_mode);
            e.len = 0;
            e.buf[0] = 0;
            last_status = 130;
            return e.buf;
        case 4:                                       /* Ctrl+D */
            if (e.len == 0) {
                tty_setmode(saved_mode);
                out("\n");
                return NULL;
            }
            delete_range(&e, e.pos, e.pos + next_len(&e));
            break;
        case 8:
        case 127:
            delete_range(&e, utf8_prev(e.buf, e.pos), e.pos);
            break;
        case 1: e.pos = 0; break;                     /* Ctrl+A */
        case 5: e.pos = e.len; break;                 /* Ctrl+E */
        case 2: if (e.pos) e.pos = utf8_prev(e.buf, e.pos); break;            /* Ctrl+B */
        case 6: if (e.pos < e.len) e.pos += next_len(&e); break;              /* Ctrl+F */
        case 11: delete_range(&e, e.pos, e.len); break;  /* Ctrl+K */
        case 21: delete_range(&e, 0, e.pos); break;      /* Ctrl+U */
        case 23: {                                    /* Ctrl+W */
            int p = e.pos;
            while (p > 0 && e.buf[p - 1] == ' ')
                p--;
            while (p > 0 && e.buf[p - 1] != ' ')
                p--;
            delete_range(&e, p, e.pos);
            break;
        }
        case 12:                                      /* Ctrl+L */
            out("\x1b[2J\x1b[H");
            e.maxrows = 0;
            e.oldpos = 0;
            break;
        case '\t':
            complete(&e);
            continue;
        case 27: {                                    /* escape sequence */
            char s[4] = { 0 };
            if (read(0, &s[0], 1) <= 0)
                break;
            if (s[0] != '[' && s[0] != 'O')
                break;
            if (read(0, &s[1], 1) <= 0)
                break;
            if (s[1] >= '0' && s[1] <= '9') {
                if (read(0, &s[2], 1) <= 0)
                    break;
                if (s[2] == '~') {
                    if (s[1] == '3')
                        delete_range(&e, e.pos, e.pos + next_len(&e));
                    else if (s[1] == '1' || s[1] == '7')
                        e.pos = 0;
                    else if (s[1] == '4' || s[1] == '8')
                        e.pos = e.len;
                }
                break;
            }
            switch (s[1]) {
            case 'A':
            case 'B': {
                if (hist_count == 0)
                    break;
                if (hidx == hist_count) {
                    memcpy(stash, e.buf, (size_t)e.len + 1);
                }
                int ni = hidx + (s[1] == 'A' ? -1 : 1);
                if (ni < 0 || ni > hist_count)
                    break;
                hidx = ni;
                const char *src = ni == hist_count ? stash : history[ni];
                strncpy(e.buf, src, LINE_LEN - 1);
                e.buf[LINE_LEN - 1] = 0;
                e.len = e.pos = (int)strlen(e.buf);
                break;
            }
            case 'C': if (e.pos < e.len) e.pos += next_len(&e); break;
            case 'D': if (e.pos) e.pos = utf8_prev(e.buf, e.pos); break;
            case 'H': e.pos = 0; break;
            case 'F': e.pos = e.len; break;
            }
            break;
        }
        default:
            if ((unsigned char)c >= 32) {
                insert_text(&e, &c, 1);
                /* WP-290: wait for the rest of a multi-byte character before redrawing */
                if ((unsigned char)c >= 0xC0)
                    u8_pending = (unsigned char)c >= 0xF0 ? 3 : (unsigned char)c >= 0xE0 ? 2 : 1;
                else if (((unsigned char)c & 0xC0) == 0x80 && u8_pending > 0)
                    u8_pending--;
                if (u8_pending > 0)
                    continue;
            }
            break;
        }
        refresh(&e);
    }
}

/* ------------------------------------------------------------------ */
/* parser                                                               */
/* ------------------------------------------------------------------ */

enum tok_type {
    T_WORD, T_PIPE, T_AND, T_OR, T_SEMI, T_BG,
    T_IN, T_OUT, T_APPEND, T_ERR, T_ERR_APPEND, T_ERR_TO_OUT,
};

struct token {
    enum tok_type type;
    char *text;
};

static char store[4096];
static size_t store_used;

static char *store_word(const char *s, size_t n)
{
    if (store_used + n + 1 > sizeof store)
        return NULL;
    char *p = store + store_used;
    memcpy(p, s, n);
    p[n] = 0;
    store_used += n + 1;
    return p;
}

static void append_str(char *w, size_t *wl, const char *s)
{
    while (*s && *wl < LINE_LEN - 1)
        w[(*wl)++] = *s++;
}

static void expand_var(const char **pp, char *w, size_t *wl)
{
    const char *p = *pp;
    char num[24];
    if (*p == '?') {
        snprintf(num, sizeof num, "%d", last_status);
        append_str(w, wl, num);
        p++;
    } else if (*p == '$') {
        snprintf(num, sizeof num, "%d", getpid());
        append_str(w, wl, num);
        p++;
    } else if (!strncmp(p, "HOME", 4) && !isalnum((unsigned char)p[4])) {
        append_str(w, wl, HOME);
        p += 4;
    } else if (isalpha((unsigned char)*p) || *p == '_') {
        while (isalnum((unsigned char)*p) || *p == '_')
            p++;                                        /* unknown variables are empty */
    } else {
        append_str(w, wl, "$");
    }
    *pp = p;
}

/* Returns the number of tokens, or -1 on a syntax error. */
static int tokenize(const char *line, struct token *toks)
{
    int n = 0;
    const char *p = line;
    store_used = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            p++;
        if (!*p || *p == '#')
            break;
        if (n >= MAX_TOKENS - 1) {
            fprintf(stderr, T("sh: line too complex\n"));
            return -1;
        }
        struct token *t = &toks[n];
        t->text = NULL;
        if (p[0] == '2' && p[1] == '>' && p[2] == '&' && p[3] == '1') { t->type = T_ERR_TO_OUT; p += 4; n++; continue; }
        if (p[0] == '2' && p[1] == '>' && p[2] == '>') { t->type = T_ERR_APPEND; p += 3; n++; continue; }
        if (p[0] == '2' && p[1] == '>') { t->type = T_ERR; p += 2; n++; continue; }
        if (p[0] == '&' && p[1] == '&') { t->type = T_AND; p += 2; n++; continue; }
        if (p[0] == '|' && p[1] == '|') { t->type = T_OR; p += 2; n++; continue; }
        if (p[0] == '>' && p[1] == '>') { t->type = T_APPEND; p += 2; n++; continue; }
        if (*p == '|') { t->type = T_PIPE; p++; n++; continue; }
        if (*p == ';') { t->type = T_SEMI; p++; n++; continue; }
        if (*p == '&') { t->type = T_BG; p++; n++; continue; }
        if (*p == '<') { t->type = T_IN; p++; n++; continue; }
        if (*p == '>') { t->type = T_OUT; p++; n++; continue; }

        char w[LINE_LEN];
        size_t wl = 0;
        if (*p == '~' && (p[1] == '/' || p[1] == 0 || p[1] == ' ')) {
            append_str(w, &wl, HOME);
            p++;
        }
        while (*p && !strchr(" \t\r\n|;&<>", *p)) {
            if (*p == '\'') {
                p++;
                while (*p && *p != '\'')
                    if (wl < LINE_LEN - 1) w[wl++] = *p++; else p++;
                if (*p != '\'') {
                    fprintf(stderr, T("sh: unterminated quote\n"));
                    return -1;
                }
                p++;
            } else if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && (p[1] == '"' || p[1] == '\\' || p[1] == '$')) {
                        p++;
                        if (wl < LINE_LEN - 1) w[wl++] = *p;
                        p++;
                    } else if (*p == '$') {
                        p++;
                        expand_var(&p, w, &wl);
                    } else if (wl < LINE_LEN - 1) {
                        w[wl++] = *p++;
                    } else {
                        p++;
                    }
                }
                if (*p != '"') {
                    fprintf(stderr, T("sh: unterminated quote\n"));
                    return -1;
                }
                p++;
            } else if (*p == '\\' && p[1]) {
                p++;
                if (wl < LINE_LEN - 1) w[wl++] = *p;
                p++;
            } else if (*p == '$') {
                p++;
                expand_var(&p, w, &wl);
            } else {
                if (wl < LINE_LEN - 1) w[wl++] = *p;
                p++;
            }
        }
        t->type = T_WORD;
        t->text = store_word(w, wl);
        if (!t->text) {
            fprintf(stderr, T("sh: line too long\n"));
            return -1;
        }
        n++;
    }
    return n;
}

struct cmd {
    char *argv[MAX_ARGS + 1];
    int argc;
    char *in, *out, *err;
    bool append, err_append, err_to_out;
};

struct pipeline {
    struct cmd cmds[MAX_CMDS];
    int n;
    bool background;
};

/* ------------------------------------------------------------------ */
/* execution                                                            */
/* ------------------------------------------------------------------ */

static int run_line(const char *line);

static int open_redirect(const char *path, int flags)
{
    int fd = open(path, flags);
    if (fd < 0)
        fprintf(stderr, T("sh: %s: %s\n"), path, strerror(errno));
    return fd;
}

/* Applies a command's redirections to fds 0/1/2; returns -1 on failure. */
static int apply_redirects(struct cmd *c)
{
    if (c->in) {
        int fd = open_redirect(c->in, O_RDONLY);
        if (fd < 0)
            return -1;
        dup2(fd, 0);
        close(fd);
    }
    if (c->out) {
        int fd = open_redirect(c->out, O_WRONLY | O_CREAT | (c->append ? O_APPEND : O_TRUNC));
        if (fd < 0)
            return -1;
        dup2(fd, 1);
        close(fd);
    }
    if (c->err) {
        int fd = open_redirect(c->err, O_WRONLY | O_CREAT | (c->err_append ? O_APPEND : O_TRUNC));
        if (fd < 0)
            return -1;
        dup2(fd, 2);
        close(fd);
    }
    if (c->err_to_out)
        dup2(1, 2);
    return 0;
}

static bool is_builtin(const char *name)
{
    for (int i = 0; builtins[i]; i++)
        if (!strcmp(builtins[i], name))
            return true;
    return !strcmp(name, ".");
}

static int run_script(const char *path);

static int builtin(struct cmd *c)
{
    const char *name = c->argv[0];
    if (!strcmp(name, "cd")) {
        const char *dir = c->argc > 1 ? c->argv[1] : HOME;
        if (chdir(dir) < 0) {
            fprintf(stderr, T("cd: %s: %s\n"), dir, strerror(errno));
            return 1;
        }
        return 0;
    }
    if (!strcmp(name, "pwd")) {
        char buf[PATH_MAX];
        if (!getcwd(buf, sizeof buf)) {
            perror("pwd");
            return 1;
        }
        printf("%s\n", buf);
        return 0;
    }
    if (!strcmp(name, "exit")) {
        fflush(stdout);
        exit(c->argc > 1 ? atoi(c->argv[1]) : last_status);
    }
    if (!strcmp(name, "history")) {
        for (int i = 0; i < hist_count; i++)
            printf("%4d  %s\n", i + 1, history[i]);
        return 0;
    }
    if (!strcmp(name, "source") || !strcmp(name, ".")) {
        if (c->argc < 2) {
            fprintf(stderr, T("%s: file name required\n"), name);
            return 2;
        }
        return run_script(c->argv[1]);
    }
    if (!strcmp(name, "help")) {
        printf("\x1b[1mmsh\x1b[0m - %s\n\n", T("the LumOS shell"));
        printf("%s", T("Builtins:  cd [dir]  pwd  exit [code]  history  source FILE  help\n"
                       "Syntax:    cmd | cmd    cmd > file    cmd >> file    cmd < file    2> 2>&1\n"
                       "           a ; b    a && b    a || b    cmd &    'quotes' \"$? $$\"  # comment\n"
                       "Keys:      Tab completes, Up/Down browse history, Ctrl+C cancels,\n"
                       "           Ctrl+L clears the screen, Shift+PgUp/PgDn scroll back.\n\n"
                       "Programs live in /bin; try:  ls /bin   fetch   edit notes.txt   snake\n"
                       "                             ps   free   dmesg | tail   cat /proc/cpuinfo\n"));
        return 0;
    }
    return 127;
}

static int run_builtin_redirected(struct cmd *c)
{
    fflush(stdout);
    int saved[3] = { dup(0), dup(1), dup(2) };
    int st = apply_redirects(c) < 0 ? 1 : builtin(c);
    fflush(stdout);
    fflush(stderr);
    for (int i = 0; i < 3; i++) {
        if (saved[i] >= 0) {
            dup2(saved[i], i);
            close(saved[i]);
        }
    }
    return st;
}

static void exec_command(struct cmd *c)
{
    if (is_builtin(c->argv[0]))
        _exit(builtin(c));
    execvp(c->argv[0], c->argv);
    int err = errno;
    if (err == ENOEXEC) {
        /* Not an ELF binary: run it as a shell script. */
        char *args[MAX_ARGS + 2];
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s%s", strchr(c->argv[0], '/') ? "" : "/bin/", c->argv[0]);
        args[0] = "/bin/sh";
        args[1] = path;
        int k = 2;
        for (int i = 1; i < c->argc && k < MAX_ARGS + 1; i++)
            args[k++] = c->argv[i];
        args[k] = NULL;
        execv("/bin/sh", args);
    }
    if (err == ENOENT)
        fprintf(stderr, T("sh: %s: command not found\n"), c->argv[0]);
    else
        fprintf(stderr, T("sh: %s: %s\n"), c->argv[0], strerror(err));
    _exit(err == ENOENT ? 127 : 126);
}

static int run_pipeline(struct pipeline *pl)
{
    if (pl->n == 1 && !pl->background && is_builtin(pl->cmds[0].argv[0]))
        return run_builtin_redirected(&pl->cmds[0]);

    pid_t pids[MAX_CMDS];
    pid_t pgid = 0;
    int in_fd = -1;
    fflush(stdout);
    fflush(stderr);

    for (int i = 0; i < pl->n; i++) {
        int pfd[2] = { -1, -1 };
        if (i < pl->n - 1 && pipe(pfd) < 0) {
            perror("sh: pipe");
            break;
        }
        pid_t pid = fork();
        if (pid < 0) {
            perror("sh: fork");
            break;
        }
        if (pid == 0) {
            setpgid(0, pgid);
            if (in_fd >= 0) {
                dup2(in_fd, 0);
                close(in_fd);
            }
            if (pfd[1] >= 0) {
                dup2(pfd[1], 1);
                close(pfd[1]);
                close(pfd[0]);
            }
            if (apply_redirects(&pl->cmds[i]) < 0)
                _exit(1);
            exec_command(&pl->cmds[i]);
        }
        if (!pgid)
            pgid = pid;
        setpgid(pid, pgid);
        pids[i] = pid;
        if (in_fd >= 0)
            close(in_fd);
        if (pfd[1] >= 0)
            close(pfd[1]);
        in_fd = pfd[0];
    }
    if (in_fd >= 0)
        close(in_fd);
    if (!pgid)
        return 1;

    if (pl->background) {
        printf("[%d]\n", pgid);
        return 0;
    }

    if (interactive)
        ioctl(0, TIOCSPGRP, (unsigned long)pgid);
    int status = 0, last = 0;
    for (int i = 0; i < pl->n; i++) {
        if (waitpid(pids[i], &status, 0) == pids[i] && i == pl->n - 1)
            last = WEXITSTATUS(status);
    }
    if (interactive)
        ioctl(0, TIOCSPGRP, 0);
    return last;
}

static int parse_error(const char *what)
{
    fprintf(stderr, T("sh: syntax error near %s\n"), what);
    return 2;
}

static int run_line(const char *line)
{
    static struct token toks[MAX_TOKENS];
    static struct pipeline pl;
    int n = tokenize(line, toks);
    if (n < 0)
        return last_status = 2;

    int i = 0;
    enum tok_type prev_sep = T_SEMI;
    while (i < n) {
        memset(&pl, 0, sizeof pl);
        struct cmd *c = &pl.cmds[0];
        pl.n = 1;
        enum tok_type sep = T_SEMI;
        for (; i < n; i++) {
            struct token *t = &toks[i];
            if (t->type == T_WORD) {
                if (c->argc < MAX_ARGS)
                    c->argv[c->argc++] = t->text;
                continue;
            }
            if (t->type == T_IN || t->type == T_OUT || t->type == T_APPEND ||
                t->type == T_ERR || t->type == T_ERR_APPEND) {
                if (i + 1 >= n || toks[i + 1].type != T_WORD)
                    return last_status = parse_error(T("redirection"));
                char *target = toks[++i].text;
                if (t->type == T_IN) c->in = target;
                else if (t->type == T_OUT) { c->out = target; c->append = false; }
                else if (t->type == T_APPEND) { c->out = target; c->append = true; }
                else if (t->type == T_ERR) { c->err = target; c->err_append = false; }
                else { c->err = target; c->err_append = true; }
                continue;
            }
            if (t->type == T_ERR_TO_OUT) {
                c->err_to_out = true;
                continue;
            }
            if (t->type == T_PIPE) {
                if (c->argc == 0 || pl.n == MAX_CMDS)
                    return last_status = parse_error("'|'");
                c = &pl.cmds[pl.n++];
                continue;
            }
            sep = t->type;                             /* ; && || & */
            i++;
            break;
        }
        if (c->argc == 0) {
            if (pl.n > 1 || sep != T_SEMI)
                return last_status = parse_error(T("an empty command"));
            continue;
        }
        pl.background = sep == T_BG;
        bool run = prev_sep == T_SEMI || prev_sep == T_BG ||
                   (prev_sep == T_AND && last_status == 0) ||
                   (prev_sep == T_OR && last_status != 0);
        if (run)
            last_status = run_pipeline(&pl);
        prev_sep = sep;
    }
    return last_status;
}

static int run_script(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, T("sh: %s: %s\n"), path, strerror(errno));
        return 127;
    }
    char line[LINE_LEN];
    bool saved = interactive;
    interactive = false;
    while (fgets(line, sizeof line, f))
        run_line(line);
    interactive = saved;
    fclose(f);
    return last_status;
}

static void reap_jobs(void)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0)
        printf(T("[%d] done (status %d)\n"), pid, WEXITSTATUS(status));
}

static void make_prompt(char *buf, size_t n)
{
    char cwd[PATH_MAX], shown[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd))
        strcpy(cwd, "?");
    size_t hl = strlen(HOME);
    if (!strncmp(cwd, HOME, hl) && (cwd[hl] == 0 || cwd[hl] == '/'))
        snprintf(shown, sizeof shown, "~%s", cwd + hl);
    else
        snprintf(shown, sizeof shown, "%s", cwd);
    char st[24] = "";
    if (last_status)
        snprintf(st, sizeof st, "\x1b[1;31m[%d]\x1b[0m", last_status);
    snprintf(buf, n, "\x1b[1;32mroot@lumos\x1b[0m:\x1b[1;34m%s\x1b[0m%s$ ", shown, st);
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "-c"))
        return run_line(argv[2]);
    if (argc > 1)
        return run_script(argv[1]);

    interactive = isatty(0);
    if (!interactive) {
        char line[LINE_LEN];
        while (fgets(line, sizeof line, stdin))
            run_line(line);
        return last_status;
    }

    chdir(HOME);
    printf(T("Type \x1b[1mhelp\x1b[0m for a quick tour.\n\n"));
    for (;;) {
        reap_jobs();
        char prompt[PATH_MAX + 96];
        make_prompt(prompt, sizeof prompt);
        char *line = read_line(prompt);
        if (!line)
            break;
        const char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            continue;
        history_add(line);
        run_line(line);
    }
    printf("exit\n");
    return last_status;
}
