/* glibc-hello (WP-195, Stage 3 static-glibc verification): a plain static
 * glibc program - the simplest possible exercise of the extra syscalls a
 * real glibc startup/printf path needs beyond BusyBox's musl build (see
 * README.md for the list this required in the kernel).
 * Built with: gcc -static -O2 -o glibc-hello glibc-hello.c
 * Installed at /linux/bin/glibc-hello by the Makefile. */
#include <stdio.h>
#include <unistd.h>

int main(int argc, char *argv[], char *envp[])
{
    printf("glibc-hello: hello from static glibc, pid=%d\n", (int)getpid());

    printf("argv (%d):\n", argc);
    for (int i = 0; i < argc; i++)
        printf("  argv[%d] = %s\n", i, argv[i]);

    printf("environ:\n");
    int nenv = 0;
    for (char **e = envp; *e; e++, nenv++)
        printf("  %s\n", *e);
    printf("(%d environment variable(s))\n", nenv);

    printf("glibc-hello: ok\n");
    return 0;
}
