/* mmapcheck: compares MAP_PRIVATE file mappings against pread() of the same file (WP-204 diagnosis).
 * usage: mmapcheck file... ; prints the first mismatching offset per probe. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int probe(int fd, const char *name, off_t off, size_t len, int flags)
{
    void *m = mmap(NULL, len, PROT_READ, flags, fd, off);
    if (m == MAP_FAILED) { printf("  %s off=%#lx len=%#zx: mmap failed\n", name, (long)off, len); return 1; }
    unsigned char *b = malloc(len);
    size_t got = 0;
    while (got < len) {
        ssize_t r = pread(fd, b + got, len - got, off + (off_t)got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    size_t bad = (size_t)-1;
    for (size_t i = 0; i < got; i++)
        if (((unsigned char *)m)[i] != b[i]) { bad = i; break; }
    if (bad != (size_t)-1) {
        size_t n = 0;
        for (size_t i = bad; i < got; i++) n += ((unsigned char *)m)[i] != b[i];
        printf("  %s off=%#lx len=%#zx: MISMATCH at +%#zx (file %#lx), %zu bad bytes; map=%02x read=%02x\n", name,
               (long)off, len, bad, (long)off + (long)bad, n, ((unsigned char *)m)[bad], b[bad]);
    }
    else printf("  %s off=%#lx len=%#zx: ok\n", name, (long)off, len);
    munmap(m, len);
    free(b);
    return bad != (size_t)-1;
}

int main(int argc, char **argv)
{
    int bad = 0;
    for (int a = 1; a < argc; a++) {
        int fd = open(argv[a], O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st)) { printf("%s: cannot open\n", argv[a]); continue; }
        printf("%s: size %ld\n", argv[a], (long)st.st_size);
        bad += probe(fd, "whole/private", 0, (size_t)st.st_size, MAP_PRIVATE);
        static const long offs[] = { 0x1000, 0x100000, 0x200000, 0x400000, 0x800000, 0x1234000 };
        for (unsigned i = 0; i < sizeof offs / sizeof *offs; i++)
            if (offs[i] + 0x20000 <= st.st_size) bad += probe(fd, "window/private", offs[i], 0x20000, MAP_PRIVATE);
        /* the last (partial) page */
        long last = (st.st_size - 1) & ~0xfffL;
        bad += probe(fd, "tail/private", last, (size_t)(st.st_size - last), MAP_PRIVATE);
        close(fd);
    }
    printf(bad ? "mmapcheck: %d MISMATCHES\n" : "mmapcheck: all ok (%d)\n", bad);
    return bad != 0;
}
