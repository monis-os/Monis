/* vmtest (WP-193): exercises the new VMA/demand-paging subsystem on the Monis
 * personality: sbrk growth/shrink, big mallocs (many pages via the heap VMA),
 * and touching memory in a sparse pattern to make sure demand paging (via
 * fork/COW interaction) still behaves. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <monis/abi.h>
#include <monis.h>

#define BIG (16 * 1024 * 1024)

int main(void)
{
    int failures = 0;

    /* sbrk growth/shrink */
    void *b0 = sbrk(0);
    void *b1 = sbrk(1024 * 1024);
    if (b1 != b0) {
        printf("vmtest: sbrk grow returned unexpected old brk\n");
        failures++;
    }
    void *b2 = sbrk(0);
    if ((char *)b2 - (char *)b1 != 1024 * 1024) {
        printf("vmtest: sbrk didn't grow by the requested amount\n");
        failures++;
    }
    memset(b1, 0x5A, 1024 * 1024);
    for (int i = 0; i < 1024 * 1024; i++) {
        if (((unsigned char *)b1)[i] != 0x5A) {
            printf("vmtest: sbrk region readback failed at %d\n", i);
            failures++;
            break;
        }
    }
    sbrk(-1024 * 1024);
    void *b3 = sbrk(0);
    if (b3 != b0) {
        printf("vmtest: sbrk shrink didn't return to the original brk\n");
        failures++;
    }
    printf("vmtest: sbrk grow/shrink ok\n");

    /* big malloc: forces the heap VMA to grow well past one page */
    unsigned char *big = malloc(BIG);
    if (!big) {
        printf("vmtest: big malloc failed\n");
        return 1;
    }
    for (size_t i = 0; i < BIG; i += 4096)
        big[i] = (unsigned char)(i >> 12);
    for (size_t i = 0; i < BIG; i += 4096) {
        if (big[i] != (unsigned char)(i >> 12)) {
            printf("vmtest: big malloc sparse readback failed at %zu\n", i);
            failures++;
            break;
        }
    }
    free(big);
    printf("vmtest: big malloc (16 MiB, sparse touch) ok\n");

    /* many smaller mallocs to stress the allocator over the (now VMA-backed) heap */
    void *ptrs[64];
    for (int i = 0; i < 64; i++) {
        ptrs[i] = malloc(65536);
        if (!ptrs[i]) {
            printf("vmtest: malloc %d failed\n", i);
            failures++;
            break;
        }
        memset(ptrs[i], i, 65536);
    }
    for (int i = 0; i < 64; i++) {
        if (!ptrs[i])
            continue;
        unsigned char *p = ptrs[i];
        if (p[0] != (unsigned char)i || p[65535] != (unsigned char)i) {
            printf("vmtest: malloc %d readback failed\n", i);
            failures++;
        }
        free(ptrs[i]);
    }
    printf("vmtest: 64x64KiB malloc/free ok\n");

    /* fork after growing the heap: child must see the same data, COW-isolated */
    unsigned char *shared = malloc(4096 * 8);
    for (int i = 0; i < 4096 * 8; i++)
        shared[i] = (unsigned char)i;
    pid_t pid = fork();
    if (pid < 0) {
        printf("vmtest: fork failed\n");
        return 1;
    }
    if (pid == 0) {
        for (int i = 0; i < 4096 * 8; i++) {
            if (shared[i] != (unsigned char)i)
                _exit(1);
        }
        shared[0] = 0xFF;   /* COW: must not affect the parent */
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("vmtest: child readback after heap growth failed\n");
        failures++;
    }
    if (shared[0] != 0) {
        printf("vmtest: child's COW write leaked into the parent\n");
        failures++;
    }
    printf("vmtest: fork after heap growth ok\n");

    if (failures) {
        printf("vmtest: %d failure(s)\n", failures);
        return 1;
    }
    printf("vmtest ok\n");
    return 0;
}
