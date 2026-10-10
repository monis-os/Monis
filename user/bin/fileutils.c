/*
 * Monis fileutils - multi-call binary implementing core userland utilities.
 *
 * Supported applets:
 *   ls, cat, echo, mkdir, rmdir, rm, touch, cp, mv, wc, head, tail,
 *   grep, hexdump, yes, seq, true, false
 */

#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>
#include <monis.h>

#define ANSI_RESET      "\033[0m"
#define ANSI_BOLD_BLUE  "\033[1;34m"
#define ANSI_BOLD_GREEN "\033[1;32m"
#define ANSI_YELLOW     "\033[33m"
#define ANSI_BOLD_RED   "\033[1;31m"

static void error_exit(const char *applet, const char *path) {
    fprintf(stderr, "%s: %s: %s\n", applet, path, strerror(errno));
    exit(1);
}

static const char *my_basename(const char *path) {
    if (!path || !*path) return "";
    size_t len = strlen(path);
    while (len > 1 && (path[len - 1] == '/' || path[len - 1] == '\\')) {
        len--;
    }
    ssize_t i = (ssize_t)len - 1;
    while (i >= 0 && path[i] != '/' && path[i] != '\\') {
        i--;
    }
    static char buf[PATH_MAX];
    size_t blen = len - (i + 1);
    if (blen >= sizeof(buf)) blen = sizeof(buf) - 1;
    memcpy(buf, path + (i + 1), blen);
    buf[blen] = '\0';
    return buf;
}

static char applet_name_buf[128];
static const char *get_applet_name(const char *path) {
    const char *b = my_basename(path);
    strncpy(applet_name_buf, b, sizeof(applet_name_buf) - 1);
    applet_name_buf[sizeof(applet_name_buf) - 1] = '\0';
    size_t len = strlen(applet_name_buf);
    if (len > 4 && strcmp(applet_name_buf + len - 4, ".exe") == 0) {
        applet_name_buf[len - 4] = '\0';
    }
    return applet_name_buf;
}

static char *get_dynamic_line(FILE *f) {
    size_t cap = 128;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (len + 2 >= cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                return NULL;
            }
            buf = nb;
        }
        buf[len++] = (char)c;
        if (c == '\n') break;
    }
    if (len == 0 && c == EOF) {
        free(buf);
        return NULL;
    }
    buf[len] = '\0';
    return buf;
}

/* ========================================================================= */
/* ls                                                                        */
/* ========================================================================= */

typedef struct {
    char *name;
    struct stat st;
} LsItem;

static int cmp_ls_item(const void *p1, const void *p2) {
    const LsItem *a = (const LsItem *)p1;
    const LsItem *b = (const LsItem *)p2;
    return strcmp(a->name, b->name);
}

static void format_mode(uint32_t mode, char *out) {
    if (S_ISDIR(mode)) out[0] = 'd';
    else if (S_ISCHR(mode)) out[0] = 'c';
    else if (S_ISFIFO(mode)) out[0] = 'p';
    else out[0] = '-';

    out[1] = (mode & 0400) ? 'r' : '-';
    out[2] = (mode & 0200) ? 'w' : '-';
    out[3] = (mode & 0100) ? 'x' : '-';
    out[4] = (mode & 0040) ? 'r' : '-';
    out[5] = (mode & 0020) ? 'w' : '-';
    out[6] = (mode & 0010) ? 'x' : '-';
    out[7] = (mode & 0004) ? 'r' : '-';
    out[8] = (mode & 0002) ? 'w' : '-';
    out[9] = (mode & 0001) ? 'x' : '-';
    out[10] = '\0';
}

static void format_mtime(uint64_t epoch, char *out, size_t sz) {
    epoch /= 60;
    uint64_t min = epoch % 60;
    epoch /= 60;
    uint64_t hour = epoch % 24;
    int64_t days = (int64_t)(epoch / 24);

    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe/1460 + doe/36524 - doe/146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;

    snprintf(out, sz, "%04d-%02u-%02u %02u:%02u", (int)y, m, d, (unsigned)hour, (unsigned)min);
}

static void print_ls_name(const char *name, uint32_t mode, int is_tty) {
    if (!is_tty) {
        fputs(name, stdout);
        return;
    }
    if (S_ISDIR(mode)) {
        printf("%s%s%s", ANSI_BOLD_BLUE, name, ANSI_RESET);
    } else if (S_ISCHR(mode)) {
        printf("%s%s%s", ANSI_YELLOW, name, ANSI_RESET);
    } else if (mode & 0111) {
        printf("%s%s%s", ANSI_BOLD_GREEN, name, ANSI_RESET);
    } else {
        fputs(name, stdout);
    }
}

static void list_directory(const char *applet, const char *dir_path, int opt_l, int opt_a, int opt_1, int is_tty) {
    DIR *d = opendir(dir_path);
    if (!d) error_exit(applet, dir_path);

    size_t cap = 32;
    size_t count = 0;
    LsItem *items = malloc(cap * sizeof(LsItem));
    if (!items) {
        closedir(d);
        fprintf(stderr, T("%s: out of memory\n"), applet);
        exit(1);
    }

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!opt_a && ent->d_name[0] == '.') {
            continue;
        }
        if (count >= cap) {
            cap *= 2;
            LsItem *ni = realloc(items, cap * sizeof(LsItem));
            if (!ni) {
                closedir(d);
                fprintf(stderr, T("%s: out of memory\n"), applet);
                exit(1);
            }
            items = ni;
        }
        items[count].name = strdup(ent->d_name);
        char child[PATH_MAX];
        size_t plen = strlen(dir_path);
        if (strcmp(dir_path, ".") == 0) {
            snprintf(child, sizeof(child), "%s", ent->d_name);
        } else if (plen > 0 && (dir_path[plen - 1] == '/' || dir_path[plen - 1] == '\\')) {
            snprintf(child, sizeof(child), "%s%s", dir_path, ent->d_name);
        } else {
            snprintf(child, sizeof(child), "%s/%s", dir_path, ent->d_name);
        }
        if (stat(child, &items[count].st) < 0) {
            memset(&items[count].st, 0, sizeof(items[count].st));
        }
        count++;
    }
    closedir(d);

    qsort(items, count, sizeof(LsItem), cmp_ls_item);

    if (opt_l) {
        int max_sz_len = 1;
        for (size_t k = 0; k < count; k++) {
            char sbuf[32];
            snprintf(sbuf, sizeof(sbuf), "%llu", (unsigned long long)items[k].st.st_size);
            int slen = (int)strlen(sbuf);
            if (slen > max_sz_len) max_sz_len = slen;
        }
        for (size_t k = 0; k < count; k++) {
            char mstr[16];
            format_mode(items[k].st.st_mode, mstr);
            char tstr[32];
            format_mtime(items[k].st.st_mtime, tstr, sizeof(tstr));
            char sbuf[32];
            snprintf(sbuf, sizeof(sbuf), "%llu", (unsigned long long)items[k].st.st_size);
            int pad = max_sz_len - (int)strlen(sbuf);
            printf("%s ", mstr);
            while (pad-- > 0) putchar(' ');
            printf("%s %s ", sbuf, tstr);
            print_ls_name(items[k].name, items[k].st.st_mode, is_tty);
            putchar('\n');
        }
    } else if (opt_1 || !is_tty) {
        for (size_t k = 0; k < count; k++) {
            print_ls_name(items[k].name, items[k].st.st_mode, is_tty);
            putchar('\n');
        }
    } else {
        if (count > 0) {
            int max_len = 0;
            for (size_t k = 0; k < count; k++) {
                int l = (int)strlen(items[k].name);
                if (l > max_len) max_len = l;
            }
            int col_width = max_len + 2;
            if (col_width > 80) col_width = 80;
            int num_cols = 80 / col_width;
            if (num_cols < 1) num_cols = 1;
            if (num_cols > (int)count) num_cols = (int)count;
            int num_rows = ((int)count + num_cols - 1) / num_cols;

            for (int r = 0; r < num_rows; r++) {
                for (int c = 0; c < num_cols; c++) {
                    int idx = c * num_rows + r;
                    if (idx < (int)count) {
                        print_ls_name(items[idx].name, items[idx].st.st_mode, is_tty);
                        if (c + 1 < num_cols && (c + 1) * num_rows + r < (int)count) {
                            int name_len = (int)strlen(items[idx].name);
                            int pad = col_width - name_len;
                            while (pad-- > 0) putchar(' ');
                        }
                    }
                }
                putchar('\n');
            }
        }
    }

    for (size_t k = 0; k < count; k++) {
        free(items[k].name);
    }
    free(items);
}

static int applet_ls(int argc, char **argv, const char *applet) {
    int opt_l = 0, opt_a = 0, opt_1 = 0;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) {
                i++;
                break;
            }
            for (int j = 1; argv[i][j]; j++) {
                if (argv[i][j] == 'l') opt_l = 1;
                else if (argv[i][j] == 'a') opt_a = 1;
                else if (argv[i][j] == '1') opt_1 = 1;
                else {
                    fprintf(stderr, T("%s: invalid option -- '%c'\n"), applet, argv[i][j]);
                    exit(1);
                }
            }
        } else {
            break;
        }
    }

    int is_tty = isatty(STDOUT_FILENO);
    int num_paths = (i < argc) ? (argc - i) : 1;
    const char *default_paths[] = { "." };
    const char **paths = (i < argc) ? (const char **)&argv[i] : default_paths;

    for (int p = 0; p < num_paths; p++) {
        const char *path = paths[p];
        struct stat st;
        if (stat(path, &st) < 0) {
            error_exit(applet, path);
        }
        if (S_ISDIR(st.st_mode)) {
            if (num_paths > 1) {
                if (p > 0) putchar('\n');
                printf("%s:\n", path);
            }
            list_directory(applet, path, opt_l, opt_a, opt_1, is_tty);
        } else {
            if (opt_l) {
                char mstr[16];
                format_mode(st.st_mode, mstr);
                char tstr[32];
                format_mtime(st.st_mtime, tstr, sizeof(tstr));
                printf("%s %8llu %s ", mstr, (unsigned long long)st.st_size, tstr);
                print_ls_name(path, st.st_mode, is_tty);
                putchar('\n');
            } else {
                print_ls_name(path, st.st_mode, is_tty);
                putchar('\n');
            }
        }
    }
    return 0;
}

/* ========================================================================= */
/* cat                                                                       */
/* ========================================================================= */

static int applet_cat(int argc, char **argv, const char *applet) {
    if (argc <= 1) {
        char buf[4096];
        ssize_t n;
        while ((n = read(STDIN_FILENO, buf, sizeof(buf))) > 0) {
            ssize_t w = 0;
            while (w < n) {
                ssize_t res = write(STDOUT_FILENO, buf + w, n - w);
                if (res < 0) error_exit(applet, "-");
                w += res;
            }
        }
        if (n < 0) error_exit(applet, "-");
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        const char *path = argv[i];
        int fd;
        if (strcmp(path, "-") == 0) {
            fd = STDIN_FILENO;
        } else {
            fd = open(path, O_RDONLY);
            if (fd < 0) error_exit(applet, path);
        }
        char buf[4096];
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            ssize_t w = 0;
            while (w < n) {
                ssize_t res = write(STDOUT_FILENO, buf + w, n - w);
                if (res < 0) {
                    if (fd != STDIN_FILENO) close(fd);
                    error_exit(applet, path);
                }
                w += res;
            }
        }
        if (n < 0) {
            if (fd != STDIN_FILENO) close(fd);
            error_exit(applet, path);
        }
        if (fd != STDIN_FILENO) close(fd);
    }
    return 0;
}

/* ========================================================================= */
/* echo                                                                      */
/* ========================================================================= */

static int applet_echo(int argc, char **argv, const char *applet) {
    (void)applet;
    int opt_n = 0;
    int opt_e = 0;
    int i = 1;
    while (i < argc) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            int valid = 1;
            for (int j = 1; argv[i][j]; j++) {
                if (argv[i][j] != 'n' && argv[i][j] != 'e') {
                    valid = 0;
                    break;
                }
            }
            if (valid) {
                for (int j = 1; argv[i][j]; j++) {
                    if (argv[i][j] == 'n') opt_n = 1;
                    if (argv[i][j] == 'e') opt_e = 1;
                }
                i++;
                continue;
            }
        }
        break;
    }

    for (int k = i; k < argc; k++) {
        if (k > i) putchar(' ');
        const char *s = argv[k];
        if (!opt_e) {
            fputs(s, stdout);
        } else {
            while (*s) {
                if (*s == '\\') {
                    s++;
                    if (*s == '\0') {
                        putchar('\\');
                        break;
                    }
                    if (*s == 'n') { putchar('\n'); s++; }
                    else if (*s == 't') { putchar('\t'); s++; }
                    else if (*s == '\\') { putchar('\\'); s++; }
                    else if (*s == 'e') { putchar('\033'); s++; }
                    else if (*s == 'r') { putchar('\r'); s++; }
                    else if (*s == 'a') { putchar('\a'); s++; }
                    else if (*s == 'b') { putchar('\b'); s++; }
                    else if (*s == 'f') { putchar('\f'); s++; }
                    else if (*s == 'v') { putchar('\v'); s++; }
                    else if (*s == '0') {
                        s++;
                        int val = 0;
                        int count = 0;
                        while (count < 3 && *s >= '0' && *s <= '7') {
                            val = val * 8 + (*s - '0');
                            s++;
                            count++;
                        }
                        putchar((char)val);
                    } else {
                        putchar('\\');
                        putchar(*s);
                        s++;
                    }
                } else {
                    putchar(*s);
                    s++;
                }
            }
        }
    }
    if (!opt_n) putchar('\n');
    return 0;
}

/* ========================================================================= */
/* mkdir                                                                     */
/* ========================================================================= */

static int applet_mkdir(int argc, char **argv, const char *applet) {
    int opt_p = 0;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "-p") == 0) opt_p = 1;
            else if (strcmp(argv[i], "--") == 0) { i++; break; }
            else {
                fprintf(stderr, T("%s: invalid option -- '%s'\n"), applet, argv[i]);
                exit(1);
            }
        } else {
            break;
        }
    }
    if (i >= argc) {
        fprintf(stderr, T("%s: missing operand\n"), applet);
        exit(1);
    }
    for (; i < argc; i++) {
        const char *path = argv[i];
        if (!opt_p) {
            if (mkdir(path, 0777) < 0) {
                error_exit(applet, path);
            }
        } else {
            char buf[PATH_MAX];
            strncpy(buf, path, sizeof(buf) - 1);
            buf[sizeof(buf) - 1] = '\0';
            size_t len = strlen(buf);
            while (len > 1 && (buf[len - 1] == '/' || buf[len - 1] == '\\')) {
                buf[--len] = '\0';
            }
            for (size_t p = 1; p <= len; p++) {
                if (buf[p] == '/' || buf[p] == '\\' || buf[p] == '\0') {
                    char saved = buf[p];
                    buf[p] = '\0';
                    struct stat st;
                    if (stat(buf, &st) == 0) {
                        if (!S_ISDIR(st.st_mode)) {
                            errno = ENOTDIR;
                            error_exit(applet, buf);
                        }
                    } else {
                        if (mkdir(buf, 0777) < 0 && errno != EEXIST) {
                            error_exit(applet, buf);
                        }
                    }
                    buf[p] = saved;
                }
            }
        }
    }
    return 0;
}

/* ========================================================================= */
/* rmdir                                                                     */
/* ========================================================================= */

static int applet_rmdir(int argc, char **argv, const char *applet) {
    if (argc <= 1) {
        fprintf(stderr, T("%s: missing operand\n"), applet);
        exit(1);
    }
    for (int i = 1; i < argc; i++) {
        if (rmdir(argv[i]) < 0) {
            error_exit(applet, argv[i]);
        }
    }
    return 0;
}

/* ========================================================================= */
/* rm                                                                        */
/* ========================================================================= */

static void rm_path(const char *applet, const char *path, int opt_r, int opt_f) {
    struct stat st;
    if (stat(path, &st) < 0) {
        if (opt_f) return;
        error_exit(applet, path);
    }
    if (S_ISDIR(st.st_mode)) {
        if (!opt_r) {
            errno = EISDIR;
            error_exit(applet, path);
        }
        DIR *d = opendir(path);
        if (!d) {
            if (opt_f) return;
            error_exit(applet, path);
        }
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
                continue;
            char sub[PATH_MAX];
            snprintf(sub, sizeof(sub), "%s/%s", path, ent->d_name);
            rm_path(applet, sub, opt_r, opt_f);
        }
        closedir(d);
        if (rmdir(path) < 0 && unlink(path) < 0) {
            if (!opt_f) error_exit(applet, path);
        }
    } else {
        if (unlink(path) < 0) {
            if (!opt_f) error_exit(applet, path);
        }
    }
}

static int applet_rm(int argc, char **argv, const char *applet) {
    int opt_r = 0, opt_f = 0;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) { i++; break; }
            for (int j = 1; argv[i][j]; j++) {
                if (argv[i][j] == 'r' || argv[i][j] == 'R') opt_r = 1;
                else if (argv[i][j] == 'f') opt_f = 1;
                else {
                    fprintf(stderr, T("%s: invalid option -- '%c'\n"), applet, argv[i][j]);
                    exit(1);
                }
            }
        } else {
            break;
        }
    }
    if (i >= argc && !opt_f) {
        fprintf(stderr, T("%s: missing operand\n"), applet);
        exit(1);
    }
    for (; i < argc; i++) {
        rm_path(applet, argv[i], opt_r, opt_f);
    }
    return 0;
}

/* ========================================================================= */
/* touch                                                                     */
/* ========================================================================= */

static int applet_touch(int argc, char **argv, const char *applet) {
    if (argc <= 1) {
        fprintf(stderr, T("%s: missing file operand\n"), applet);
        exit(1);
    }
    for (int i = 1; i < argc; i++) {
        const char *path = argv[i];
        struct stat st;
        if (stat(path, &st) < 0) {
            int fd = open(path, O_WRONLY | O_CREAT, 0666);
            if (fd < 0) {
                error_exit(applet, path);
            }
            close(fd);
        }
    }
    return 0;
}

/* ========================================================================= */
/* cp                                                                        */
/* ========================================================================= */

static void cp_file(const char *applet, const char *src, const char *dst) {
    int sfd = open(src, O_RDONLY);
    if (sfd < 0) error_exit(applet, src);
    int dfd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (dfd < 0) {
        close(sfd);
        error_exit(applet, dst);
    }
    char buf[4096];
    ssize_t n;
    while ((n = read(sfd, buf, sizeof(buf))) > 0) {
        ssize_t w = 0;
        while (w < n) {
            ssize_t res = write(dfd, buf + w, n - w);
            if (res < 0) {
                close(sfd);
                close(dfd);
                error_exit(applet, dst);
            }
            w += res;
        }
    }
    if (n < 0) {
        close(sfd);
        close(dfd);
        error_exit(applet, src);
    }
    close(sfd);
    close(dfd);
}

static void normalize_path(const char *path, char *out, size_t out_sz) {
    char raw[PATH_MAX * 2];
    if (!path || !*path) {
        raw[0] = '\0';
        if (!getcwd(raw, sizeof(raw)) || raw[0] == '\0') {
            strcpy(raw, "/");
        }
    } else if (path[0] == '/' || path[0] == '\\') {
        snprintf(raw, sizeof(raw), "%s", path);
    } else {
        char cwd[PATH_MAX];
        cwd[0] = '\0';
        if (!getcwd(cwd, sizeof(cwd)) || cwd[0] == '\0') {
            cwd[0] = '/';
            cwd[1] = '\0';
        }
        size_t clen = strlen(cwd);
        if (clen > 0 && (cwd[clen - 1] == '/' || cwd[clen - 1] == '\\')) {
            snprintf(raw, sizeof(raw), "%s%s", cwd, path);
        } else {
            snprintf(raw, sizeof(raw), "%s/%s", cwd, path);
        }
    }

    char *parts[PATH_MAX];
    int nparts = 0;
    char *p = raw;
    while (*p) {
        while (*p == '/' || *p == '\\') {
            p++;
        }
        if (!*p) break;
        char *seg = p;
        while (*p && *p != '/' && *p != '\\') {
            p++;
        }
        if (*p) {
            *p = '\0';
            p++;
        }
        if (strcmp(seg, ".") == 0) {
            continue;
        } else if (strcmp(seg, "..") == 0) {
            if (nparts > 0) {
                nparts--;
            }
        } else {
            if (nparts < (int)(sizeof(parts) / sizeof(parts[0]))) {
                parts[nparts++] = seg;
            }
        }
    }

    if (nparts == 0) {
        snprintf(out, out_sz, "/");
    } else {
        size_t off = 0;
        out[0] = '\0';
        for (int i = 0; i < nparts; i++) {
            if (off + 1 < out_sz) {
                out[off++] = '/';
                out[off] = '\0';
            }
            size_t seglen = strlen(parts[i]);
            if (off + seglen < out_sz) {
                memcpy(out + off, parts[i], seglen);
                off += seglen;
                out[off] = '\0';
            }
        }
    }
}

static void cp_item(const char *applet, const char *src, const char *dst, int opt_r) {
    struct stat st;
    if (stat(src, &st) < 0) error_exit(applet, src);
    if (S_ISDIR(st.st_mode)) {
        if (!opt_r) {
            errno = EISDIR;
            error_exit(applet, src);
        }

        char norm_src[PATH_MAX];
        char norm_dst[PATH_MAX];
        normalize_path(src, norm_src, sizeof(norm_src));
        normalize_path(dst, norm_dst, sizeof(norm_dst));

        size_t slen = strlen(norm_src);
        int self_copy = 0;
        if (strcmp(norm_dst, norm_src) == 0) {
            self_copy = 1;
        } else if (strcmp(norm_src, "/") == 0) {
            if (norm_dst[0] == '/') self_copy = 1;
        } else if (strncmp(norm_dst, norm_src, slen) == 0 && norm_dst[slen] == '/') {
            self_copy = 1;
        }

        if (self_copy) {
            fprintf(stderr, T("%s: cannot copy a directory into itself\n"), applet);
            exit(1);
        }

        mkdir(dst, 0777);
        DIR *d = opendir(src);
        if (!d) error_exit(applet, src);
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
                continue;
            char sub_src[PATH_MAX];
            char sub_dst[PATH_MAX];
            snprintf(sub_src, sizeof(sub_src), "%s/%s", src, ent->d_name);
            snprintf(sub_dst, sizeof(sub_dst), "%s/%s", dst, ent->d_name);
            cp_item(applet, sub_src, sub_dst, opt_r);
        }
        closedir(d);
    } else {
        cp_file(applet, src, dst);
    }
}

static int applet_cp(int argc, char **argv, const char *applet) {
    int opt_r = 0;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) { i++; break; }
            for (int j = 1; argv[i][j]; j++) {
                if (argv[i][j] == 'r' || argv[i][j] == 'R') opt_r = 1;
                else {
                    fprintf(stderr, T("%s: invalid option -- '%c'\n"), applet, argv[i][j]);
                    exit(1);
                }
            }
        } else {
            break;
        }
    }
    int num_args = argc - i;
    if (num_args < 2) {
        fprintf(stderr, T("%s: missing file operand\n"), applet);
        exit(1);
    }
    const char *dst = argv[argc - 1];
    struct stat dst_st;
    int dst_is_dir = (stat(dst, &dst_st) == 0 && S_ISDIR(dst_st.st_mode));
    if (num_args > 2 && !dst_is_dir) {
        fprintf(stderr, T("%s: target '%s' is not a directory\n"), applet, dst);
        exit(1);
    }
    for (int k = i; k < argc - 1; k++) {
        const char *src = argv[k];
        char target[PATH_MAX];
        if (dst_is_dir) {
            snprintf(target, sizeof(target), "%s/%s", dst, my_basename(src));
        } else {
            snprintf(target, sizeof(target), "%s", dst);
        }
        cp_item(applet, src, target, opt_r);
    }
    return 0;
}

/* ========================================================================= */
/* mv                                                                        */
/* ========================================================================= */

static int applet_mv(int argc, char **argv, const char *applet) {
    int i = 1;
    if (i < argc && strcmp(argv[i], "--") == 0) i++;
    int num_args = argc - i;
    if (num_args < 2) {
        fprintf(stderr, T("%s: missing file operand\n"), applet);
        exit(1);
    }
    const char *dst = argv[argc - 1];
    struct stat dst_st;
    int dst_is_dir = (stat(dst, &dst_st) == 0 && S_ISDIR(dst_st.st_mode));
    if (num_args > 2 && !dst_is_dir) {
        fprintf(stderr, T("%s: target '%s' is not a directory\n"), applet, dst);
        exit(1);
    }
    for (int k = i; k < argc - 1; k++) {
        const char *src = argv[k];
        char target[PATH_MAX];
        if (dst_is_dir) {
            snprintf(target, sizeof(target), "%s/%s", dst, my_basename(src));
        } else {
            snprintf(target, sizeof(target), "%s", dst);
        }
        if (rename(src, target) < 0) {
            error_exit(applet, src);
        }
    }
    return 0;
}

/* ========================================================================= */
/* wc                                                                        */
/* ========================================================================= */

static void count_wc(int fd, uint64_t *out_l, uint64_t *out_w, uint64_t *out_c) {
    char buf[4096];
    ssize_t n;
    uint64_t lines = 0, words = 0, bytes = 0;
    int in_word = 0;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        bytes += n;
        for (ssize_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)buf[i];
            if (ch == '\n') lines++;
            if (isspace(ch)) {
                in_word = 0;
            } else if (!in_word) {
                in_word = 1;
                words++;
            }
        }
    }
    *out_l = lines;
    *out_w = words;
    *out_c = bytes;
}

static void print_wc_row(int opt_l, int opt_w, int opt_c, uint64_t l, uint64_t w, uint64_t c, const char *name) {
    int first = 1;
    if (opt_l) {
        if (!first) putchar(' ');
        printf("%7llu", (unsigned long long)l);
        first = 0;
    }
    if (opt_w) {
        if (!first) putchar(' ');
        printf("%7llu", (unsigned long long)w);
        first = 0;
    }
    if (opt_c) {
        if (!first) putchar(' ');
        printf("%7llu", (unsigned long long)c);
        first = 0;
    }
    if (name) {
        printf(" %s", name);
    }
    putchar('\n');
}

static int applet_wc(int argc, char **argv, const char *applet) {
    int opt_l = 0, opt_w = 0, opt_c = 0;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) { i++; break; }
            for (int j = 1; argv[i][j]; j++) {
                if (argv[i][j] == 'l') opt_l = 1;
                else if (argv[i][j] == 'w') opt_w = 1;
                else if (argv[i][j] == 'c') opt_c = 1;
                else {
                    fprintf(stderr, T("%s: invalid option -- '%c'\n"), applet, argv[i][j]);
                    exit(1);
                }
            }
        } else {
            break;
        }
    }
    if (!opt_l && !opt_w && !opt_c) {
        opt_l = opt_w = opt_c = 1;
    }
    if (i >= argc) {
        uint64_t l, w, c;
        count_wc(STDIN_FILENO, &l, &w, &c);
        print_wc_row(opt_l, opt_w, opt_c, l, w, c, NULL);
        return 0;
    }
    uint64_t tot_l = 0, tot_w = 0, tot_c = 0;
    int num_files = argc - i;
    for (int k = i; k < argc; k++) {
        const char *path = argv[k];
        int fd;
        if (strcmp(path, "-") == 0) {
            fd = STDIN_FILENO;
        } else {
            fd = open(path, O_RDONLY);
            if (fd < 0) error_exit(applet, path);
        }
        uint64_t l, w, c;
        count_wc(fd, &l, &w, &c);
        if (fd != STDIN_FILENO) close(fd);
        tot_l += l; tot_w += w; tot_c += c;
        print_wc_row(opt_l, opt_w, opt_c, l, w, c, path);
    }
    if (num_files > 1) {
        print_wc_row(opt_l, opt_w, opt_c, tot_l, tot_w, tot_c, T("total"));
    }
    return 0;
}

/* ========================================================================= */
/* head                                                                      */
/* ========================================================================= */

static int applet_head(int argc, char **argv, const char *applet) {
    long n_lines = 10;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) { i++; break; }
            if (argv[i][1] == 'n') {
                if (argv[i][2] != '\0') {
                    n_lines = atol(&argv[i][2]);
                } else if (i + 1 < argc) {
                    i++;
                    n_lines = atol(argv[i]);
                }
            } else if (isdigit((unsigned char)argv[i][1])) {
                n_lines = atol(&argv[i][1]);
            } else {
                fprintf(stderr, T("%s: invalid option -- '%s'\n"), applet, argv[i]);
                exit(1);
            }
        } else {
            break;
        }
    }
    if (n_lines < 0) n_lines = 0;
    int num_files = (i < argc) ? (argc - i) : 1;
    int printed_files = 0;
    if (i >= argc) {
        char line[4096];
        long count = 0;
        while (count < n_lines && fgets(line, sizeof(line), stdin)) {
            fputs(line, stdout);
            if (strchr(line, '\n')) count++;
        }
        return 0;
    }
    for (int k = i; k < argc; k++) {
        const char *path = argv[k];
        FILE *f;
        if (strcmp(path, "-") == 0) {
            f = stdin;
        } else {
            f = fopen(path, "r");
            if (!f) error_exit(applet, path);
        }
        if (num_files > 1) {
            if (printed_files > 0) putchar('\n');
            printf("==> %s <==\n", path);
        }
        printed_files++;
        char line[4096];
        long count = 0;
        while (count < n_lines && fgets(line, sizeof(line), f)) {
            fputs(line, stdout);
            if (strchr(line, '\n')) count++;
        }
        if (f != stdin) fclose(f);
    }
    return 0;
}

/* ========================================================================= */
/* tail                                                                      */
/* ========================================================================= */

static void tail_stream(FILE *f, long n_lines) {
    if (n_lines <= 0) return;
    char **ring = calloc((size_t)n_lines, sizeof(char *));
    if (!ring) return;
    long start = 0;
    long count = 0;
    char *line;
    while ((line = get_dynamic_line(f)) != NULL) {
        if (count == n_lines) {
            free(ring[start]);
            ring[start] = line;
            start = (start + 1) % n_lines;
        } else {
            ring[(start + count) % n_lines] = line;
            count++;
        }
    }
    for (long j = 0; j < count; j++) {
        long idx = (start + j) % n_lines;
        fputs(ring[idx], stdout);
        free(ring[idx]);
    }
    free(ring);
}

static int applet_tail(int argc, char **argv, const char *applet) {
    long n_lines = 10;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) { i++; break; }
            if (argv[i][1] == 'n') {
                if (argv[i][2] != '\0') {
                    n_lines = atol(&argv[i][2]);
                } else if (i + 1 < argc) {
                    i++;
                    n_lines = atol(argv[i]);
                }
            } else if (isdigit((unsigned char)argv[i][1])) {
                n_lines = atol(&argv[i][1]);
            } else {
                fprintf(stderr, T("%s: invalid option -- '%s'\n"), applet, argv[i]);
                exit(1);
            }
        } else {
            break;
        }
    }
    int num_files = (i < argc) ? (argc - i) : 1;
    int printed_files = 0;
    if (i >= argc) {
        tail_stream(stdin, n_lines);
        return 0;
    }
    for (int k = i; k < argc; k++) {
        const char *path = argv[k];
        FILE *f;
        if (strcmp(path, "-") == 0) {
            f = stdin;
        } else {
            f = fopen(path, "r");
            if (!f) error_exit(applet, path);
        }
        if (num_files > 1) {
            if (printed_files > 0) putchar('\n');
            printf("==> %s <==\n", path);
        }
        printed_files++;
        tail_stream(f, n_lines);
        if (f != stdin) fclose(f);
    }
    return 0;
}

/* ========================================================================= */
/* grep                                                                      */
/* ========================================================================= */

static const char *my_strcasestr(const char *haystack, const char *needle) {
    if (!*needle) return haystack;
    size_t nlen = strlen(needle);
    for (; *haystack; haystack++) {
        if (strncasecmp(haystack, needle, nlen) == 0)
            return haystack;
    }
    return NULL;
}

static int applet_grep(int argc, char **argv, const char *applet) {
    int opt_i = 0, opt_v = 0, opt_n = 0, opt_c = 0;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) { i++; break; }
            for (int j = 1; argv[i][j]; j++) {
                if (argv[i][j] == 'i') opt_i = 1;
                else if (argv[i][j] == 'v') opt_v = 1;
                else if (argv[i][j] == 'n') opt_n = 1;
                else if (argv[i][j] == 'c') opt_c = 1;
                else {
                    fprintf(stderr, T("%s: invalid option -- '%c'\n"), applet, argv[i][j]);
                    exit(1);
                }
            }
        } else {
            break;
        }
    }
    if (i >= argc) {
        fprintf(stderr, T("%s: missing pattern\n"), applet);
        exit(1);
    }
    const char *pattern = argv[i++];
    size_t pat_len = strlen(pattern);
    int num_files = argc - i;
    int is_tty = isatty(STDOUT_FILENO);
    int total_matched = 0;

    if (num_files <= 0) {
        long line_no = 0;
        long match_count = 0;
        char *line;
        while ((line = get_dynamic_line(stdin)) != NULL) {
            line_no++;
            int found;
            if (pat_len == 0) {
                found = 1;
            } else if (opt_i) {
                found = (my_strcasestr(line, pattern) != NULL);
            } else {
                found = (strstr(line, pattern) != NULL);
            }
            if (opt_v) found = !found;
            if (found) {
                match_count++;
                total_matched++;
                if (!opt_c) {
                    if (opt_n) printf("%ld:", line_no);
                    if (is_tty && !opt_v && pat_len > 0) {
                        const char *p = line;
                        while (*p) {
                            const char *m = opt_i ? my_strcasestr(p, pattern) : strstr(p, pattern);
                            if (!m) {
                                fputs(p, stdout);
                                break;
                            }
                            fwrite(p, 1, (size_t)(m - p), stdout);
                            fputs(ANSI_BOLD_RED, stdout);
                            fwrite(m, 1, pat_len, stdout);
                            fputs(ANSI_RESET, stdout);
                            p = m + pat_len;
                        }
                    } else {
                        fputs(line, stdout);
                    }
                    size_t llen = strlen(line);
                    if (llen > 0 && line[llen - 1] != '\n') putchar('\n');
                }
            }
            free(line);
        }
        if (opt_c) printf("%ld\n", match_count);
    } else {
        int prefix_filename = (num_files > 1);
        for (int k = i; k < argc; k++) {
            const char *path = argv[k];
            FILE *f;
            if (strcmp(path, "-") == 0) {
                f = stdin;
            } else {
                f = fopen(path, "r");
                if (!f) error_exit(applet, path);
            }
            long line_no = 0;
            long match_count = 0;
            char *line;
            while ((line = get_dynamic_line(f)) != NULL) {
                line_no++;
                int found;
                if (pat_len == 0) {
                    found = 1;
                } else if (opt_i) {
                    found = (my_strcasestr(line, pattern) != NULL);
                } else {
                    found = (strstr(line, pattern) != NULL);
                }
                if (opt_v) found = !found;
                if (found) {
                    match_count++;
                    total_matched++;
                    if (!opt_c) {
                        if (prefix_filename) printf("%s:", path);
                        if (opt_n) printf("%ld:", line_no);
                        if (is_tty && !opt_v && pat_len > 0) {
                            const char *p = line;
                            while (*p) {
                                const char *m = opt_i ? my_strcasestr(p, pattern) : strstr(p, pattern);
                                if (!m) {
                                    fputs(p, stdout);
                                    break;
                                }
                                fwrite(p, 1, (size_t)(m - p), stdout);
                                fputs(ANSI_BOLD_RED, stdout);
                                fwrite(m, 1, pat_len, stdout);
                                fputs(ANSI_RESET, stdout);
                                p = m + pat_len;
                            }
                        } else {
                            fputs(line, stdout);
                        }
                        size_t llen = strlen(line);
                        if (llen > 0 && line[llen - 1] != '\n') putchar('\n');
                    }
                }
                free(line);
            }
            if (f != stdin) fclose(f);
            if (opt_c) {
                if (prefix_filename) printf("%s:%ld\n", path, match_count);
                else printf("%ld\n", match_count);
            }
        }
    }
    return total_matched > 0 ? 0 : 1;
}

/* ========================================================================= */
/* hexdump                                                                   */
/* ========================================================================= */

static int applet_hexdump(int argc, char **argv, const char *applet) {
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "-C") == 0) {
                /* Canonical hex+ASCII */
            } else if (strcmp(argv[i], "--") == 0) {
                i++;
                break;
            } else {
                fprintf(stderr, T("%s: invalid option -- '%s'\n"), applet, argv[i]);
                exit(1);
            }
        } else {
            break;
        }
    }
    int fd = STDIN_FILENO;
    const char *path = "-";
    if (i < argc && strcmp(argv[i], "-") != 0) {
        path = argv[i];
        fd = open(path, O_RDONLY);
        if (fd < 0) error_exit(applet, path);
    }
    unsigned char buf[16];
    uint64_t offset = 0;
    while (1) {
        size_t got = 0;
        while (got < 16) {
            ssize_t n = read(fd, buf + got, 16 - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (got == 0) break;

        printf("%08lx  ", (unsigned long)offset);
        for (size_t k = 0; k < 8; k++) {
            if (k < got) printf("%02x ", buf[k]);
            else printf("   ");
        }
        putchar(' ');
        for (size_t k = 8; k < 16; k++) {
            if (k < got) printf("%02x ", buf[k]);
            else printf("   ");
        }
        putchar(' ');

        putchar('|');
        for (size_t k = 0; k < got; k++) {
            unsigned char c = buf[k];
            if (c >= 32 && c <= 126) putchar(c);
            else putchar('.');
        }
        printf("|\n");

        offset += got;
        if (got < 16) break;
    }
    if (offset > 0) {
        printf("%08lx\n", (unsigned long)offset);
    }
    if (fd != STDIN_FILENO) close(fd);
    return 0;
}

/* ========================================================================= */
/* yes                                                                       */
/* ========================================================================= */

static int applet_yes(int argc, char **argv, const char *applet) {
    (void)applet;
    char text[4096];
    if (argc <= 1) {
        strcpy(text, "y");
    } else {
        text[0] = '\0';
        size_t cur = 0;
        for (int i = 1; i < argc; i++) {
            if (i > 1 && cur + 1 < sizeof(text)) {
                text[cur++] = ' ';
                text[cur] = '\0';
            }
            size_t len = strlen(argv[i]);
            if (cur + len < sizeof(text)) {
                strcpy(text + cur, argv[i]);
                cur += len;
            }
        }
    }
    while (1) {
        if (puts(text) == EOF) break;
    }
    return 0;
}

/* ========================================================================= */
/* seq                                                                       */
/* ========================================================================= */

static int applet_seq(int argc, char **argv, const char *applet) {
    int i = 1;
    if (i < argc && strcmp(argv[i], "--") == 0) i++;
    int count = argc - i;
    if (count < 1 || count > 3) {
        fprintf(stderr, T("%s: extra or missing operand\n"), applet);
        exit(1);
    }
    long long first = 1;
    long long step = 1;
    long long last = 1;
    if (count == 1) {
        last = atoll(argv[i]);
    } else if (count == 2) {
        first = atoll(argv[i]);
        last = atoll(argv[i + 1]);
    } else {
        first = atoll(argv[i]);
        step = atoll(argv[i + 1]);
        last = atoll(argv[i + 2]);
    }
    if (step == 0) {
        fprintf(stderr, T("%s: zero step value\n"), applet);
        exit(1);
    }
    if (step > 0) {
        for (long long v = first; v <= last; v += step) {
            printf("%lld\n", v);
        }
    } else {
        for (long long v = first; v >= last; v += step) {
            printf("%lld\n", v);
        }
    }
    return 0;
}

/* ========================================================================= */
/* true & false                                                              */
/* ========================================================================= */

static int applet_true(int argc, char **argv, const char *applet) {
    (void)argc; (void)argv; (void)applet;
    return 0;
}

static int applet_false(int argc, char **argv, const char *applet) {
    (void)argc; (void)argv; (void)applet;
    return 1;
}

/* ========================================================================= */
/* main entry                                                                */
/* ========================================================================= */

int main(int argc, char **argv) {
    if (argc < 1) return 1;
    const char *applet = get_applet_name(argv[0]);
    if (strcmp(applet, "fileutils") == 0) {
        if (argc < 2) {
            fprintf(stderr, T("fileutils: missing applet name\n"));
            return 1;
        }
        argv++;
        argc--;
        applet = get_applet_name(argv[0]);
    }

    if (strcmp(applet, "ls") == 0) return applet_ls(argc, argv, applet);
    if (strcmp(applet, "cat") == 0) return applet_cat(argc, argv, applet);
    if (strcmp(applet, "echo") == 0) return applet_echo(argc, argv, applet);
    if (strcmp(applet, "mkdir") == 0) return applet_mkdir(argc, argv, applet);
    if (strcmp(applet, "rmdir") == 0) return applet_rmdir(argc, argv, applet);
    if (strcmp(applet, "rm") == 0) return applet_rm(argc, argv, applet);
    if (strcmp(applet, "touch") == 0) return applet_touch(argc, argv, applet);
    if (strcmp(applet, "cp") == 0) return applet_cp(argc, argv, applet);
    if (strcmp(applet, "mv") == 0) return applet_mv(argc, argv, applet);
    if (strcmp(applet, "wc") == 0) return applet_wc(argc, argv, applet);
    if (strcmp(applet, "head") == 0) return applet_head(argc, argv, applet);
    if (strcmp(applet, "tail") == 0) return applet_tail(argc, argv, applet);
    if (strcmp(applet, "grep") == 0) return applet_grep(argc, argv, applet);
    if (strcmp(applet, "hexdump") == 0) return applet_hexdump(argc, argv, applet);
    if (strcmp(applet, "yes") == 0) return applet_yes(argc, argv, applet);
    if (strcmp(applet, "seq") == 0) return applet_seq(argc, argv, applet);
    if (strcmp(applet, "true") == 0) return applet_true(argc, argv, applet);
    if (strcmp(applet, "false") == 0) return applet_false(argc, argv, applet);

    fprintf(stderr, T("%s: applet not found\n"), applet);
    return 1;
}
