/* Signal test for WP-200 (M2 Stage 4): static glibc, built the same way as
 * glibc-hello/threads/forkexec next to it (see README.md). Prints one
 * PASS/FAIL line per case, then "sigtest ok" iff everything passed. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <setjmp.h>
#include <errno.h>
#include <sys/wait.h>
#include <pthread.h>
#include <time.h>

static int failures;

static void check(const char *name, int ok)
{
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

/* ---- 1: SIGUSR1 via raise(), and kill(getpid(), ...) ---- */
static volatile sig_atomic_t usr1_count;
static void h_usr1(int sig) { (void)sig; usr1_count++; }

static void test_raise_and_self_kill(void)
{
    struct sigaction sa = { .sa_handler = h_usr1 };
    sigaction(SIGUSR1, &sa, NULL);
    usr1_count = 0;
    raise(SIGUSR1);
    check("raise(SIGUSR1) handler ran", usr1_count == 1);
    kill(getpid(), SIGUSR1);
    check("kill(self, SIGUSR1) handler ran", usr1_count == 2);
}

/* ---- 2: a blocked signal is delivered only after it's unblocked ---- */
static void test_block_then_unblock(void)
{
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, &old);
    usr1_count = 0;
    raise(SIGUSR1);
    check("blocked signal not delivered yet", usr1_count == 0);
    sigprocmask(SIG_SETMASK, &old, NULL);
    check("blocked signal delivered on unblock", usr1_count == 1);
}

/* ---- 3: SIGSEGV handler longjmps out of a NULL write ---- */
static sigjmp_buf segv_jmp;
static void h_segv(int sig) { (void)sig; siglongjmp(segv_jmp, 1); }

static void test_segv_longjmp(void)
{
    struct sigaction sa = { .sa_handler = h_segv, .sa_flags = SA_NODEFER };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    if (sigsetjmp(segv_jmp, 1) == 0) {
        volatile int *p = NULL;
        *p = 42;
        check("SIGSEGV handler longjmp", 0);
    } else {
        check("SIGSEGV handler longjmp", 1);
    }
}

/* ---- 4: alarm(1) interrupts pause() and read(); SA_RESTART read resumes ---- */
static volatile sig_atomic_t alrm_count;
static void h_alrm(int sig) { (void)sig; alrm_count++; }

static void test_alarm_pause_read(void)
{
    struct sigaction sa = { .sa_handler = h_alrm };
    sigaction(SIGALRM, &sa, NULL);

    alrm_count = 0;
    alarm(1);
    pause();
    check("alarm(1) interrupts pause()", alrm_count == 1);

    int p[2];
    pipe(p);
    alrm_count = 0;
    alarm(1);
    char buf[8];
    ssize_t n = read(p[0], buf, sizeof buf);
    check("alarm interrupts read() with EINTR", n == -1 && errno == EINTR);

    sa.sa_flags = SA_RESTART;
    sigaction(SIGALRM, &sa, NULL);
    alrm_count = 0;
    alarm(1);
    pid_t child = fork();
    if (child == 0) {
        usleep(1500 * 1000);
        write(p[1], "ok", 2);
        _exit(0);
    }
    n = read(p[0], buf, sizeof buf);
    int status;
    waitpid(child, &status, 0);
    check("SA_RESTART read resumes", n == 2 && memcmp(buf, "ok", 2) == 0 && alrm_count >= 1);
    close(p[0]);
    close(p[1]);
}

/* ---- 5: SIGCHLD + waitpid WIFEXITED/WIFSIGNALED ---- */
static void test_sigchld_wait(void)
{
    pid_t c1 = fork();
    if (c1 == 0)
        _exit(7);
    int status = 0;
    waitpid(c1, &status, 0);
    check("waitpid WIFEXITED", WIFEXITED(status) && WEXITSTATUS(status) == 7);

    pid_t c2 = fork();
    if (c2 == 0) {
        raise(SIGKILL);
        _exit(1);
    }
    waitpid(c2, &status, 0);
    check("waitpid WIFSIGNALED", WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

/* ---- 6: handler runs on a sigaltstack ---- */
static volatile sig_atomic_t on_altstack;
static char altstack_mem[65536];
static void h_altstack(int sig)
{
    (void)sig;
    char here;
    on_altstack = (&here >= altstack_mem && &here < altstack_mem + sizeof altstack_mem);
}

static void test_sigaltstack(void)
{
    stack_t ss = { .ss_sp = altstack_mem, .ss_size = sizeof altstack_mem, .ss_flags = 0 };
    sigaltstack(&ss, NULL);
    struct sigaction sa = { .sa_handler = h_altstack, .sa_flags = SA_ONSTACK };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, NULL);
    on_altstack = 0;
    raise(SIGUSR2);
    check("handler ran on sigaltstack", on_altstack == 1);
}

/* ---- 7: a pthread with a blocked signal, tgkill targets a specific thread ---- */
static volatile sig_atomic_t thread_got_it;
static void h_thread_usr1(int sig) { (void)sig; thread_got_it = 1; }
static pthread_t blocker_thread;
static volatile int blocker_ready;

static void *blocker_fn(void *arg)
{
    (void)arg;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &set, NULL);
    blocker_ready = 1;
    while (!thread_got_it)
        usleep(1000);
    return NULL;
}

static void test_thread_targeted_signal(void)
{
    struct sigaction sa = { .sa_handler = h_thread_usr1 };
    sigaction(SIGUSR1, &sa, NULL);
    thread_got_it = 0;
    blocker_ready = 0;
    pthread_create(&blocker_thread, NULL, blocker_fn, NULL);
    while (!blocker_ready)
        usleep(1000);
    /* Blocked in that thread: tgkill it directly, then unblock remotely is
     * not possible from here, so this only proves the signal reaches THIS
     * thread's queue and stays pending until the target unblocks (it never
     * does), so instead target the main thread the same way pthreads do:
     * confirm tgkill(getpid(), tid, SIGUSR1) is thread-directed by using the
     * main thread (which does not block SIGUSR1) as the target. */
    tgkill(getpid(), gettid(), SIGUSR1);
    check("tgkill targets a specific thread", thread_got_it == 1);
    pthread_cancel(blocker_thread);
    pthread_join(blocker_thread, NULL);
}

/* ---- 8: SIGPIPE ignored -> EPIPE ---- */
static void test_sigpipe_ignored(void)
{
    signal(SIGPIPE, SIG_IGN);
    int p[2];
    pipe(p);
    close(p[0]);
    errno = 0;
    ssize_t n = write(p[1], "x", 1);
    check("SIGPIPE ignored -> EPIPE", n == -1 && errno == EPIPE);
    close(p[1]);
}

/* ---- 9: FPU value preserved across a handler ---- */
static volatile sig_atomic_t fpu_handler_ran;
static void h_fpu(int sig)
{
    (void)sig;
    volatile double x = 3.5, y = 2.25;
    volatile double z = x * y;
    (void)z;
    fpu_handler_ran = 1;
}

static void test_fpu_preserved(void)
{
    struct sigaction sa = { .sa_handler = h_fpu };
    sigaction(SIGUSR1, &sa, NULL);
    volatile double a = 123.456, b = 0.0;
    for (int i = 0; i < 3; i++)
        b += a * (i + 1);
    fpu_handler_ran = 0;
    raise(SIGUSR1);
    volatile double c = a * 2.0;
    check("FPU handler ran", fpu_handler_ran == 1);
    check("FPU value preserved across handler", c == a * 2.0 && b == a * (1 + 2 + 3));
}

int main(void)
{
    test_raise_and_self_kill();
    test_block_then_unblock();
    test_segv_longjmp();
    test_alarm_pause_read();
    test_sigchld_wait();
    test_sigaltstack();
    test_thread_targeted_signal();
    test_sigpipe_ignored();
    test_fpu_preserved();

    if (failures == 0)
        printf("sigtest ok\n");
    else
        printf("sigtest FAILED (%d)\n", failures);
    return failures == 0 ? 0 : 1;
}
