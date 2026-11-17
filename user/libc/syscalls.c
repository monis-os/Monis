/* System call wrappers and the small POSIX-ish layer on top of them. */
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <signal.h>
#include <time.h>
#include <assert.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/select.h>
#include <locale.h>
#include <monis.h>

int errno;

static inline int64_t syscall5(int64_t n, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    register uint64_t r10 __asm__("r10") = d;
    register uint64_t r8 __asm__("r8") = e;
    int64_t ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8)
                     : "memory");
    return ret;
}

#define SC0(n)             syscall5((n), 0, 0, 0, 0, 0)
#define SC1(n, a)          syscall5((n), (uint64_t)(a), 0, 0, 0, 0)
#define SC2(n, a, b)       syscall5((n), (uint64_t)(a), (uint64_t)(b), 0, 0, 0)
#define SC3(n, a, b, c)    syscall5((n), (uint64_t)(a), (uint64_t)(b), (uint64_t)(c), 0, 0)
#define SC4(n, a, b, c, d) syscall5((n), (uint64_t)(a), (uint64_t)(b), (uint64_t)(c), (uint64_t)(d), 0)
#define SC5(n, a, b, c, d, e) syscall5((n), (uint64_t)(a), (uint64_t)(b), (uint64_t)(c), (uint64_t)(d), (uint64_t)(e))

static int64_t check(int64_t r)
{
    if (r < 0 && r > -4096) {
        errno = (int)-r;
        return -1;
    }
    return r;
}

ssize_t read(int fd, void *buf, size_t n)         { return check(SC3(SYS_READ, fd, buf, n)); }
ssize_t write(int fd, const void *buf, size_t n)  { return check(SC3(SYS_WRITE, fd, buf, n)); }
int close(int fd)                                 { return (int)check(SC1(SYS_CLOSE, fd)); }
off_t lseek(int fd, off_t off, int whence)        { return check(SC3(SYS_LSEEK, fd, off, whence)); }
pid_t fork(void)                                  { return (pid_t)check(SC0(SYS_FORK)); }
pid_t getpid(void)                                { return (pid_t)SC0(SYS_GETPID); }
pid_t getppid(void)                               { return (pid_t)SC0(SYS_GETPPID); }
int setpgid(pid_t pid, pid_t pgid)                { return (int)check(SC2(SYS_SETPGID, pid, pgid)); }
int chdir(const char *path)                       { return (int)check(SC1(SYS_CHDIR, path)); }
int unlink(const char *path)                      { return (int)check(SC1(SYS_UNLINK, path)); }
int pipe(int fds[2])                              { return (int)check(SC1(SYS_PIPE, fds)); }
int dup(int fd)                                   { return (int)check(SC1(SYS_DUP, fd)); }
int dup2(int oldfd, int newfd)                    { return (int)check(SC2(SYS_DUP2, oldfd, newfd)); }
int stat(const char *path, struct stat *st)       { return (int)check(SC2(SYS_STAT, path, st)); }
int fstat(int fd, struct stat *st)                { return (int)check(SC2(SYS_FSTAT, fd, st)); }
int mkdir(const char *path, mode_t mode)          { (void)mode; return (int)check(SC1(SYS_MKDIR, path)); }
int kill(pid_t pid, int sig)                      { return (int)check(SC2(SYS_KILL, pid, sig)); }
int rename(const char *o, const char *n)          { return (int)check(SC2(SYS_RENAME, o, n)); }
int remove(const char *path)                      { return unlink(path); }
int uname(struct utsname *u)                      { return (int)check(SC1(SYS_UNAME, u)); }
int sysinfo(struct sysinfo *info)                 { return (int)check(SC1(SYS_SYSINFO, info)); }
int proclist(struct procinfo *buf, int max)       { return (int)check(SC2(SYS_PROCLIST, buf, max)); }
int64_t gettime(struct rtc_time *tm)              { return SC1(SYS_GETTIME, tm); }
int settime(int64_t epoch, uint32_t ntp_ip)       { return (int)check(SC2(SYS_SETTIME, epoch, ntp_ip)); }
int64_t tz_call(int op, long arg, long n)         { return SC3(SYS_TZ, op, arg, n); }
int64_t uptime_ms(void)                           { return SC0(SYS_UPTIME); }
int power(int cmd)                                { return (int)check(SC1(SYS_POWER, cmd)); }
int64_t klog_read(char *buf, uint64_t off, uint64_t n) { return check(SC3(SYS_KLOG, buf, off, n)); }
void yield(void)                                  { SC0(SYS_YIELD); }
int monis_sync(void)                              { return (int)check(SC0(SYS_SYNC)); }
int storage_info(struct storage_info *si)         { return (int)check(SC1(SYS_STORAGE, si)); }
int sys_win_create(const struct win_desc *d)      { return (int)check(SC1(SYS_WIN_CREATE, d)); }
int sys_win_present(int id, const struct win_blit *b) { return (int)check(SC2(SYS_WIN_PRESENT, id, b)); }
int sys_win_event(int id, struct win_event *ev, int timeout_ms)
{
    return (int)check(SC3(SYS_WIN_EVENT, id, ev, (int64_t)timeout_ms));
}
int sys_win_ctl(int id, int op, unsigned long arg) { return (int)check(SC3(SYS_WIN_CTL, id, op, arg)); }

int ioctl(int fd, unsigned long req, unsigned long arg)
{
    return (int)check(SC3(SYS_IOCTL, fd, req, arg));
}

int open(const char *path, int flags, ...)
{
    return (int)check(SC2(SYS_OPEN, path, flags));
}

int execv(const char *path, char *const argv[])
{
    return (int)check(SC2(SYS_EXEC, path, argv));
}

int execvp(const char *file, char *const argv[])
{
    if (strchr(file, '/'))
        return execv(file, argv);
    char path[PATH_MAX];
    snprintf(path, sizeof path, "/bin/%s", file);
    return execv(path, argv);
}

pid_t waitpid(pid_t pid, int *status, int options)
{
    return (pid_t)check(SC3(SYS_WAITPID, pid, status, options));
}

pid_t wait(int *status)
{
    return waitpid(-1, status, 0);
}

void *sbrk(intptr_t increment)
{
    int64_t r = SC1(SYS_SBRK, increment);
    if (r < 0 && r > -4096) {
        errno = (int)-r;
        return (void *)-1;
    }
    return (void *)r;
}

char *getcwd(char *buf, size_t size)
{
    return check(SC2(SYS_GETCWD, buf, size)) < 0 ? NULL : buf;
}

int rmdir(const char *path)
{
    struct stat st;
    if (stat(path, &st) < 0)
        return -1;
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    return unlink(path);
}

int msleep(unsigned int ms)
{
    return (int)check(SC1(SYS_SLEEP, ms));
}

unsigned int sleep(unsigned int seconds)
{
    msleep(seconds * 1000);
    return 0;
}

int usleep(unsigned int usec)
{
    return msleep((usec + 999) / 1000);
}

int isatty(int fd)
{
    if (SC3(SYS_IOCTL, fd, TIOCGMODE, 0) < 0) {
        errno = ENOTTY;
        return 0;
    }
    return 1;
}

int tty_getmode(void)
{
    return ioctl(0, TIOCGMODE, 0);
}

int tty_setmode(int mode)
{
    return ioctl(0, TIOCSMODE, (unsigned long)mode);
}

int tty_winsize(int *rows, int *cols)
{
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, (unsigned long)&ws) < 0) {
        *rows = 24;
        *cols = 80;
        return -1;
    }
    *rows = ws.ws_row;
    *cols = ws.ws_col;
    return 0;
}

void _exit(int code)
{
    SC1(SYS_EXIT, code);
    for (;;)
        ;
}

time_t time(time_t *t)
{
    time_t now = SC1(SYS_GETTIME, 0);
    if (t)
        *t = now;
    return now;
}

int clock_gettime(clockid_t clk_id, struct timespec *tp)
{
    if (!tp) {
        errno = EFAULT;
        return -1;
    }
    if (clk_id == CLOCK_MONOTONIC) {
        int64_t ms = uptime_ms();
        tp->tv_sec = ms / 1000;
        tp->tv_nsec = (ms % 1000) * 1000000L;
    } else {
        tp->tv_sec = SC1(SYS_GETTIME, 0);
        tp->tv_nsec = 0;
    }
    return 0;
}

ssize_t pread(int fd, void *buf, size_t n, off_t off)
{
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0)
        return -1;
    if (lseek(fd, off, SEEK_SET) < 0)
        return -1;
    ssize_t r = read(fd, buf, n);
    lseek(fd, saved, SEEK_SET);
    return r;
}

ssize_t pwrite(int fd, const void *buf, size_t n, off_t off)
{
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0)
        return -1;
    if (lseek(fd, off, SEEK_SET) < 0)
        return -1;
    ssize_t r = write(fd, buf, n);
    lseek(fd, saved, SEEK_SET);
    return r;
}

DIR *opendir(const char *path)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return NULL;
    DIR *d = malloc(sizeof *d);
    if (!d) {
        close(fd);
        errno = ENOMEM;
        return NULL;
    }
    d->fd = fd;
    return d;
}

struct dirent *readdir(DIR *d)
{
    int64_t r = SC2(SYS_READDIR, d->fd, &d->ent);
    if (r <= 0) {
        if (r < 0)
            errno = (int)-r;
        return NULL;
    }
    return &d->ent;
}

int closedir(DIR *d)
{
    int r = close(d->fd);
    free(d);
    return r;
}

int socket(int domain, int type, int protocol)
{
    return (int)check(SC3(SYS_SOCKET, domain, type, protocol));
}

int connect(int fd, const struct sockaddr_in *addr, socklen_t len)
{
    return (int)check(SC3(SYS_CONNECT, fd, addr, len));
}

int bind(int fd, const struct sockaddr_in *addr, socklen_t len)
{
    return (int)check(SC3(SYS_BIND, fd, addr, len));
}

ssize_t sendto(int fd, const void *buf, size_t n, int flags, const struct sockaddr_in *addr)
{
    return check(SC5(SYS_SENDTO, fd, buf, n, flags, addr));
}

ssize_t recvfrom(int fd, void *buf, size_t n, int flags, struct sockaddr_in *addr)
{
    return check(SC5(SYS_RECVFROM, fd, buf, n, flags, addr));
}

ssize_t send(int fd, const void *buf, size_t n, int flags)
{
    return sendto(fd, buf, n, flags, NULL);
}

ssize_t recv(int fd, void *buf, size_t n, int flags)
{
    return recvfrom(fd, buf, n, flags, NULL);
}

int sockopt(int fd, int opt, uint64_t value)
{
    return (int)check(SC3(SYS_SOCKOPT, fd, opt, value));
}

int netinfo(struct netinfo *ni)
{
    return (int)check(SC1(SYS_NETINFO, ni));
}

int wifi(int op, void *arg, int count)
{
    return (int)check(SC3(SYS_WIFI, op, arg, count));
}

int bt_sys(int op, void *arg, int count)
{
    return (int)check(SC3(SYS_BT, op, arg, count));
}

long audio(int op, long arg, long count)
{
    return (long)check(SC3(SYS_AUDIO, op, arg, count));
}

/* WP-228: sound_play("notify"): a Rail system sound by name (honours the Settings switch). */
static const char *const snd_names[SND_COUNT] = {
    "startup", "unlock", "lock", "notify", "error", "tick", "trash", "usb_in", "usb_out", "wifi", "shot", "lowbat",
    "boot_chime", "boot_whoosh",
    "shutdown", "win_open", "win_close", "win_min", "win_restore", "menu_open", "menu_select",
    "click", "warning", "question", "info", "wifi_off", "complete"
};

int sound_play(const char *name)
{
    for (int i = 0; i < SND_COUNT; i++)
        if (!strcmp(snd_names[i], name))
            return (int)audio(AUDIO_PLAY, i, 0);
    return -1;
}

/* WP-293: the name of system sound id i (SND_*), or NULL */
const char *sound_name(int i)
{
    return i >= 0 && i < SND_COUNT ? snd_names[i] : NULL;
}

void __assert_fail(const char *expr, const char *file, int line)
{
    fprintf(stderr, "Assertion failed: %s (%s:%d)\n", expr, file, line);
    abort();
}

int gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    if (!tv) {
        errno = EFAULT;
        return -1;
    }
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) < 0)
        return -1;
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = ts.tv_nsec / 1000;
    return 0;
}

/* Monis has no select() syscall (see <sys/select.h>): if every fd_set is
 * NULL or empty this degenerates to a plain timed sleep; anything that
 * actually needs fd readiness reporting is unsupported (errno = ENOSYS). */
static int fdset_is_empty(fd_set *set)
{
    if (!set)
        return 1;
    for (unsigned i = 0; i < sizeof(set->fds_bits) / sizeof(set->fds_bits[0]); i++)
        if (set->fds_bits[i] != 0)
            return 0;
    return 1;
}

int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
           struct timeval *timeout)
{
    (void)nfds;
    if (!fdset_is_empty(readfds) || !fdset_is_empty(writefds) || !fdset_is_empty(exceptfds)) {
        errno = ENOSYS;
        return -1;
    }
    if (timeout) {
        unsigned int ms = (unsigned int)timeout->tv_sec * 1000u
                         + (unsigned int)(timeout->tv_usec / 1000);
        msleep(ms);
    }
    return 0;
}

char *setlocale(int category, const char *locale)
{
    (void)category;
    (void)locale;
    return "C";
}

struct lconv *localeconv(void)
{
    static struct lconv c_locale = {
        .decimal_point = ".",
        .thousands_sep = "",
        .grouping = "",
        .int_curr_symbol = "",
        .currency_symbol = "",
        .mon_decimal_point = "",
        .mon_thousands_sep = "",
        .mon_grouping = "",
        .positive_sign = "",
        .negative_sign = "",
        .int_frac_digits = 127,
        .frac_digits = 127,
        .p_cs_precedes = 127,
        .p_sep_by_space = 127,
        .n_cs_precedes = 127,
        .n_sep_by_space = 127,
        .p_sign_posn = 127,
        .n_sign_posn = 127,
        .int_p_cs_precedes = 127,
        .int_p_sep_by_space = 127,
        .int_n_cs_precedes = 127,
        .int_n_sep_by_space = 127,
        .int_p_sign_posn = 127,
        .int_n_sign_posn = 127,
    };
    return &c_locale;
}
