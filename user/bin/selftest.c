/*
 * selftest.c - Comprehensive automated self-test suite for Monis OS.
 * Run automatically by init at boot with the 'autotest' option.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <monis/abi.h>
#include <monis.h>
#include <monis/utf8.h>
#include <monis/keymap.h>
#include <monis/edid.h>
#include <monis/cast.h>

static int g_pass = 0;
static int g_fail = 0;

static void test_pass(const char *name) {
    g_pass++;
    printf("[PASS] %s\n", name);
    fflush(stdout);
}

static void test_fail(const char *name, const char *detail) {
    g_fail++;
    if (detail && detail[0]) {
        printf("[FAIL] %s: %s\n", name, detail);
    } else {
        printf("[FAIL] %s\n", name);
    }
    fflush(stdout);
}

/*
 * Wait for a child process with a timeout in milliseconds.
 * If the child does not exit before timeout_ms, kills it with SIGKILL.
 */
static pid_t wait_timeout(pid_t pid, int *status, int timeout_ms) {
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        pid_t ret = waitpid(pid, status, WNOHANG);
        if (ret == pid) {
            return ret;
        }
        if (ret < 0 && errno == ECHILD) {
            return ret;
        }
        msleep(10);
        elapsed += 10;
    }
    kill(pid, SIGKILL);
    waitpid(pid, status, 0);
    return -1;
}

/*
 * 1. string.h functions
 */
static void test_string(void) {
    /* strlen, strnlen */
    if (strlen("") != 0 || strlen("Monis") != 5) {
        test_fail("string.h functions", "strlen failed");
        return;
    }
    if (strnlen("Monis", 3) != 3 || strnlen("Monis", 10) != 5) {
        test_fail("string.h functions", "strnlen failed");
        return;
    }

    /* strcmp, strncmp, strcasecmp, strncasecmp */
    if (strcmp("abc", "abc") != 0 || strcmp("abc", "abd") >= 0 || strcmp("abd", "abc") <= 0) {
        test_fail("string.h functions", "strcmp failed");
        return;
    }
    if (strncmp("abcX", "abcY", 3) != 0 || strncmp("abcX", "abcY", 4) == 0) {
        test_fail("string.h functions", "strncmp failed");
        return;
    }
    if (strcasecmp("MonisOS", "monisos") != 0 || strcasecmp("abc", "abd") >= 0) {
        test_fail("string.h functions", "strcasecmp failed");
        return;
    }
    if (strncasecmp("MonisOS", "monisXX", 5) != 0 || strncasecmp("MonisOS", "monisXX", 6) == 0) {
        test_fail("string.h functions", "strncasecmp failed");
        return;
    }

    /* strcpy, strncpy */
    char buf[64];
    memset(buf, 'X', sizeof(buf));
    if (strcpy(buf, "hello") != buf || strcmp(buf, "hello") != 0) {
        test_fail("string.h functions", "strcpy failed");
        return;
    }
    memset(buf, 'Z', sizeof(buf));
    if (strncpy(buf, "hi", 4) != buf || buf[0] != 'h' || buf[1] != 'i' || buf[2] != '\0' || buf[3] != '\0') {
        test_fail("string.h functions", "strncpy failed");
        return;
    }

    /* strcat, strncat */
    strcpy(buf, "foo");
    if (strcat(buf, "bar") != buf || strcmp(buf, "foobar") != 0) {
        test_fail("string.h functions", "strcat failed");
        return;
    }
    if (strncat(buf, "baz123", 3) != buf || strcmp(buf, "foobarbaz") != 0) {
        test_fail("string.h functions", "strncat failed");
        return;
    }

    /* strchr, strrchr, strstr */
    const char *banana = "banana";
    if (strchr(banana, 'a') != banana + 1 || strrchr(banana, 'a') != banana + 5 || strchr(banana, 'z') != NULL) {
        test_fail("string.h functions", "strchr/strrchr failed");
        return;
    }
    if (strstr(banana, "nan") != banana + 2 || strstr(banana, "xyz") != NULL) {
        test_fail("string.h functions", "strstr failed");
        return;
    }

    /* strdup, strndup */
    char *dup = strdup("test_dup");
    if (!dup || strcmp(dup, "test_dup") != 0) {
        if (dup) free(dup);
        test_fail("string.h functions", "strdup failed");
        return;
    }
    free(dup);

    char *ndup = strndup("test_ndup", 4);
    if (!ndup || strcmp(ndup, "test") != 0) {
        if (ndup) free(ndup);
        test_fail("string.h functions", "strndup failed");
        return;
    }
    free(ndup);

    /* strspn, strcspn, strpbrk */
    if (strspn("12345abc", "0123456789") != 5) {
        test_fail("string.h functions", "strspn failed");
        return;
    }
    if (strcspn("hello world", " \t") != 5) {
        test_fail("string.h functions", "strcspn failed");
        return;
    }
    if (strpbrk("hello", "aeiou") != "hello" + 1) {
        test_fail("string.h functions", "strpbrk failed");
        return;
    }

    /* strtok, strtok_r */
    char tok_buf[] = "alpha,beta,gamma";
    char *t1 = strtok(tok_buf, ",");
    char *t2 = strtok(NULL, ",");
    char *t3 = strtok(NULL, ",");
    char *t4 = strtok(NULL, ",");
    if (!t1 || strcmp(t1, "alpha") != 0 || !t2 || strcmp(t2, "beta") != 0 ||
        !t3 || strcmp(t3, "gamma") != 0 || t4 != NULL) {
        test_fail("string.h functions", "strtok failed");
        return;
    }

    char tok_buf2[] = "one:two:three";
    char *saveptr = NULL;
    t1 = strtok_r(tok_buf2, ":", &saveptr);
    t2 = strtok_r(NULL, ":", &saveptr);
    t3 = strtok_r(NULL, ":", &saveptr);
    t4 = strtok_r(NULL, ":", &saveptr);
    if (!t1 || strcmp(t1, "one") != 0 || !t2 || strcmp(t2, "two") != 0 ||
        !t3 || strcmp(t3, "three") != 0 || t4 != NULL) {
        test_fail("string.h functions", "strtok_r failed");
        return;
    }

    /* memset, memcpy, memmove, memcmp, memchr */
    char m1[32];
    memset(m1, 0x5a, 16);
    if ((uint8_t)m1[0] != 0x5a || (uint8_t)m1[15] != 0x5a) {
        test_fail("string.h functions", "memset failed");
        return;
    }
    char m2[32];
    memcpy(m2, m1, 16);
    if (memcmp(m1, m2, 16) != 0) {
        test_fail("string.h functions", "memcpy/memcmp failed");
        return;
    }

    char mov[16] = "0123456789";
    memmove(mov + 2, mov, 5); /* "0101234789" */
    if (memcmp(mov, "0101234789", 10) != 0) {
        test_fail("string.h functions", "memmove forward overlap failed");
        return;
    }
    char mov2[16] = "0123456789";
    memmove(mov2, mov2 + 2, 5); /* "2345656789" */
    if (memcmp(mov2, "2345656789", 10) != 0) {
        test_fail("string.h functions", "memmove backward overlap failed");
        return;
    }

    if (memchr("abcdef", 'd', 6) != "abcdef" + 3 || memchr("abcdef", 'z', 6) != NULL) {
        test_fail("string.h functions", "memchr failed");
        return;
    }

    /* strerror */
    char *err_str = strerror(ENOENT);
    if (!err_str || strlen(err_str) == 0) {
        test_fail("string.h functions", "strerror failed");
        return;
    }

    test_pass("string.h functions");
}

/*
 * 2. snprintf formats
 * (%d %i %u %x %X %o %s %c %p %%, width, precision, -, 0, +, %5.2f -> ' 3.14', %e, %g, %ld, %lld, truncation)
 */
static void test_snprintf(void) {
    char buf[128];
    int n;

    /* %d */
    snprintf(buf, sizeof(buf), "%d", -12345);
    if (strcmp(buf, "-12345") != 0) {
        test_fail("snprintf formats", "%d failed");
        return;
    }

    /* %i */
    snprintf(buf, sizeof(buf), "%i", 6789);
    if (strcmp(buf, "6789") != 0) {
        test_fail("snprintf formats", "%i failed");
        return;
    }

    /* %u */
    snprintf(buf, sizeof(buf), "%u", 3000000000U);
    if (strcmp(buf, "3000000000") != 0) {
        test_fail("snprintf formats", "%u failed");
        return;
    }

    /* %x */
    snprintf(buf, sizeof(buf), "%x", 0x1a2b);
    if (strcmp(buf, "1a2b") != 0) {
        test_fail("snprintf formats", "%x failed");
        return;
    }

    /* %X */
    snprintf(buf, sizeof(buf), "%X", 0x1a2b);
    if (strcmp(buf, "1A2B") != 0) {
        test_fail("snprintf formats", "%X failed");
        return;
    }

    /* %o */
    snprintf(buf, sizeof(buf), "%o", 0755);
    if (strcmp(buf, "755") != 0) {
        test_fail("snprintf formats", "%o failed");
        return;
    }

    /* %s */
    snprintf(buf, sizeof(buf), "%s", "hello");
    if (strcmp(buf, "hello") != 0) {
        test_fail("snprintf formats", "%s failed");
        return;
    }

    /* %c */
    snprintf(buf, sizeof(buf), "%c", 'Q');
    if (strcmp(buf, "Q") != 0) {
        test_fail("snprintf formats", "%c failed");
        return;
    }

    /* %p */
    snprintf(buf, sizeof(buf), "%p", (void *)0x1234);
    if (strstr(buf, "1234") == NULL) {
        test_fail("snprintf formats", "%p failed");
        return;
    }

    /* %% */
    snprintf(buf, sizeof(buf), "%%");
    if (strcmp(buf, "%") != 0) {
        test_fail("snprintf formats", "%% failed");
        return;
    }

    /* width */
    snprintf(buf, sizeof(buf), "%6d", 42);
    if (strcmp(buf, "    42") != 0) {
        test_fail("snprintf formats", "width failed");
        return;
    }

    /* precision (int) */
    snprintf(buf, sizeof(buf), "%.4d", 42);
    if (strcmp(buf, "0042") != 0) {
        test_fail("snprintf formats", "precision int failed");
        return;
    }

    /* precision (string) */
    snprintf(buf, sizeof(buf), "%.3s", "abcdef");
    if (strcmp(buf, "abc") != 0) {
        test_fail("snprintf formats", "precision string failed");
        return;
    }

    /* - (left align) */
    snprintf(buf, sizeof(buf), "%-6d", 42);
    if (strcmp(buf, "42    ") != 0) {
        test_fail("snprintf formats", "'-' flag failed");
        return;
    }

    /* 0 (zero pad) */
    snprintf(buf, sizeof(buf), "%06d", 42);
    if (strcmp(buf, "000042") != 0) {
        test_fail("snprintf formats", "'0' flag failed");
        return;
    }

    /* + (plus sign) */
    snprintf(buf, sizeof(buf), "%+d", 42);
    if (strcmp(buf, "+42") != 0) {
        test_fail("snprintf formats", "'+' flag failed");
        return;
    }

    /* %5.2f -> ' 3.14' */
    snprintf(buf, sizeof(buf), "%5.2f", 3.14159);
    if (strcmp(buf, " 3.14") != 0) {
        char detail[64];
        snprintf(detail, sizeof(detail), "%%5.2f produced '%s', expected ' 3.14'", buf);
        test_fail("snprintf formats", detail);
        return;
    }

    /* %e */
    snprintf(buf, sizeof(buf), "%e", 1.25);
    if (strchr(buf, 'e') == NULL && strchr(buf, 'E') == NULL) {
        test_fail("snprintf formats", "%e failed");
        return;
    }

    /* %g */
    snprintf(buf, sizeof(buf), "%g", 1.25);
    if (strstr(buf, "1.25") == NULL) {
        test_fail("snprintf formats", "%g failed");
        return;
    }

    /* %ld */
    snprintf(buf, sizeof(buf), "%ld", -123456789L);
    if (strcmp(buf, "-123456789") != 0) {
        test_fail("snprintf formats", "%ld failed");
        return;
    }

    /* %lld */
    snprintf(buf, sizeof(buf), "%lld", 123456789012345LL);
    if (strcmp(buf, "123456789012345") != 0) {
        test_fail("snprintf formats", "%lld failed");
        return;
    }

    /* snprintf truncation return value */
    char small[5];
    n = snprintf(small, sizeof(small), "Hello World");
    if (n != 11) {
        char detail[64];
        snprintf(detail, sizeof(detail), "truncation return was %d, expected 11", n);
        test_fail("snprintf formats", detail);
        return;
    }
    if (strcmp(small, "Hell") != 0) {
        char detail[64];
        snprintf(detail, sizeof(detail), "truncated string was '%s', expected 'Hell'", small);
        test_fail("snprintf formats", detail);
        return;
    }

    test_pass("snprintf formats");
}

/*
 * 3. malloc/free/realloc/calloc stress
 * (1000 random sizes, pattern-check contents, free in random order)
 */
#define STRESS_COUNT 1000
static void *g_stress_ptrs[STRESS_COUNT];
static size_t g_stress_sizes[STRESS_COUNT];
static uint8_t g_stress_patterns[STRESS_COUNT];
static int g_stress_order[STRESS_COUNT];

static void test_malloc_stress(void) {
    srand(12345);

    for (int i = 0; i < STRESS_COUNT; i++) {
        g_stress_sizes[i] = (size_t)((rand() % 512) + 1);
        g_stress_patterns[i] = (uint8_t)(rand() & 0xff);

        if ((i % 3) == 0) {
            g_stress_ptrs[i] = calloc(1, g_stress_sizes[i]);
            if (!g_stress_ptrs[i]) {
                test_fail("malloc/free/realloc/calloc stress", "calloc returned NULL");
                for (int k = 0; k < i; k++) free(g_stress_ptrs[k]);
                return;
            }
            uint8_t *p = (uint8_t *)g_stress_ptrs[i];
            for (size_t j = 0; j < g_stress_sizes[i]; j++) {
                if (p[j] != 0) {
                    test_fail("malloc/free/realloc/calloc stress", "calloc memory was not zeroed");
                    for (int k = 0; k <= i; k++) free(g_stress_ptrs[k]);
                    return;
                }
            }
            memset(g_stress_ptrs[i], g_stress_patterns[i], g_stress_sizes[i]);
        } else {
            g_stress_ptrs[i] = malloc(g_stress_sizes[i]);
            if (!g_stress_ptrs[i]) {
                test_fail("malloc/free/realloc/calloc stress", "malloc returned NULL");
                for (int k = 0; k < i; k++) free(g_stress_ptrs[k]);
                return;
            }
            memset(g_stress_ptrs[i], g_stress_patterns[i], g_stress_sizes[i]);
        }
    }

    /* Realloc on every 5th allocation */
    for (int i = 0; i < STRESS_COUNT; i += 5) {
        size_t old_sz = g_stress_sizes[i];
        size_t new_sz = old_sz + 64;
        void *np = realloc(g_stress_ptrs[i], new_sz);
        if (!np) {
            test_fail("malloc/free/realloc/calloc stress", "realloc returned NULL");
            for (int k = 0; k < STRESS_COUNT; k++) free(g_stress_ptrs[k]);
            return;
        }
        g_stress_ptrs[i] = np;
        uint8_t *p = (uint8_t *)np;
        for (size_t j = 0; j < old_sz; j++) {
            if (p[j] != g_stress_patterns[i]) {
                test_fail("malloc/free/realloc/calloc stress", "realloc corrupted existing bytes");
                for (int k = 0; k < STRESS_COUNT; k++) free(g_stress_ptrs[k]);
                return;
            }
        }
        memset(p + old_sz, g_stress_patterns[i], 64);
        g_stress_sizes[i] = new_sz;
    }

    /* Pattern-check all allocations */
    for (int i = 0; i < STRESS_COUNT; i++) {
        uint8_t *p = (uint8_t *)g_stress_ptrs[i];
        for (size_t j = 0; j < g_stress_sizes[i]; j++) {
            if (p[j] != g_stress_patterns[i]) {
                char detail[64];
                snprintf(detail, sizeof(detail), "pattern mismatch at item %d byte %zu", i, j);
                test_fail("malloc/free/realloc/calloc stress", detail);
                for (int k = 0; k < STRESS_COUNT; k++) free(g_stress_ptrs[k]);
                return;
            }
        }
    }

    /* Free in random order */
    for (int i = 0; i < STRESS_COUNT; i++) {
        g_stress_order[i] = i;
    }
    for (int i = STRESS_COUNT - 1; i > 0; i--) {
        int j = rand() % (i + 1);
        int tmp = g_stress_order[i];
        g_stress_order[i] = g_stress_order[j];
        g_stress_order[j] = tmp;
    }
    for (int i = 0; i < STRESS_COUNT; i++) {
        free(g_stress_ptrs[g_stress_order[i]]);
        g_stress_ptrs[g_stress_order[i]] = NULL;
    }

    test_pass("malloc/free/realloc/calloc stress");
}

/*
 * 4. file I/O in /tmp
 * (create, write, read back, lseek SEEK_SET/END, O_APPEND, O_TRUNC, fstat size, unlink then open fails with ENOENT)
 */
static void test_file_io(void) {
    const char *path = "/tmp/selftest_io.tmp";
    unlink(path);

    /* create and write */
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0666);
    if (fd < 0) {
        test_fail("file I/O in /tmp", "open(O_CREAT|O_WRONLY|O_TRUNC) failed");
        return;
    }
    const char *msg1 = "Hello, Monis OS!";
    size_t len1 = strlen(msg1);
    ssize_t nw = write(fd, msg1, len1);
    close(fd);
    if (nw != (ssize_t)len1) {
        unlink(path);
        test_fail("file I/O in /tmp", "write initial data failed");
        return;
    }

    /* read back */
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        unlink(path);
        test_fail("file I/O in /tmp", "open(O_RDONLY) failed");
        return;
    }
    char buf[64];
    memset(buf, 0, sizeof(buf));
    ssize_t nr = read(fd, buf, sizeof(buf) - 1);
    if (nr != (ssize_t)len1 || strcmp(buf, msg1) != 0) {
        close(fd);
        unlink(path);
        test_fail("file I/O in /tmp", "read back content mismatch");
        return;
    }

    /* lseek SEEK_SET */
    off_t pos = lseek(fd, 7, SEEK_SET);
    if (pos != 7) {
        close(fd);
        unlink(path);
        test_fail("file I/O in /tmp", "lseek SEEK_SET failed");
        return;
    }
    memset(buf, 0, sizeof(buf));
    nr = read(fd, buf, 5);
    if (nr != 5 || memcmp(buf, "Monis", 5) != 0) {
        close(fd);
        unlink(path);
        test_fail("file I/O in /tmp", "read after SEEK_SET mismatch");
        return;
    }

    /* lseek SEEK_END */
    pos = lseek(fd, 0, SEEK_END);
    close(fd);
    if (pos != (off_t)len1) {
        unlink(path);
        test_fail("file I/O in /tmp", "lseek SEEK_END failed");
        return;
    }

    /* O_APPEND */
    fd = open(path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        unlink(path);
        test_fail("file I/O in /tmp", "open(O_WRONLY|O_APPEND) failed");
        return;
    }
    const char *msg_app = " Append";
    size_t len_app = strlen(msg_app);
    nw = write(fd, msg_app, len_app);
    close(fd);
    if (nw != (ssize_t)len_app) {
        unlink(path);
        test_fail("file I/O in /tmp", "write with O_APPEND failed");
        return;
    }

    /* fstat size */
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        unlink(path);
        test_fail("file I/O in /tmp", "open for fstat failed");
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size != (uint64_t)(len1 + len_app)) {
        close(fd);
        unlink(path);
        test_fail("file I/O in /tmp", "fstat size mismatch after append");
        return;
    }
    close(fd);

    /* O_TRUNC */
    fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) {
        unlink(path);
        test_fail("file I/O in /tmp", "open(O_WRONLY|O_TRUNC) failed");
        return;
    }
    const char *msg_trunc = "Trunc";
    size_t len_trunc = strlen(msg_trunc);
    write(fd, msg_trunc, len_trunc);
    close(fd);

    fd = open(path, O_RDONLY);
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size != (uint64_t)len_trunc) {
        if (fd >= 0) close(fd);
        unlink(path);
        test_fail("file I/O in /tmp", "fstat size mismatch after O_TRUNC");
        return;
    }
    close(fd);

    /* unlink then open fails with ENOENT */
    if (unlink(path) != 0) {
        test_fail("file I/O in /tmp", "unlink() failed");
        return;
    }
    errno = 0;
    fd = open(path, O_RDONLY);
    if (fd >= 0) {
        close(fd);
        test_fail("file I/O in /tmp", "open succeeded after unlink");
        return;
    }
    if (errno != ENOENT) {
        char detail[64];
        snprintf(detail, sizeof(detail), "errno %d != ENOENT after unlink", errno);
        test_fail("file I/O in /tmp", detail);
        return;
    }

    test_pass("file I/O in /tmp");
}

/*
 * 5. directories
 * (mkdir, stat S_ISDIR, rename, readdir finds entries, rmdir, rmdir non-empty fails ENOTEMPTY)
 */
static void test_directories(void) {
    const char *d1 = "/tmp/selftest_d1";
    const char *d2 = "/tmp/selftest_d2";
    const char *f = "/tmp/selftest_d2/entry.txt";

    unlink(f);
    rmdir(d1);
    rmdir(d2);

    /* mkdir */
    if (mkdir(d1, 0755) != 0) {
        test_fail("directories", "mkdir() failed");
        return;
    }

    /* stat S_ISDIR */
    struct stat st;
    if (stat(d1, &st) != 0 || !S_ISDIR(st.st_mode)) {
        rmdir(d1);
        test_fail("directories", "stat S_ISDIR failed on created directory");
        return;
    }

    /* rename */
    if (rename(d1, d2) != 0) {
        rmdir(d1);
        test_fail("directories", "rename() directory failed");
        return;
    }
    if (stat(d1, &st) == 0) {
        rmdir(d2);
        test_fail("directories", "old directory path still exists after rename");
        return;
    }
    if (stat(d2, &st) != 0 || !S_ISDIR(st.st_mode)) {
        rmdir(d2);
        test_fail("directories", "renamed directory stat failed");
        return;
    }

    /* create file inside d2 */
    int fd = open(f, O_CREAT | O_WRONLY, 0666);
    if (fd < 0) {
        rmdir(d2);
        test_fail("directories", "failed to create file inside directory");
        return;
    }
    write(fd, "test", 4);
    close(fd);

    /* readdir finds entries */
    DIR *dir = opendir(d2);
    if (!dir) {
        unlink(f);
        rmdir(d2);
        test_fail("directories", "opendir() failed");
        return;
    }
    int found = 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, "entry.txt") == 0) {
            found = 1;
        }
    }
    closedir(dir);
    if (!found) {
        unlink(f);
        rmdir(d2);
        test_fail("directories", "readdir did not find created entry");
        return;
    }

    /* rmdir non-empty fails ENOTEMPTY */
    errno = 0;
    int r = rmdir(d2);
    if (r == 0) {
        test_fail("directories", "rmdir non-empty directory succeeded unexpectedly");
        return;
    }
    if (errno != ENOTEMPTY) {
        char detail[64];
        snprintf(detail, sizeof(detail), "rmdir non-empty errno %d != ENOTEMPTY (%d)", errno, ENOTEMPTY);
        unlink(f);
        rmdir(d2);
        test_fail("directories", detail);
        return;
    }

    /* Cleanup and rmdir empty */
    unlink(f);
    if (rmdir(d2) != 0) {
        test_fail("directories", "rmdir empty directory failed");
        return;
    }

    test_pass("directories");
}

/*
 * 6. getcwd/chdir
 */
static void test_getcwd_chdir(void) {
    char orig[PATH_MAX];
    memset(orig, 0, sizeof(orig));
    if (getcwd(orig, sizeof(orig)) == NULL) {
        test_fail("getcwd/chdir", "initial getcwd() failed");
        return;
    }

    if (chdir("/tmp") != 0) {
        test_fail("getcwd/chdir", "chdir(/tmp) failed");
        return;
    }

    char cur[PATH_MAX];
    memset(cur, 0, sizeof(cur));
    if (getcwd(cur, sizeof(cur)) == NULL) {
        chdir(orig);
        test_fail("getcwd/chdir", "getcwd() in /tmp failed");
        return;
    }

    if (strcmp(cur, "/tmp") != 0) {
        char detail[64];
        snprintf(detail, sizeof(detail), "cwd is '%s', expected '/tmp'", cur);
        chdir(orig);
        test_fail("getcwd/chdir", detail);
        return;
    }

    if (chdir(orig) != 0) {
        test_fail("getcwd/chdir", "restoring original directory failed");
        return;
    }

    memset(cur, 0, sizeof(cur));
    if (getcwd(cur, sizeof(cur)) == NULL || strcmp(cur, orig) != 0) {
        test_fail("getcwd/chdir", "restored cwd does not match initial cwd");
        return;
    }

    test_pass("getcwd/chdir");
}

/*
 * 7. fork+waitpid exit status (child _exit(42) -> WEXITSTATUS 42)
 */
static void test_fork_waitpid(void) {
    pid_t pid = fork();
    if (pid < 0) {
        test_fail("fork+waitpid exit status", "fork() failed");
        return;
    }

    if (pid == 0) {
        _exit(42);
    }

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 3000);
    if (w != pid) {
        test_fail("fork+waitpid exit status", "waitpid failed or timed out");
    } else {
        int code = WEXITSTATUS(status);
        if (code != 42 && status != 42) {
            char detail[64];
            snprintf(detail, sizeof(detail), "status %d (WEXITSTATUS %d) != 42", status, code);
            test_fail("fork+waitpid exit status", detail);
        } else {
            test_pass("fork+waitpid exit status");
        }
    }
}

/*
 * 8. pipe: child writes 64 KiB, parent reads and checksums
 */
static void test_pipe(void) {
    int pfd[2];
    if (pipe(pfd) < 0) {
        test_fail("pipe 64 KiB transfer", "pipe() failed");
        return;
    }

    uint32_t expected_csum = 0;
    for (int i = 0; i < 65536; i++) {
        expected_csum += (uint8_t)(i * 37 + 11);
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        test_fail("pipe 64 KiB transfer", "fork() failed");
        return;
    }

    if (pid == 0) {
        close(pfd[0]);
        uint8_t wbuf[4096];
        size_t total = 0;
        while (total < 65536) {
            size_t chunk_size = 65536 - total;
            if (chunk_size > sizeof(wbuf)) {
                chunk_size = sizeof(wbuf);
            }
            for (size_t i = 0; i < chunk_size; i++) {
                size_t idx = total + i;
                wbuf[i] = (uint8_t)(idx * 37 + 11);
            }
            size_t written = 0;
            while (written < chunk_size) {
                ssize_t nw = write(pfd[1], wbuf + written, chunk_size - written);
                if (nw <= 0) {
                    close(pfd[1]);
                    _exit(1);
                }
                written += nw;
            }
            total += chunk_size;
        }
        close(pfd[1]);
        _exit(0);
    }

    close(pfd[1]);
    uint8_t rbuf[4096];
    size_t total_read = 0;
    uint32_t actual_csum = 0;

    while (1) {
        ssize_t nr = read(pfd[0], rbuf, sizeof(rbuf));
        if (nr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (nr == 0) break;
        for (ssize_t i = 0; i < nr; i++) {
            actual_csum += rbuf[i];
        }
        total_read += nr;
    }
    close(pfd[0]);

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 5000);
    if (w != pid || (WEXITSTATUS(status) != 0 && status != 0)) {
        test_fail("pipe 64 KiB transfer", "child process failed or timed out");
    } else if (total_read != 65536) {
        char detail[64];
        snprintf(detail, sizeof(detail), "read %zu bytes, expected 65536", total_read);
        test_fail("pipe 64 KiB transfer", detail);
    } else if (actual_csum != expected_csum) {
        char detail[64];
        snprintf(detail, sizeof(detail), "checksum %u != expected %u", actual_csum, expected_csum);
        test_fail("pipe 64 KiB transfer", detail);
    } else {
        test_pass("pipe 64 KiB transfer");
    }
}

/*
 * 9. dup2 redirection of stdout into a file
 */
static void test_dup2(void) {
    const char *tmp_path = "/tmp/selftest_dup2.tmp";
    unlink(tmp_path);

    pid_t pid = fork();
    if (pid < 0) {
        test_fail("dup2 redirection", "fork failed");
        return;
    }

    if (pid == 0) {
        int fd = open(tmp_path, O_CREAT | O_WRONLY | O_TRUNC, 0666);
        if (fd < 0) _exit(1);
        if (dup2(fd, STDOUT_FILENO) < 0) _exit(2);
        close(fd);
        printf("selftest_dup2_redirected_output_string\n");
        fflush(stdout);
        _exit(0);
    }

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 3000);
    if (w != pid || (WEXITSTATUS(status) != 0 && status != 0)) {
        unlink(tmp_path);
        test_fail("dup2 redirection", "child failed or timed out");
        return;
    }

    int rfd = open(tmp_path, O_RDONLY);
    if (rfd < 0) {
        unlink(tmp_path);
        test_fail("dup2 redirection", "could not open redirected output file");
        return;
    }

    char buf[64];
    memset(buf, 0, sizeof(buf));
    ssize_t nr = read(rfd, buf, sizeof(buf) - 1);
    close(rfd);
    unlink(tmp_path);

    if (nr <= 0 || strcmp(buf, "selftest_dup2_redirected_output_string\n") != 0) {
        test_fail("dup2 redirection", "redirected content mismatch");
    } else {
        test_pass("dup2 redirection");
    }
}

/*
 * 10. execv /bin/true and /bin/false in children -> statuses 0 and 1
 */
static void test_execv_true_false(void) {
    /* /bin/true */
    pid_t p1 = fork();
    if (p1 < 0) {
        test_fail("execv /bin/true and /bin/false", "fork failed for /bin/true");
        return;
    }
    if (p1 == 0) {
        char *argv[] = { "/bin/true", NULL };
        execv("/bin/true", argv);
        _exit(127);
    }
    int s1 = 0;
    pid_t w1 = wait_timeout(p1, &s1, 3000);
    if (w1 != p1 || (WEXITSTATUS(s1) != 0 && s1 != 0)) {
        char detail[64];
        snprintf(detail, sizeof(detail), "/bin/true exit status was %d, expected 0", WEXITSTATUS(s1));
        test_fail("execv /bin/true and /bin/false", detail);
        return;
    }

    /* /bin/false */
    pid_t p2 = fork();
    if (p2 < 0) {
        test_fail("execv /bin/true and /bin/false", "fork failed for /bin/false");
        return;
    }
    if (p2 == 0) {
        char *argv[] = { "/bin/false", NULL };
        execv("/bin/false", argv);
        _exit(127);
    }
    int s2 = 0;
    pid_t w2 = wait_timeout(p2, &s2, 3000);
    if (w2 != p2 || (WEXITSTATUS(s2) != 1 && s2 != 1)) {
        char detail[64];
        snprintf(detail, sizeof(detail), "/bin/false exit status was %d, expected 1", WEXITSTATUS(s2));
        test_fail("execv /bin/true and /bin/false", detail);
        return;
    }

    test_pass("execv /bin/true and /bin/false");
}

/*
 * 11. exec of a missing file fails with ENOENT
 */
static void test_execv_enoent(void) {
    pid_t pid = fork();
    if (pid < 0) {
        test_fail("exec missing file ENOENT", "fork failed");
        return;
    }

    if (pid == 0) {
        char *argv[] = { "/bin/definitely_missing_exec_file_xyz", NULL };
        errno = 0;
        int r = execv("/bin/definitely_missing_exec_file_xyz", argv);
        if (r == -1 && errno == ENOENT) {
            _exit(77);
        }
        _exit(1);
    }

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 3000);
    if (w != pid) {
        test_fail("exec missing file ENOENT", "waitpid failed or timed out");
    } else {
        int code = WEXITSTATUS(status);
        if (code != 77 && status != 77) {
            char detail[64];
            snprintf(detail, sizeof(detail), "child exit code %d != 77", code);
            test_fail("exec missing file ENOENT", detail);
        } else {
            test_pass("exec missing file ENOENT");
        }
    }
}

/*
 * 12. kill(child, SIGKILL) of a sleeping child -> status 137
 */
static void test_kill_sigkill(void) {
    pid_t pid = fork();
    if (pid < 0) {
        test_fail("kill SIGKILL child", "fork failed");
        return;
    }

    if (pid == 0) {
        msleep(10000);
        _exit(0);
    }

    msleep(50);
    int k = kill(pid, SIGKILL);
    if (k != 0) {
        test_fail("kill SIGKILL child", "kill() failed");
        return;
    }

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 3000);
    if (w != pid) {
        test_fail("kill SIGKILL child", "waitpid failed or timed out");
    } else {
        int code = WEXITSTATUS(status);
        if (code != 137 && status != 137) {
            char detail[64];
            snprintf(detail, sizeof(detail), "status was %d (WEXITSTATUS %d), expected 137", status, code);
            test_fail("kill SIGKILL child", detail);
        } else {
            test_pass("kill SIGKILL child");
        }
    }
}

/*
 * 13. child dividing by zero -> status 136
 */
static void test_divide_by_zero(void) {
    pid_t pid = fork();
    if (pid < 0) {
        test_fail("child divide by zero", "fork failed");
        return;
    }

    if (pid == 0) {
        volatile int zero = 0;
        volatile int x = 42 / zero;
        (void)x;
        _exit(0);
    }

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 3000);
    if (w != pid) {
        test_fail("child divide by zero", "waitpid failed or timed out");
    } else {
        int code = WEXITSTATUS(status);
        if (code != 136 && status != 136) {
            char detail[64];
            snprintf(detail, sizeof(detail), "status was %d (WEXITSTATUS %d), expected 136", status, code);
            test_fail("child divide by zero", detail);
        } else {
            test_pass("child divide by zero");
        }
    }
}

/*
 * 14. child writing through a NULL pointer -> status 139
 */
static void test_null_pointer_write(void) {
    pid_t pid = fork();
    if (pid < 0) {
        test_fail("child null pointer write", "fork failed");
        return;
    }

    if (pid == 0) {
        volatile int *null_ptr = (volatile int *)0;
        *null_ptr = 42;
        _exit(0);
    }

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 3000);
    if (w != pid) {
        test_fail("child null pointer write", "waitpid failed or timed out");
    } else {
        int code = WEXITSTATUS(status);
        if (code != 139 && status != 139) {
            char detail[64];
            snprintf(detail, sizeof(detail), "status was %d (WEXITSTATUS %d), expected 139", status, code);
            test_fail("child null pointer write", detail);
        } else {
            test_pass("child null pointer write");
        }
    }
}

/*
 * 15. sbrk growth of 4 MiB and touching every page
 */
static void test_sbrk(void) {
    pid_t pid = fork();
    if (pid < 0) {
        test_fail("sbrk 4 MiB growth", "fork failed");
        return;
    }

    if (pid == 0) {
        void *base = sbrk(4 * 1024 * 1024);
        if (base == (void *)-1) {
            _exit(1);
        }
        volatile uint8_t *p = (volatile uint8_t *)base;
        for (size_t i = 0; i < 4 * 1024 * 1024; i += 4096) {
            p[i] = (uint8_t)(0xa5 + ((i >> 12) & 0xff));
        }
        for (size_t i = 0; i < 4 * 1024 * 1024; i += 4096) {
            if (p[i] != (uint8_t)(0xa5 + ((i >> 12) & 0xff))) {
                _exit(2);
            }
        }
        _exit(0);
    }

    int status = 0;
    pid_t w = wait_timeout(pid, &status, 5000);
    if (w != pid) {
        test_fail("sbrk 4 MiB growth", "waitpid failed or timed out");
    } else if (WEXITSTATUS(status) != 0 && status != 0) {
        char detail[64];
        snprintf(detail, sizeof(detail), "child exited with code %d", WEXITSTATUS(status));
        test_fail("sbrk 4 MiB growth", detail);
    } else {
        test_pass("sbrk 4 MiB growth");
    }
}

/*
 * 16. msleep(100) measured with uptime_ms() within 80..400 ms
 */
static void test_msleep(void) {
    int64_t start = uptime_ms();
    msleep(100);
    int64_t end = uptime_ms();
    int64_t elapsed = end - start;

    if (elapsed >= 80 && elapsed <= 400) {
        test_pass("msleep timing");
    } else {
        char detail[64];
        snprintf(detail, sizeof(detail), "msleep(100) took %lld ms, expected 80..400", (long long)elapsed);
        test_fail("msleep timing", detail);
    }
}

/*
 * 17. sysinfo sanity (total_ram > free_ram > 0, nprocs >= 2)
 */
static void test_sysinfo(void) {
    struct sysinfo si;
    memset(&si, 0, sizeof(si));
    if (sysinfo(&si) != 0) {
        test_fail("sysinfo sanity", "sysinfo() failed");
    } else if (!(si.total_ram > si.free_ram && si.free_ram > 0 && si.nprocs >= 2)) {
        char detail[128];
        snprintf(detail, sizeof(detail), "total_ram=%llu, free_ram=%llu, nprocs=%u",
                 (unsigned long long)si.total_ram, (unsigned long long)si.free_ram, (unsigned int)si.nprocs);
        test_fail("sysinfo sanity", detail);
    } else {
        test_pass("sysinfo sanity");
    }
}

/*
 * 18. proclist contains getpid()
 */
static void test_proclist(void) {
    pid_t my_pid = getpid();
    struct procinfo procs[128];
    memset(procs, 0, sizeof(procs));
    int count = proclist(procs, 128);
    if (count <= 0) {
        test_fail("proclist contains getpid", "proclist() returned <= 0");
    } else {
        int found = 0;
        for (int i = 0; i < count; i++) {
            if (procs[i].pid == my_pid) {
                found = 1;
                break;
            }
        }
        if (!found) {
            test_fail("proclist contains getpid", "getpid() not found in process table");
        } else {
            test_pass("proclist contains getpid");
        }
    }
}

/*
 * 19. uname sysname == Monis
 */
static void test_uname(void) {
    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    if (uname(&uts) != 0) {
        test_fail("uname sysname == Monis", "uname() failed");
    } else if (strcmp(uts.sysname, "Monis") != 0) {
        char detail[64];
        snprintf(detail, sizeof(detail), "sysname is '%s', expected 'Monis'", uts.sysname);
        test_fail("uname sysname == Monis", detail);
    } else {
        test_pass("uname sysname == Monis");
    }
}

/*
 * 20. /dev/null read returns 0 and write succeeds
 */
static void test_dev_null(void) {
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0) {
        test_fail("/dev/null read and write", "open(/dev/null) failed");
    } else {
        char buf[32];
        ssize_t nr = read(fd, buf, sizeof(buf));
        ssize_t nw = write(fd, "test_null", 9);
        close(fd);
        if (nr != 0) {
            char detail[64];
            snprintf(detail, sizeof(detail), "read returned %zd, expected 0", nr);
            test_fail("/dev/null read and write", detail);
        } else if (nw != 9) {
            char detail[64];
            snprintf(detail, sizeof(detail), "write returned %zd, expected 9", nw);
            test_fail("/dev/null read and write", detail);
        } else {
            test_pass("/dev/null read and write");
        }
    }
}

/*
 * 21. /dev/zero fills zeros
 */
static void test_dev_zero(void) {
    int fd = open("/dev/zero", O_RDONLY);
    if (fd < 0) {
        test_fail("/dev/zero fills zeros", "open(/dev/zero) failed");
    } else {
        char buf[256];
        memset(buf, 0x5a, sizeof(buf));
        ssize_t nr = read(fd, buf, sizeof(buf));
        close(fd);
        if (nr != (ssize_t)sizeof(buf)) {
            char detail[64];
            snprintf(detail, sizeof(detail), "read returned %zd, expected %zu", nr, sizeof(buf));
            test_fail("/dev/zero fills zeros", detail);
        } else {
            int all_zeros = 1;
            for (size_t i = 0; i < sizeof(buf); i++) {
                if (buf[i] != 0) {
                    all_zeros = 0;
                    break;
                }
            }
            if (!all_zeros) {
                test_fail("/dev/zero fills zeros", "non-zero byte found in buffer");
            } else {
                test_pass("/dev/zero fills zeros");
            }
        }
    }
}

/*
 * 22. open of a missing file sets errno ENOENT
 */
static void test_open_enoent(void) {
    errno = 0;
    int fd = open("/tmp/nonexistent_file_selftest_xyz.tmp", O_RDONLY);
    if (fd >= 0) {
        close(fd);
        test_fail("open missing file sets ENOENT", "open succeeded unexpectedly");
    } else if (errno != ENOENT) {
        char detail[64];
        snprintf(detail, sizeof(detail), "errno is %d, expected ENOENT (%d)", errno, ENOENT);
        test_fail("open missing file sets ENOENT", detail);
    } else {
        test_pass("open missing file sets ENOENT");
    }
}

/* WP-244: run a Linux program and return its exit status (-1 fork failed, -2 timeout). */
static int run_prog(const char *path, int timeout_ms) {
    pid_t p = fork();
    if (p < 0)
        return -1;
    if (p == 0) {
        char *argv[] = { (char *)path, NULL };
        execv(path, argv);
        _exit(127);
    }
    int s = 0;
    pid_t w = wait_timeout(p, &s, timeout_ms);
    if (w != p) {
        kill(p, SIGKILL);
        return -2;
    }
    if ((s & 0x7f) != 0)
        return 128 + (s & 0x7f);        /* WP-247: killed by a signal must not look like a pass */
    return WEXITSTATUS(s);
}

static void test_linux_gs_tls(void) {
    /* user GS now lives in KERNEL_GS_BASE (swapgs): arch_prctl GS/FS must still behave */
    int r = run_prog("/linux/bin/gstest", 20000);
    if (r == 0) {
        test_pass("Linux GS/FS base (arch_prctl, swapgs, two processes)");
    } else {
        char d[48];
        snprintf(d, sizeof d, "gstest exit status %d", r);
        test_fail("Linux GS/FS base (arch_prctl, swapgs, two processes)", d);
    }
    static const char *const progs[] = { "/linux/bin/glibc-hello", "/linux/bin/threads", "/linux/bin/forkexec" };
    for (int i = 0; i < 3; i++) {
        r = run_prog(progs[i], 60000);
        char name[64];
        snprintf(name, sizeof name, "Linux TLS program %s", progs[i] + 11);
        if (r == 0) {
            test_pass(name);
        } else {
            char d[48];
            snprintf(d, sizeof d, "exit status %d", r);
            test_fail(name, d);
        }
    }
}

/* WP-246: SMP stage 2 stress (third_party/linux-bin/smpstress.c). One selftest entry per sub-test; the
 * program's own "SMPSTRESS ..." lines (speedup, counts) go to the log. */
static int run_prog_arg(const char *path, const char *arg, int timeout_ms) {
    pid_t p = fork();
    if (p < 0)
        return -1;
    if (p == 0) {
        char *argv[] = { (char *)path, (char *)arg, NULL };
        execv(path, argv);
        _exit(127);
    }
    int s = 0;
    pid_t w = wait_timeout(p, &s, timeout_ms);
    if (w != p) {
        kill(p, SIGKILL);
        return -2;
    }
    if ((s & 0x7f) != 0)
        return 128 + (s & 0x7f);        /* WP-247: killed by a signal must not look like a pass */
    return WEXITSTATUS(s);
}

static int run_prog_argv(const char *path, char *const argv[], int timeout_ms) {
    pid_t p = fork();
    if (p < 0)
        return -1;
    if (p == 0) {
        execv(path, argv);
        _exit(127);
    }
    int s = 0;
    pid_t w = wait_timeout(p, &s, timeout_ms);
    if (w != p) {
        kill(p, SIGKILL);
        return -2;
    }
    if ((s & 0x7f) != 0)
        return 128 + (s & 0x7f);
    return WEXITSTATUS(s);
}

static void test_smp_stress(void) {
    static const struct { const char *arg, *name; int ms; } t[] = {
        { "cpu",   "SMP stress: parallel CPU-bound processes", 60000 },
        { "futex", "SMP stress: 8 threads, mutex and condvar contention", 90000 },
        { "pipe",  "SMP stress: pipe ping-pong between processes", 60000 },
        { "mmap",  "SMP stress: mmap/mprotect/munmap storm and TLB revocation", 90000 },
        { "fork",  "SMP stress: fork/exec/wait storm", 90000 },
        { "tls",   "SMP stress: per-thread FS/GS under migration", 60000 },
        { "vdso",  "vDSO: clock_gettime vs syscall, monotonic across CPUs, wall time", 90000 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        int r = run_prog_arg("/linux/bin/smpstress", t[i].arg, t[i].ms);
        if (r == 0) {
            test_pass(t[i].name);
        } else {
            char d[48];
            snprintf(d, sizeof d, "smpstress %s exit status %d", t[i].arg, r);
            test_fail(t[i].name, d);
        }
    }
    msleep(600);
    char bkl[2048];
    int bfd = open("/proc/bkl", O_RDONLY);
    int bn = bfd >= 0 ? (int)read(bfd, bkl, sizeof(bkl) - 1) : -1;
    if (bfd >= 0)
        close(bfd);
    if (bn <= 0) {
        test_fail("SMP Stage 3 telemetry (/proc/bkl)", "/proc/bkl missing or empty");
        return;
    }
    bkl[bn] = '\0';
    printf("/proc/bkl:\n%s", bkl);
    if (!strstr(bkl, "fast page faults") || !strstr(bkl, "fast pipes") ||
        !strstr(bkl, "work steals") || !strstr(bkl, "invlpg") || !strstr(bkl, "callfunc ipis")) {
        test_fail("SMP Stage 3 telemetry (/proc/bkl)", "missing Stage 3 metrics in /proc/bkl");
        return;
    }
    test_pass("SMP Stage 3 fine-grained locking & IPI telemetry (/proc/bkl)");
}

/* /proc/smp: every online CPU is listed and the APs' LAPIC tick counters advance. */
static unsigned long smp_ticks_of(const char *text, int cpu) {
    const char *p = strstr(text, "lapic_ticks");
    if (!p)
        return 0;
    p = strchr(p, '\n');
    while (p && *p == '\n') {
        p++;
        if (atoi(p) == cpu) {
            const char *e = strchr(p, '\n');
            if (!e)
                e = p + strlen(p);
            while (e > p && e[-1] != ' ')
                e--;
            return strtoul(e, NULL, 10);
        }
        p = strchr(p, '\n');
    }
    return 0;
}

static void test_smp(void) {
    char t1[1024], t2[1024];
    int fd = open("/proc/smp", O_RDONLY);
    int n1 = fd >= 0 ? (int)read(fd, t1, sizeof t1 - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n1 <= 0) {
        test_fail("SMP /proc/smp", "cannot read /proc/smp");
        return;
    }
    t1[n1] = 0;
    int online = 0;
    const char *o = strstr(t1, "online : ");
    if (o)
        online = atoi(o + 9);
    if (online < 1) {
        test_fail("SMP /proc/smp", "no 'online :' line");
        return;
    }
    printf("/proc/smp:\n%s", t1);
    if (online == 1) {
        test_pass("SMP /proc/smp (1 CPU)");
        return;
    }
    msleep(1200);                       /* /proc/smp is refreshed every 500 ms */
    fd = open("/proc/smp", O_RDONLY);
    int n2 = fd >= 0 ? (int)read(fd, t2, sizeof t2 - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n2 <= 0) {
        test_fail("SMP /proc/smp", "second read failed");
        return;
    }
    t2[n2] = 0;
    printf("/proc/smp, 1.2 s later:\n%s", t2);
    for (int c = 1; c < online; c++) {
        unsigned long a = smp_ticks_of(t1, c), b = smp_ticks_of(t2, c);
        if (b <= a) {
            char d[64];
            snprintf(d, sizeof d, "CPU %d LAPIC ticks %lu -> %lu", c, a, b);
            test_fail("SMP /proc/smp (APs tick)", d);
            return;
        }
    }
    char name[48];
    snprintf(name, sizeof name, "SMP /proc/smp (%d CPUs tick)", online);
    test_pass(name);
}

static void test_smp_frontier(void) {
    char buf[1024];
    int fd = open("/proc/rcu", O_RDONLY);
    int n = fd >= 0 ? (int)read(fd, buf, sizeof buf - 1) : -1;
    if (fd >= 0) close(fd);
    if (n <= 0 || !strstr(buf, "grace_periods") || !strstr(buf, "callbacks:")) {
        test_fail("SMP Frontier: RCU engine (/proc/rcu)", "/proc/rcu missing or malformed");
        return;
    }
    buf[n] = '\0';
    printf("/proc/rcu:\n%s", buf);

    /* Verify /proc/kthreads */
    fd = open("/proc/kthreads", O_RDONLY);
    n = fd >= 0 ? (int)read(fd, buf, sizeof buf - 1) : -1;
    if (fd >= 0) close(fd);
    if (n <= 0 || !strstr(buf, "kworker")) {
        test_fail("SMP Frontier: kernel threads (/proc/kthreads)", "/proc/kthreads missing kworker");
        return;
    }
    buf[n] = '\0';
    printf("/proc/kthreads:\n%s", buf);

    /* Verify Linux sched_getaffinity (204) & sched_setaffinity (203) */
    uint64_t mask = 0;
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(204ULL), "D"(0ULL), "S"(sizeof(mask)), "d"(&mask) : "rcx", "r11", "memory");
    if (r < 0 || mask == 0) {
        test_fail("SMP Frontier: sched_getaffinity", "sched_getaffinity failed");
        return;
    }
    __asm__ volatile("syscall" : "=a"(r) : "a"(203ULL), "D"(0ULL), "S"(sizeof(mask)), "d"(&mask) : "rcx", "r11", "memory");
    if (r < 0) {
        test_fail("SMP Frontier: sched_setaffinity", "sched_setaffinity failed");
        return;
    }
    test_pass("SMP Frontier: per-CPU runqueues, RCU (/proc/rcu), kthreads (/proc/kthreads), sched_affinity");
}


/* ------------------------------------------------------------------
 * WP-290: UTF-8, Turkish case folding, keyboard layouts, UTF-8 file names
 * ------------------------------------------------------------------ */
static const struct { int layout, sc; uint16_t lvl[4]; int caps; } kbd_ref[] = {
#include "selftest_kbd_ref.inc"
};

#define CHECK(cond, what) do { if (!(cond)) { snprintf(detail, sizeof detail, "%s", what); bad++; } } while (0)

static void test_utf8_turkish(void) {
    char detail[160] = "";
    int bad = 0;
    uint32_t cp;
    /* decode: Turkish letters, ASCII, 4-byte, and the invalid forms */
    CHECK(utf8_next("\xC4\x9F", 2, &cp) == 2 && cp == 0x11F, "decode g-breve");
    CHECK(utf8_next("\xC4\xB0", 2, &cp) == 2 && cp == 0x130, "decode I-dot");
    CHECK(utf8_next("\xE2\x82\xBA", 3, &cp) == 3 && cp == 0x20BA, "decode lira sign");
    CHECK(utf8_next("\xF0\x9F\x98\x80", 4, &cp) == 4 && cp == 0x1F600, "decode 4-byte");
    CHECK(utf8_next("\xC0\x80", 2, &cp) == 1 && cp == 0xFFFD, "overlong rejected");
    CHECK(utf8_next("\xC4", 1, &cp) == 1 && cp == 0xFFFD, "truncated rejected");
    CHECK(utf8_next("\xED\xA0\x80", 3, &cp) == 1 && cp == 0xFFFD, "surrogate rejected");
    CHECK(utf8_next("\x80", 1, &cp) == 1 && cp == 0xFFFD, "stray continuation rejected");
    CHECK(utf8_next("\xF4\x90\x80\x80", 4, &cp) == 1 && cp == 0xFFFD, "beyond U+10FFFF rejected");
    /* encode round trip */
    static const uint32_t samples[] = { 0x41, 0x7F, 0x80, 0xE7, 0x11E, 0x131, 0x15F, 0x7FF, 0x800, 0x20AC, 0x20BA, 0xFFFF, 0x10000, 0x10FFFF };
    for (unsigned i = 0; i < sizeof samples / sizeof samples[0]; i++) {
        char b[4];
        int n = utf8_encode(samples[i], b);
        CHECK(utf8_next(b, n, &cp) == n && cp == samples[i], "encode/decode round trip");
    }
    /* counting, stepping back, truncation */
    const char *s = "\xC3\xA7\xC4\x9F\xC4\xB1\xC5\x9F";   /* c-cedilla g-breve dotless-i s-cedilla */
    CHECK(utf8_count(s, -1) == 4, "utf8_count");
    CHECK(utf8_prev(s, 8) == 6 && utf8_prev(s, 6) == 4 && utf8_prev(s, 2) == 0, "utf8_prev");
    CHECK(utf8_trunc(s, 3) == 2 && utf8_trunc(s, 4) == 4 && utf8_trunc(s, 100) == 8 && utf8_trunc(s, 1) == 0, "utf8_trunc never cuts a character");
    CHECK(utf8_valid(s, -1) && !utf8_valid("\xC4", -1), "utf8_valid");
    /* Turkish case mapping */
    CHECK(tr_lower('I') == 0x131 && tr_lower(0x130) == 'i', "I -> dotless i, I-dot -> i");
    CHECK(tr_upper('i') == 0x130 && tr_upper(0x131) == 'I', "i -> I-dot, dotless i -> I");
    CHECK(tr_lower(0xC7) == 0xE7 && tr_upper(0xE7) == 0xC7, "c-cedilla case");
    CHECK(tr_lower(0x11E) == 0x11F && tr_upper(0x11F) == 0x11E, "g-breve case");
    CHECK(tr_lower(0x15E) == 0x15F && tr_upper(0x15F) == 0x15E, "s-cedilla case");
    CHECK(tr_lower(0xD6) == 0xF6 && tr_lower(0xDC) == 0xFC && tr_upper(0xFC) == 0xDC, "o/u diaeresis case");
    CHECK(tr_lower('A') == 'a' && tr_upper('z') == 'Z' && tr_lower('5') == '5', "ASCII case");
    /* folding match: ignores case and diacritics, i matches both i variants */
    CHECK(utf8_contains_fold("\xC4\xB0stanbul", "i"), "i finds I-dot word");
    CHECK(utf8_contains_fold("\xC4\xB0stanbul", "I"), "I finds I-dot word");
    CHECK(utf8_contains_fold("g\xC3\xBCne\xC5\x9F", "gunes"), "gunes finds the s-cedilla word");
    CHECK(utf8_contains_fold("I\xC5\x9F\xC4\xB1k", "isik"), "isik finds Isik");
    CHECK(utf8_contains_fold("\xC3\x87" "ay", "cay") && utf8_contains_fold("Cay", "\xC3\xA7" "ay"), "c-cedilla both ways");
    CHECK(utf8_contains_fold("abc", "") && !utf8_contains_fold("abc", "abd") && !utf8_contains_fold("ab", "abc"), "empty / non match");
    /* alphabetical order */
    CHECK(utf8_cmp_tr("c", "\xC3\xA7") < 0 && utf8_cmp_tr("\xC3\xA7", "d") < 0, "c < c-cedilla < d");
    CHECK(utf8_cmp_tr("g", "\xC4\x9F") < 0 && utf8_cmp_tr("\xC4\x9F", "h") < 0, "g < g-breve < h");
    CHECK(utf8_cmp_tr("h", "\xC4\xB1") < 0 && utf8_cmp_tr("\xC4\xB1", "i") < 0 && utf8_cmp_tr("i", "j") < 0, "h < dotless i < i < j");
    CHECK(utf8_cmp_tr("o", "\xC3\xB6") < 0 && utf8_cmp_tr("\xC3\xB6", "p") < 0, "o < o-diaeresis < p");
    CHECK(utf8_cmp_tr("s", "\xC5\x9F") < 0 && utf8_cmp_tr("\xC5\x9F", "t") < 0, "s < s-cedilla < t");
    CHECK(utf8_cmp_tr("u", "\xC3\xBC") < 0 && utf8_cmp_tr("\xC3\xBC", "v") < 0, "u < u-diaeresis < v");
    CHECK(utf8_cmp_tr("a", "B") < 0 && utf8_cmp_tr("abc", "abc") == 0 && utf8_cmp_tr("ab", "abc") < 0, "plain order");
    /* terminal slots round trip */
    static const uint32_t slotcps[] = { 0x11F, 0x11E, 0x15F, 0x15E, 0x131, 0x130, 0xC2, 0xCE, 0xDB, 0x20AC, 0x20BA };
    for (unsigned i = 0; i < sizeof slotcps / sizeof slotcps[0]; i++) {
        uint8_t cell = term_slot_for_cp(slotcps[i]);
        CHECK(cell && term_cp_for_slot(cell) == slotcps[i], "terminal slot round trip");
    }
    if (bad) test_fail("UTF-8 decode/encode, Turkish case folding and collation", detail);
    else test_pass("UTF-8 decode/encode, Turkish case folding and collation");
}

static void test_keyboard_layouts(void) {
    char detail[160] = "";
    int bad = 0;
    /* every key of US, Turkish Q and Turkish F against the xkeyboard-config reference */
    for (unsigned i = 0; i < sizeof kbd_ref / sizeof kbd_ref[0]; i++) {
        int L = kbd_ref[i].layout, sc = kbd_ref[i].sc;
        if (sc >= 0x47 && sc <= 0x53 && sc != 0x4A && sc != 0x4E)
            continue;                                   /* keypad: covered below */
        if (kbd_translate(L, sc, false, false, false, true) != kbd_ref[i].lvl[0] ||
            kbd_translate(L, sc, true, false, false, true) != kbd_ref[i].lvl[1] ||
            kbd_translate(L, sc, false, true, false, true) != kbd_ref[i].lvl[2] ||
            kbd_translate(L, sc, true, true, false, true) != kbd_ref[i].lvl[3]) {
            snprintf(detail, sizeof detail, "layout %d key %02x differs from the reference", L, sc);
            bad++;
        }
        uint32_t withcaps = kbd_translate(L, sc, false, false, true, true);
        uint32_t expect = kbd_ref[i].caps ? kbd_ref[i].lvl[1] : kbd_ref[i].lvl[0];
        if (withcaps != expect) {
            snprintf(detail, sizeof detail, "layout %d key %02x: Caps Lock level", L, sc);
            bad++;
        }
    }
    /* Turkish case rules and the AltGr set on Turkish Q (key 0x17 = I, 0x28 = i) */
    CHECK(kbd_translate(LAYOUT_TRQ, 0x17, false, false, false, true) == 0x131, "Q: dotless i on the I key");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x17, true, false, false, true) == 'I', "Q: Shift+dotless i = I");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x17, false, false, true, true) == 'I', "Q: Caps+dotless i = I");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x28, false, false, false, true) == 'i', "Q: i with dot");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x28, true, false, false, true) == 0x130, "Q: Shift+i = I-dot");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x28, false, false, true, true) == 0x130, "Q: Caps+i = I-dot");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x10, false, true, false, true) == '@', "Q: AltGr+Q = @");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x12, false, true, false, true) == 0x20AC, "Q: AltGr+E = euro");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x14, false, true, false, true) == 0x20BA, "Q: AltGr+T = lira");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x1A, false, false, false, true) == 0x11F && kbd_translate(LAYOUT_TRQ, 0x1A, true, false, false, true) == 0x11E, "Q: g-breve");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x1B, false, false, false, true) == 0xFC && kbd_translate(LAYOUT_TRQ, 0x1B, true, false, false, true) == 0xDC, "Q: u-diaeresis");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x27, false, false, false, true) == 0x15F && kbd_translate(LAYOUT_TRQ, 0x27, true, false, false, true) == 0x15E, "Q: s-cedilla");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x33, false, false, false, true) == 0xF6 && kbd_translate(LAYOUT_TRQ, 0x34, true, false, false, true) == 0xC7, "Q: o-diaeresis, C-cedilla");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x56, false, false, false, true) == '<' && kbd_translate(LAYOUT_TRQ, 0x56, true, false, false, true) == '>' &&
          kbd_translate(LAYOUT_TRQ, 0x56, false, true, false, true) == '|', "Q: extra ISO key < > |");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x53, false, false, false, true) == ',' && kbd_translate(LAYOUT_TRQ, 0x4F, false, false, false, true) == '1', "Q: numpad");
    CHECK(kbd_translate(LAYOUT_TRQ, 0x4F, false, false, false, false) == 0, "numpad with Num Lock off gives no character");
    /* Turkish F */
    CHECK(kbd_translate(LAYOUT_TRF, 0x10, false, false, false, true) == 'f' && kbd_translate(LAYOUT_TRF, 0x11, false, false, false, true) == 'g', "F: top row f g");
    CHECK(kbd_translate(LAYOUT_TRF, 0x12, false, false, false, true) == 0x11F, "F: g-breve");
    CHECK(kbd_translate(LAYOUT_TRF, 0x13, false, false, false, true) == 0x131 && kbd_translate(LAYOUT_TRF, 0x13, true, false, false, true) == 'I', "F: dotless i, Shift = I");
    CHECK(kbd_translate(LAYOUT_TRF, 0x1F, true, false, false, true) == 0x130 && kbd_translate(LAYOUT_TRF, 0x1F, false, false, true, true) == 0x130, "F: i, Shift/Caps = I-dot");
    CHECK(kbd_translate(LAYOUT_TRF, 0x10, false, true, false, true) == '@' && kbd_translate(LAYOUT_TRF, 0x20, false, true, false, true) == 0x20AC, "F: AltGr+F = @, AltGr+E = euro");
    CHECK(kbd_translate(LAYOUT_TRF, 0x23, false, true, false, true) == 0x20BA, "F: AltGr+T = lira");
    CHECK(kbd_translate(LAYOUT_TRF, 0x56, false, false, false, true) == '<', "F: extra ISO key");
    /* US */
    CHECK(kbd_translate(LAYOUT_US, 0x10, false, false, false, true) == 'q' && kbd_translate(LAYOUT_US, 0x10, true, false, false, true) == 'Q' &&
          kbd_translate(LAYOUT_US, 0x10, false, false, true, true) == 'Q' && kbd_translate(LAYOUT_US, 0x02, true, false, true, true) == '!', "US letters and Caps Lock");
    /* reverse lookup used by the Wayland bridge */
    int lv = -1;
    CHECK(kbd_reverse(LAYOUT_TRQ, 0x11F, &lv) == 0x1A && lv == 0, "reverse g-breve");
    CHECK(kbd_reverse(LAYOUT_TRQ, 0x130, &lv) == 0x28 && lv == 1, "reverse I-dot");
    CHECK(kbd_reverse(LAYOUT_TRQ, '@', &lv) == 0x10 && lv == 2, "reverse @ (AltGr)");
    CHECK(kbd_reverse(LAYOUT_TRF, 0x20BA, &lv) == 0x23 && lv == 2, "reverse lira (F)");
    CHECK(kbd_reverse(LAYOUT_US, 0x11F, &lv) < 0, "reverse of a missing character");
    CHECK(kbd_layout_parse("us") == LAYOUT_US && kbd_layout_parse("tr") == LAYOUT_TRQ && kbd_layout_parse("trq") == LAYOUT_TRQ &&
          kbd_layout_parse("trf") == LAYOUT_TRF && kbd_layout_parse("xx") < 0, "layout names");
    if (bad) test_fail("keyboard layouts US / Turkish Q / Turkish F", detail);
    else test_pass("keyboard layouts US / Turkish Q / Turkish F");
}

static void test_utf8_filenames(void) {
    /* g-breve s-cedilla dotless-i I-dot c-cedilla o-diaeresis u-diaeresis */
    const char *a = "/tmp/\xC4\x9F\xC5\x9F\xC4\xB1\xC4\xB0\xC3\xA7\xC3\xB6\xC3\xBC.txt";
    const char *b = "/tmp/\xC4\xB0\xC5\x9Fyeri.txt";
    unlink(a);
    unlink(b);
    int fd = open(a, O_CREAT | O_WRONLY | O_TRUNC, 0666);
    if (fd < 0) { test_fail("UTF-8 file names", "create failed"); return; }
    (void)write(fd, "x", 1);
    close(fd);
    bool listed = false;
    DIR *d = opendir("/tmp");
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL)
        if (strcmp(e->d_name, a + 5) == 0)
            listed = true;
    if (d) closedir(d);
    if (!listed) { unlink(a); test_fail("UTF-8 file names", "name not listed intact"); return; }
    if (rename(a, b) != 0) { unlink(a); test_fail("UTF-8 file names", "rename failed"); return; }
    struct stat st;
    if (stat(b, &st) != 0 || stat(a, &st) == 0) { unlink(b); test_fail("UTF-8 file names", "stat after rename"); return; }
    if (unlink(b) != 0 || stat(b, &st) == 0) { test_fail("UTF-8 file names", "unlink failed"); return; }
    test_pass("UTF-8 file names: create, list, rename, delete");
}

static void test_hwcompat(void) {
    static char buf[8192];
    int fd = open("/proc/hwcompat", O_RDONLY);
    if (fd < 0) { test_fail("universal hardware compatibility db", "/proc/hwcompat missing"); return; }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) { test_fail("universal hardware compatibility db", "/proc/hwcompat empty"); return; }
    buf[n] = '\0';
    if (!strstr(buf, "[Ethernet: 30 targets]") || !strstr(buf, "[Wi-Fi: 30 targets]") ||
        !strstr(buf, "AR9285") || !strstr(buf, "AX201")) {
        test_fail("universal hardware compatibility db", "missing target sections or verified models");
        return;
    }
    int gfd = open("/proc/gpu", O_RDONLY);
    if (gfd < 0) { test_fail("universal hardware compatibility db", "/proc/gpu missing"); return; }
    ssize_t gn = read(gfd, buf, sizeof(buf) - 1);
    close(gfd);
    if (gn <= 0) { test_fail("universal hardware compatibility db", "/proc/gpu empty"); return; }
    buf[gn] = '\0';
    if (!strstr(buf, "active_framebuffer:") || !strstr(buf, "hybrid_graphics:")) {
        test_fail("universal hardware compatibility db", "/proc/gpu malformed");
        return;
    }
    int tfd = open("/proc/touchpad", O_RDONLY);
    if (tfd < 0) { test_fail("universal hardware compatibility db", "/proc/touchpad missing"); return; }
    close(tfd);
    int bfd = open("/proc/bluetooth", O_RDONLY);
    if (bfd < 0) { test_fail("universal hardware compatibility db", "/proc/bluetooth missing"); return; }
    ssize_t bn = read(bfd, buf, sizeof(buf) - 1);
    close(bfd);
    if (bn <= 0) { test_fail("universal hardware compatibility db", "/proc/bluetooth empty"); return; }
    buf[bn] = '\0';
    if (!strstr(buf, "Monis Bluetooth HCI Subsystem") || !strstr(buf, "Supported USB/M.2 Models : 30")) {
        test_fail("universal hardware compatibility db", "/proc/bluetooth malformed");
        return;
    }
    if (run_prog("/bin/btctl", 5000) != 0) {
        test_fail("universal hardware compatibility db", "/bin/btctl failed");
        return;
    }
    test_pass("universal hardware compatibility db (/proc/hwcompat, /proc/gpu, /proc/touchpad, /proc/bluetooth)");
}

/*
 * 25. Windows Compatibility Layer (WCL) PE32+ x64 loader, IAT thunking, TEB (%gs:0x30), and Win32 APIs (WP-306)
 */
static void test_wcl(void) {
    char buf[1024];
    int wfd = open("/proc/wcl", O_RDONLY);
    if (wfd < 0) {
        test_fail("WCL PE32+ x64 execution", "/proc/wcl missing");
        return;
    }
    ssize_t wn = read(wfd, buf, sizeof(buf) - 1);
    close(wfd);
    if (wn <= 0) {
        test_fail("WCL PE32+ x64 execution", "/proc/wcl empty");
        return;
    }
    buf[wn] = '\0';
    if (!strstr(buf, "PERS_WINDOWS") || !strstr(buf, "KERNEL32.dll")) {
        test_fail("WCL PE32+ x64 execution", "/proc/wcl malformed");
        return;
    }

    /* Build a minimal 1024-byte 64-bit Windows PE32+ executable (/tmp/winhello.exe)
     * that verifies %gs:0x30 (TEB->Self) and calls KERNEL32.dll!GetStdHandle,
     * KERNEL32.dll!WriteFile, and KERNEL32.dll!ExitProcess(42). */
    uint8_t pe[1024];
    memset(pe, 0, sizeof(pe));

    /* DOS Header at 0x00 */
    pe[0] = 'M';
    pe[1] = 'Z';
    *(uint32_t *)(pe + 0x3C) = 0x40;                        /* e_lfanew = 0x40 */

    /* NT Headers64 at 0x40 */
    *(uint32_t *)(pe + 0x40) = 0x00004550U;                 /* "PE\0\0" */
    *(uint16_t *)(pe + 0x44) = 0x8664U;                     /* Machine = IMAGE_FILE_MACHINE_AMD64 */
    *(uint16_t *)(pe + 0x46) = 1;                           /* NumberOfSections = 1 */
    *(uint16_t *)(pe + 0x54) = 240;                         /* SizeOfOptionalHeader = 240 */
    *(uint16_t *)(pe + 0x56) = 0x0022U;                     /* EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE */

    /* OptionalHeader64 at 0x58 (240 bytes -> ends at 0x148) */
    uint8_t *opt = pe + 0x58;
    *(uint16_t *)(opt + 0x00) = 0x020BU;                    /* PE32+ Magic */
    *(uint32_t *)(opt + 0x10) = 0x1000U;                    /* AddressOfEntryPoint = 0x1000 */
    *(uint32_t *)(opt + 0x14) = 0x1000U;                    /* BaseOfCode = 0x1000 */
    *(uint64_t *)(opt + 0x18) = 0x0000000140000000ULL;      /* ImageBase */
    *(uint32_t *)(opt + 0x20) = 0x1000U;                    /* SectionAlignment */
    *(uint32_t *)(opt + 0x24) = 0x0200U;                    /* FileAlignment */
    *(uint32_t *)(opt + 0x38) = 0x2000U;                    /* SizeOfImage = 8 KiB */
    *(uint32_t *)(opt + 0x3C) = 0x0200U;                    /* SizeOfHeaders = 512 B */
    *(uint16_t *)(opt + 0x44) = 3;                          /* IMAGE_SUBSYSTEM_WINDOWS_CUI */
    *(uint32_t *)(opt + 0x6C) = 16;                         /* NumberOfRvaAndSizes = 16 */
    /* DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT (1)] at opt + 0x70 + 8 = opt + 0x78 */
    *(uint32_t *)(opt + 0x78) = 0x1100U;                    /* Import Directory RVA */
    *(uint32_t *)(opt + 0x7C) = 40U;                        /* Import Directory Size (2 descriptors) */

    /* Section Header [0] at 0x148 (40 bytes) */
    uint8_t *sh = pe + 0x148;
    memcpy(sh, ".text\0\0\0", 8);
    *(uint32_t *)(sh + 0x08) = 0x0200U;                     /* VirtualSize */
    *(uint32_t *)(sh + 0x0C) = 0x1000U;                     /* VirtualAddress = 0x1000 */
    *(uint32_t *)(sh + 0x10) = 0x0200U;                     /* SizeOfRawData = 512 B */
    *(uint32_t *)(sh + 0x14) = 0x0200U;                     /* PointerToRawData = 0x200 */
    *(uint32_t *)(sh + 0x24) = 0xE0000020U;                 /* CODE | EXECUTE | READ | WRITE */

    /* Section .text raw data at file offset 0x200 -> maps to RVA 0x1000 */
    static const uint8_t code[] = {
        0x48, 0x83, 0xEC, 0x28,                                                 /* sub rsp, 0x28 */
        0x65, 0x48, 0x8B, 0x04, 0x25, 0x30, 0x00, 0x00, 0x00,                   /* mov rax, gs:[0x30] */
        0x48, 0xB9, 0x00, 0x00, 0x00, 0xD0, 0xFF, 0x7F, 0x00, 0x00,             /* mov rcx, 0x7FFFD0000000 */
        0x48, 0x39, 0xC8,                                                       /* cmp rax, rcx */
        0x74, 0x0B,                                                             /* je +11 (0x1027) */
        0xB9, 0x63, 0x00, 0x00, 0x00,                                           /* mov ecx, 99 */
        0xFF, 0x15, 0x39, 0x01, 0x00, 0x00,                                     /* call [IAT_ExitProcess] */
        0xB9, 0xF5, 0xFF, 0xFF, 0xFF,                                           /* mov ecx, -11 */
        0xFF, 0x15, 0x1E, 0x01, 0x00, 0x00,                                     /* call [IAT_GetStdHandle] */
        0x48, 0x89, 0xC1,                                                       /* mov rcx, rax */
        0x48, 0x8D, 0x15, 0x84, 0x01, 0x00, 0x00,                               /* lea rdx, [msg] */
        0x41, 0xB8, 0x0C, 0x00, 0x00, 0x00,                                     /* mov r8d, 12 */
        0x45, 0x31, 0xC9,                                                       /* xor r9d, r9d */
        0xFF, 0x15, 0x0D, 0x01, 0x00, 0x00,                                     /* call [IAT_WriteFile] */
        0xB9, 0x2A, 0x00, 0x00, 0x00,                                           /* mov ecx, 42 */
        0xFF, 0x15, 0x0A, 0x01, 0x00, 0x00,                                     /* call [IAT_ExitProcess] */
        0xCC
    };
    memcpy(pe + 0x200, code, sizeof(code));

    /* Import Descriptor [0] at RVA 0x1100 (file offset 0x300) */
    uint8_t *imp = pe + 0x300;
    *(uint32_t *)(imp + 0x00) = 0x1128U;                    /* OriginalFirstThunk (ILT RVA) */
    *(uint32_t *)(imp + 0x0C) = 0x1180U;                    /* Name RVA ("KERNEL32.dll") */
    *(uint32_t *)(imp + 0x10) = 0x1150U;                    /* FirstThunk (IAT RVA) */

    /* ILT at RVA 0x1128 (file offset 0x328) & IAT at RVA 0x1150 (file offset 0x350) */
    *(uint64_t *)(pe + 0x328) = 0x1190ULL;                  /* GetStdHandle Hint/Name RVA */
    *(uint64_t *)(pe + 0x330) = 0x11A0ULL;                  /* WriteFile Hint/Name RVA */
    *(uint64_t *)(pe + 0x338) = 0x11B0ULL;                  /* ExitProcess Hint/Name RVA */
    *(uint64_t *)(pe + 0x350) = 0x1190ULL;
    *(uint64_t *)(pe + 0x358) = 0x11A0ULL;
    *(uint64_t *)(pe + 0x360) = 0x11B0ULL;

    /* DLL Name & IMAGE_IMPORT_BY_NAME entries */
    memcpy(pe + 0x380, "KERNEL32.dll", 13);
    memcpy(pe + 0x392, "GetStdHandle", 13);
    memcpy(pe + 0x3A2, "WriteFile", 10);
    memcpy(pe + 0x3B2, "ExitProcess", 12);
    memcpy(pe + 0x3C0, "WCL_PE64_OK\n", 12);

    const char *exe_path = "/tmp/winhello.exe";
    int fd = open(exe_path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0 || write(fd, pe, sizeof(pe)) != (ssize_t)sizeof(pe)) {
        if (fd >= 0) close(fd);
        test_fail("WCL PE32+ x64 execution", "failed to write /tmp/winhello.exe");
        return;
    }
    close(fd);

    int pfd[2];
    if (pipe(pfd) < 0) {
        unlink(exe_path);
        test_fail("WCL PE32+ x64 execution", "pipe failed");
        return;
    }

    int pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        close(pfd[1]);
        char *argv[] = { (char *)exe_path, NULL };
        execv(exe_path, argv);
        _exit(127);
    }
    close(pfd[1]);
    char out[64];
    memset(out, 0, sizeof(out));
    ssize_t rn = read(pfd[0], out, sizeof(out) - 1);
    close(pfd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    unlink(exe_path);

    int exit_code = (status > 255) ? WEXITSTATUS(status) : status;
    if (exit_code != 42 || rn != 12 || memcmp(out, "WCL_PE64_OK\n", 12) != 0) {
        char detail[96];
        snprintf(detail, sizeof(detail), "exit_code=%d (raw=%d) rn=%zd", exit_code, status, rn);
        test_fail("WCL PE32+ x64 execution", detail);
        return;
    }
    if (run_prog_arg("/bin/wclctl", "--selftest", 5000) != 0) {
        test_fail("WCL PE32+ x64 execution", "/bin/wclctl --selftest Stage 2 PE32+ failed");
        return;
    }
    test_pass("WCL PE32+ x64 execution (winhello.exe + wcl_stage2.exe: KERNEL32/USER32 IAT, TEB/TLS, CreateFileA)");
}

/*
 * 26. Status Rail & UI Polish (WP-315):
 * Silent Wi-Fi state changes, dynamic sound/speaker, battery management (/proc/battery),
 * and compact rail clock/date formatting (WINCTL_DATE_FORMAT).
 */
static void test_status_rail_ui_polish(void) {
    /* 1. Battery management /proc/battery */
    int bfd = open("/proc/battery", O_RDONLY);
    if (bfd < 0) {
        test_fail("status rail & UI polish", "/proc/battery missing");
        return;
    }
    char buf[256];
    ssize_t bn = read(bfd, buf, sizeof(buf) - 1);
    close(bfd);
    if (bn <= 0) {
        test_fail("status rail & UI polish", "/proc/battery empty");
        return;
    }
    buf[bn] = '\0';
    if (!strstr(buf, "present:") || !strstr(buf, "charging:") || !strstr(buf, "percent:")) {
        test_fail("status rail & UI polish", "/proc/battery malformed");
        return;
    }

    /* 2. WINCTL_DATE_FORMAT validation */
    int r0 = sys_win_ctl(0, WINCTL_DATE_FORMAT, DATE_FMT_MDY);
    int r1 = sys_win_ctl(0, WINCTL_DATE_FORMAT, DATE_FMT_DMY);
    int r2 = sys_win_ctl(0, WINCTL_DATE_FORMAT, DATE_FMT_YMD);
    int r_inv = sys_win_ctl(0, WINCTL_DATE_FORMAT, 99);
    int err_inv = errno;
    if (r0 == 0) {
        if (r1 != 0 || r2 != 0 || r_inv != -1 || err_inv != EINVAL) {
            test_fail("status rail & UI polish", "WINCTL_DATE_FORMAT validation failed");
            return;
        }
    } else if (r0 == -1 && errno != ENODEV) {
        test_fail("status rail & UI polish", "WINCTL_DATE_FORMAT unexpected error");
        return;
    }

    /* 3. Silent Wi-Fi status sanity */
    struct wifi_status wst;
    memset(&wst, 0, sizeof(wst));
    int wrc = wifi(WIFI_STATUS, &wst, 1);
    if (wrc == 0) {
        if (wst.state > WIFI_S_CONNECTED) {
            test_fail("status rail & UI polish", "wifi state out of range");
            return;
        }
    }

    test_pass("status rail & UI polish (silent Wi-Fi, battery /proc/battery, WINCTL_DATE_FORMAT)");
}

/*
 * 27. Universal Display Engine, EDID 1.3/1.4 Parser, and Refresh Clamping (WP-316)
 */
static void selftest_make_edid(uint8_t *block, const char *mfg, const char *name,
                               uint16_t width, uint16_t height, uint32_t hz, uint32_t pclk_khz,
                               uint8_t min_v, uint8_t max_v)
{
    (void)hz;
    memset(block, 0, EDID_BLOCK_SIZE);
    /* Magic Header: 00 FF FF FF FF FF FF 00 */
    block[0] = 0x00;
    block[1] = 0xFF; block[2] = 0xFF; block[3] = 0xFF;
    block[4] = 0xFF; block[5] = 0xFF; block[6] = 0xFF;
    block[7] = 0x00;

    /* 3-char EISA manufacturer ID */
    char c1 = mfg[0] ? mfg[0] : 'A';
    char c2 = mfg[1] ? mfg[1] : 'A';
    char c3 = mfg[2] ? mfg[2] : 'A';
    uint16_t mfg_code = (uint16_t)(((c1 - 'A' + 1) & 0x1F) << 10) |
                        (uint16_t)(((c2 - 'A' + 1) & 0x1F) << 5) |
                        (uint16_t)((c3 - 'A' + 1) & 0x1F);
    block[8] = (uint8_t)(mfg_code >> 8);
    block[9] = (uint8_t)(mfg_code & 0xFF);
    block[10] = 0x01; block[11] = 0x10;
    block[12] = 0x01; block[13] = 0x02; block[14] = 0x03; block[15] = 0x04;
    block[16] = 20; block[17] = 30; /* Year 2020 */
    block[18] = 1; block[19] = 4;   /* EDID 1.4 */

    block[20] = 0xA5; block[21] = 53; block[22] = 30; block[23] = 120; block[24] = 0x0E;

    /* Detailed Timing Descriptor (Offset 54) */
    uint8_t *dtd = block + 54;
    uint16_t pclk_10k = (uint16_t)(pclk_khz / 10);
    dtd[0] = (uint8_t)(pclk_10k & 0xFF);
    dtd[1] = (uint8_t)(pclk_10k >> 8);

    uint16_t h_blank = (uint16_t)(width * 14 / 100);
    uint16_t v_blank = (uint16_t)(height * 4 / 100);
    if (width == 1920) { h_blank = 280; v_blank = 45; }
    if (width == 3840) { h_blank = 560; v_blank = 90; }

    dtd[2] = (uint8_t)(width & 0xFF);
    dtd[3] = (uint8_t)(h_blank & 0xFF);
    dtd[4] = (uint8_t)(((width >> 8) << 4) | (h_blank >> 8));
    dtd[5] = (uint8_t)(height & 0xFF);
    dtd[6] = (uint8_t)(v_blank & 0xFF);
    dtd[7] = (uint8_t)(((height >> 8) << 4) | (v_blank >> 8));
    dtd[8] = 88;
    dtd[9] = 44;
    dtd[10] = 0x45;
    dtd[11] = 0x00;
    dtd[12] = 0x20; dtd[13] = 0x12; dtd[14] = 0x21;
    dtd[17] = 0x1E;

    /* Monitor Name Tag 0xFC (Offset 72) */
    uint8_t *nd = block + 72;
    nd[0] = 0; nd[1] = 0; nd[2] = 0; nd[3] = 0xFC; nd[4] = 0;
    int nlen = 0;
    while (name[nlen] && nlen < 12) {
        nd[5 + nlen] = (uint8_t)name[nlen];
        nlen++;
    }
    nd[5 + nlen++] = 0x0A;
    while (nlen < 13)
        nd[5 + nlen++] = 0x20;

    /* Range Limits Tag 0xFD (Offset 90) */
    uint8_t *rd = block + 90;
    rd[0] = 0; rd[1] = 0; rd[2] = 0; rd[3] = 0xFD; rd[4] = 0;
    rd[5] = min_v;
    rd[6] = max_v;
    rd[7] = 30;
    rd[8] = 135;
    rd[9] = (uint8_t)((pclk_khz + 9999) / 10000);

    /* Modulo 256 checksum */
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++)
        sum += block[i];
    block[127] = (uint8_t)(256 - sum);
}

static void test_edid_and_display(void) {
    /* 1. 1080p 60Hz EDID (DELL P2419H) */
    uint8_t edid_1080p[EDID_BLOCK_SIZE];
    selftest_make_edid(edid_1080p, "DEL", "DELL P2419H", 1920, 1080, 60, 148500, 56, 76);

    struct edid_info info1080;
    int r = edid_parse(edid_1080p, sizeof(edid_1080p), &info1080);
    if (r != 0 || !info1080.valid) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "failed to parse 1080p EDID");
        return;
    }
    if (strcmp(info1080.mfg_id, "DEL") != 0) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "mfg_id mismatch for 1080p (expected DEL)");
        return;
    }
    if (strcmp(info1080.monitor_name, "DELL P2419H") != 0) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "monitor_name mismatch for 1080p (expected DELL P2419H)");
        return;
    }
    if (info1080.preferred_timing.h_active != 1920 || info1080.preferred_timing.v_active != 1080) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "preferred timing resolution mismatch (expected 1920x1080)");
        return;
    }
    if (info1080.preferred_timing.refresh_rate != 60) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "refresh rate calculation mismatch (expected 60 Hz)");
        return;
    }
    if (!info1080.range_limits.present || info1080.range_limits.min_v_rate_hz != 56 || info1080.range_limits.max_v_rate_hz != 76) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "range limits descriptor mismatch");
        return;
    }

    /* 2. 4K 60Hz EDID (LG Ultra HD) */
    uint8_t edid_4k[EDID_BLOCK_SIZE];
    selftest_make_edid(edid_4k, "GSM", "LG Ultra HD", 3840, 2160, 60, 594000, 48, 60);

    struct edid_info info4k;
    r = edid_parse(edid_4k, sizeof(edid_4k), &info4k);
    if (r != 0 || !info4k.valid) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "failed to parse 4K EDID");
        return;
    }
    if (strcmp(info4k.mfg_id, "GSM") != 0) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "mfg_id mismatch for 4K (expected GSM)");
        return;
    }
    if (strcmp(info4k.monitor_name, "LG Ultra HD") != 0) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "monitor_name mismatch for 4K (expected LG Ultra HD)");
        return;
    }
    if (info4k.preferred_timing.h_active != 3840 || info4k.preferred_timing.v_active != 2160) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "4K resolution mismatch (expected 3840x2160)");
        return;
    }
    if (info4k.preferred_timing.refresh_rate != 60) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "4K refresh rate mismatch (expected 60 Hz)");
        return;
    }

    /* 3. Anti-Dizziness Refresh Rate Clamping Logic (120/144 Hz PC + 60 Hz TV -> 60 Hz) */
    if (display_manager_clamp_hz(120, 60) != 60 ||
        display_manager_clamp_hz(144, 60) != 60 ||
        display_manager_clamp_hz(60, 60) != 60 ||
        display_manager_clamp_hz(60, 120) != 60 ||
        display_manager_clamp_hz(120, 0) != 120 ||
        display_manager_clamp_hz(0, 60) != 60) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "display_manager_clamp_hz failed");
        return;
    }

    /* 4. Check /proc/displays */
    char buf[4096];
    int dfd = open("/proc/displays", O_RDONLY);
    if (dfd < 0) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "/proc/displays missing");
        return;
    }
    ssize_t dn = read(dfd, buf, sizeof(buf) - 1);
    close(dfd);
    if (dn <= 0) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "/proc/displays empty");
        return;
    }
    buf[dn] = '\0';
    if (!strstr(buf, "connected_displays:") ||
        !strstr(buf, "INTERNAL (eDP)") ||
        !strstr(buf, "HDMI-1") ||
        !strstr(buf, "anti_dizziness_clamping: engaged") ||
        !strstr(buf, "active_clamp=60 Hz")) {
        test_fail("EDID 1.3/1.4 parser & refresh rate clamping", "/proc/displays missing required fields");
        return;
    }

    test_pass("EDID 1.3/1.4 parser, refresh clamping (120Hz/60Hz), and /proc/displays");
}

/*
 * 28. Wireless Display Streaming over Wi-Fi (WP-316)
 */
static void test_wireless_cast(void) {
    char buf[4096];
    int cfd = open("/proc/cast", O_RDONLY);
    if (cfd < 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "/proc/cast missing");
        return;
    }
    ssize_t cn = read(cfd, buf, sizeof(buf) - 1);
    close(cfd);
    if (cn <= 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "/proc/cast empty");
        return;
    }
    buf[cn] = '\0';
    if (!strstr(buf, "clamped_fps    : 60") ||
        !strstr(buf, "discovered_tvs : 3") ||
        !strstr(buf, "LG OLED Smart TV") ||
        !strstr(buf, "Samsung QLED 4K") ||
        !strstr(buf, "Sony Bravia XR")) {
        test_fail("Wireless Display Streaming over Wi-Fi", "/proc/cast initial telemetry malformed");
        return;
    }

    /* 1. Test CLI: /bin/cast status */
    char *argv_status[] = { "/bin/cast", "status", NULL };
    if (run_prog_argv("/bin/cast", argv_status, 5000) != 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "/bin/cast status failed");
        return;
    }

    /* 2. Test CLI: /bin/cast start 192.168.1.150 7236 */
    char *argv_start[] = { "/bin/cast", "start", "192.168.1.150", "7236", NULL };
    if (run_prog_argv("/bin/cast", argv_start, 5000) != 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "/bin/cast start failed");
        return;
    }

    /* Check /proc/cast while streaming */
    cfd = open("/proc/cast", O_RDONLY);
    if (cfd < 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "re-open /proc/cast failed");
        return;
    }
    cn = read(cfd, buf, sizeof(buf) - 1);
    close(cfd);
    if (cn <= 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "read streaming /proc/cast failed");
        return;
    }
    buf[cn] = '\0';
    if (!strstr(buf, "state          : Streaming") ||
        !strstr(buf, "target_ip      : 192.168.1.150:7236") ||
        !strstr(buf, "packets_sent   :") ||
        !strstr(buf, "bytes_streamed :")) {
        test_fail("Wireless Display Streaming over Wi-Fi", "streaming telemetry in /proc/cast invalid");
        return;
    }

    /* 3. Test CLI: /bin/cast stop */
    char *argv_stop[] = { "/bin/cast", "stop", NULL };
    if (run_prog_argv("/bin/cast", argv_stop, 5000) != 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "/bin/cast stop failed");
        return;
    }

    /* Verify /proc/cast returned to Idle */
    cfd = open("/proc/cast", O_RDONLY);
    if (cfd < 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "re-open /proc/cast after stop failed");
        return;
    }
    cn = read(cfd, buf, sizeof(buf) - 1);
    close(cfd);
    if (cn <= 0) {
        test_fail("Wireless Display Streaming over Wi-Fi", "read /proc/cast after stop failed");
        return;
    }
    buf[cn] = '\0';
    if (!strstr(buf, "state          : Idle")) {
        test_fail("Wireless Display Streaming over Wi-Fi", "/proc/cast did not return to Idle");
        return;
    }

    test_pass("Wireless Display Streaming over Wi-Fi (SSDP/mDNS discovery, 60 FPS clamp, /bin/cast, /proc/cast)");
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    test_string();
    test_utf8_turkish();
    test_keyboard_layouts();
    test_utf8_filenames();
    test_snprintf();
    test_malloc_stress();
    test_file_io();
    test_directories();
    test_getcwd_chdir();
    test_fork_waitpid();
    test_pipe();
    test_dup2();
    test_execv_true_false();
    test_execv_enoent();
    test_kill_sigkill();
    test_divide_by_zero();
    test_null_pointer_write();
    test_sbrk();
    test_msleep();
    test_sysinfo();
    test_proclist();
    test_uname();
    test_dev_null();
    test_dev_zero();
    test_open_enoent();
    test_smp();
    test_linux_gs_tls();
    test_smp_stress();
    test_smp_frontier();
    test_hwcompat();
    test_wcl();
    test_status_rail_ui_polish();
    test_edid_and_display();
    test_wireless_cast();

    /* DRM / GPU subsystem verification (/proc/dri + /dev/dri/card0) */
    {
        int dfd = open("/proc/dri", O_RDONLY);
        char dbuf[512];
        ssize_t dn = (dfd >= 0) ? read(dfd, dbuf, sizeof(dbuf) - 1) : -1;
        if (dfd >= 0) close(dfd);
        struct stat dst;
        if (dn > 0) {
            dbuf[dn] = '\0';
            if (strstr(dbuf, "Monis DRM/KMS Subsystem") && stat("/dev/dri/card0", &dst) == 0)
                test_pass("DRM/KMS /dev/dri/card0 and /proc/dri");
            else
                test_fail("DRM/KMS /dev/dri/card0 and /proc/dri", "missing DRM header or card0 node");
        } else {
            test_fail("DRM/KMS /dev/dri/card0 and /proc/dri", "cannot read /proc/dri");
        }

        int drm_rc = run_prog("/linux/bin/drmtest", 15000);
        if (drm_rc == 0) {
            test_pass("Linux DRM/KMS ioctl + GEM dumb mmap + page_flip (drmtest)");
        } else {
            char d[48];
            snprintf(d, sizeof d, "drmtest exit status %d", drm_rc);
            test_fail("Linux DRM/KMS ioctl + GEM dumb mmap + page_flip (drmtest)", d);
        }
    }

    if (g_fail == 0) {
        printf("SELFTEST: ALL PASSED\n");
        fflush(stdout);
        return 0;
    } else {
        printf("SELFTEST: %d FAILED\n", g_fail);
        fflush(stdout);
        return 1;
    }
}
