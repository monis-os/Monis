/* forkexec (WP-195, Stage 3): posix_spawn of /linux/bin/busybox echo, which
 * glibc implements via clone(CLONE_VM|CLONE_VFORK, ...) directly (not via
 * vfork(2)) - exercising proc_clone's CLONE_VFORK wait-channel path.
 * Built with: gcc -static -O2 -o forkexec forkexec.c
 * Installed at /linux/bin/forkexec by the Makefile. */
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>

extern char **environ;

int main(void)
{
    pid_t pid;
    char *argv[] = { "/linux/bin/busybox", "echo", "hello", "from", "posix_spawn", NULL };

    int rc = posix_spawn(&pid, "/linux/bin/busybox", NULL, NULL, argv, environ);
    if (rc != 0) {
        printf("forkexec: FAIL posix_spawn: %d\n", rc);
        return 1;
    }

    int status = 0;
    if (waitpid(pid, &status, 0) != pid) {
        printf("forkexec: FAIL waitpid\n");
        return 1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("forkexec: FAIL child status 0x%x\n", status);
        return 1;
    }

    printf("forkexec ok\n");
    return 0;
}
