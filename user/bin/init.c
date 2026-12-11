/* /bin/init: the first user process. Runs the self-test when the kernel was
 * booted with "autotest"; in text mode keeps a shell running on the console;
 * on the desktop it just adopts and reaps orphaned processes. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <monis.h>
#include <monis/i18n.h>

static void cat(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    char buf[512];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0)
        write(1, buf, (size_t)n);
    close(fd);
}

/* Runs argv in a new process group and waits for it, reaping any orphans on the way. */
static int run(char *const argv[])
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        printf("%s", T("init: fork failed\n"));
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0);
        execv(argv[0], argv);
        printf(T("init: cannot run %s\n"), argv[0]);
        _exit(127);
    }
    int status = 0;
    for (;;) {
        pid_t done = waitpid(-1, &status, 0);
        if (done == pid || done < 0)
            break;
    }
    return WEXITSTATUS(status);
}

int main(void)
{
    struct sysinfo si;
    sysinfo(&si);

    /* the standard folders Files shows in its sidebar (WP-205) */
    static const char *const dirs[] = { "/home/Desktop", "/home/Documents", "/home/Downloads",
                                        "/home/Pictures", "/home/Music", "/home/.trash", "/tmp" };
    for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; i++)
        mkdir(dirs[i], 0777);

    /* WP-223: SNTP daemon, waits for the network by itself */
    if (!strstr(si.cmdline, "autotest") && fork() == 0) {
        setpgid(0, 0);
        char *targs[] = { "/bin/timesync", NULL };
        execv(targs[0], targs);
        _exit(127);
    }

    /* WP-228: persists volume / mute / system sounds into /home/.settings when they change */
    if (!strstr(si.cmdline, "autotest") && fork() == 0) {
        setpgid(0, 0);
        char *aargs[] = { "/bin/audiod", NULL };
        execv(aargs[0], aargs);
        _exit(127);
    }

    if (strstr(si.cmdline, "autotest") && strstr(si.cmdline, "nettp=")) {   /* WP-296 throughput probe */
        char *args[] = { "/bin/nettp", NULL };
        run(args);
        fflush(stdout);
        power(POWER_OFF);
    }

    if (strstr(si.cmdline, "autotest")) {
        if (strstr(si.cmdline, "soak")) {        /* WP-252: boot option "soak" runs the SMP soak instead of the self-test; the host harness stops it */
            printf("[init] soak mode: running smpstress soak\n");
            char *sargs[] = { "/linux/bin/smpstress", "soak", NULL };
            int sst = run(sargs);
            printf("[init] soak ended with status %d, powering off\n", sst);
            fflush(stdout);
            power(POWER_OFF);
        }
        printf("\x1b[1;36m[init]\x1b[0m autotest mode: running /bin/selftest\n");
        char *args[] = { "/bin/selftest", NULL };
        int st = run(args);
        printf("\x1b[1;36m[init]\x1b[0m selftest finished with status %d, powering off\n", st);
        fflush(stdout);
        power(POWER_OFF);
    }

    if (si.flags & SYSINFO_GUI) {
        /* The desktop starts programs itself; they are our children. We also keep the
         * Wayland server (WP-204, a Linux program owning Monis windows through the
         * private bridge syscalls) running so Linux GUI apps can open windows. */
        pid_t wl = -1;
        int wl_starts = 0;
        /* First-boot / Live USB Setup screen (non-blocking; user can pick Live Desktop or Install) */
        if (access("/home/.monis_installed", 0) < 0 && access("/tmp/.monis_live", 0) < 0 &&
            access("/bin/setup", 0) == 0 && fork() == 0) {
            setpgid(0, 0);
            char *sargs[] = { "/bin/setup", NULL };
            execv(sargs[0], sargs);
            _exit(127);
        }
        /* WP-226: warm the page cache with Firefox's first files (waits, then reads politely) */
        if (fork() == 0) {
            setpgid(0, 0);
            char *wargs[] = { "/bin/warmd", NULL };
            execv(wargs[0], wargs);
            _exit(127);
        }
        pid_t bus = -1;
        int bus_starts = 0;
        for (;;) {
            /* the desktop session bus for Linux programs (notifications, "open this link" ...); a missing
             * or crashing bus never stops the desktop, programs just run without it */
            if (bus < 0 && bus_starts < 5 && access("/linux/usr/libexec/monis-dbus", 0) == 0) {
                bus_starts++;
                bus = fork();
                if (bus == 0) {
                    setpgid(0, 0);
                    char *bargs[] = { "/linux/usr/libexec/monis-dbus", NULL };
                    execv(bargs[0], bargs);
                    _exit(127);
                }
            }
            if (wl < 0 && wl_starts < 5) {
                wl_starts++;
                wl = fork();
                if (wl == 0) {
                    setpgid(0, 0);
                    char *wargs[] = { "/linux/usr/libexec/monis-wayland", NULL };
                    execv(wargs[0], wargs);
                    _exit(127);
                }
            }
            pid_t done = wait(NULL);
            if (done < 0)
                msleep(1000);
            else if (done == wl)
                wl = -1;
            else if (done == bus)
                bus = -1;
        }
    }

    for (;;) {
        printf("\x1b[1;36m%s\x1b[0m\n", T("Welcome to Monis!"));
        cat("/etc/motd");
        char *args[] = { "/bin/sh", NULL };
        int st = run(args);
        printf("\n\x1b[1;33m[init]\x1b[0m "); printf(T("the shell exited (status %d); starting a new one\n\n"), st);
        msleep(300);
    }
}
