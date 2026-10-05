/* warmd (WP-226): warms the page cache with the files Firefox reads first, so the first launch
 * from the boot stick finds them in RAM. Runs once, in the background, after the desktop is up.
 * It is polite: small reads with pauses (the desktop and input stay responsive), nothing at all
 * when free RAM is below ~1.5 GiB, and it stops as soon as RAM runs low. It only reads files:
 * cache pages nobody maps are freed again by the kernel when memory gets tight. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <monis.h>
#include <monis/abi.h>

#define KEEP_FREE   (1536ULL << 20)             /* never warm below this much free RAM */
#define STOP_FREE   (1280ULL << 20)             /* stop if it drops under this while warming */
#define CHUNK       (128 * 1024)

static int low_memory(uint64_t floor)
{
    struct sysinfo si;
    sysinfo(&si);
    return si.free_ram < floor;
}

/* Reads up to `limit` bytes of the file (0 = all). Returns 0 when memory ran low. */
static int warm(const char *path, uint64_t limit, char *buf)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 1;
    uint64_t done = 0;
    int ok = 1;
    for (;;) {
        if (low_memory(STOP_FREE)) {
            ok = 0;
            break;
        }
        ssize_t n = read(fd, buf, CHUNK);
        if (n <= 0)
            break;
        done += (uint64_t)n;
        if (limit && done >= limit)
            break;
        msleep(12);
    }
    close(fd);
    return ok;
}

int main(void)
{
    struct sysinfo si;
    sysinfo(&si);
    if (strstr(si.cmdline, "usbslow"))
        return 0;
    msleep(20000);                              /* let the desktop and the network come up first */
    if (low_memory(KEEP_FREE))
        return 0;
    char *buf = malloc(CHUNK);
    if (!buf)
        return 1;
    static const char *const first[] = {
        "/linux/opt/firefox/firefox-bin",
        "/linux/opt/firefox/libnspr4.so",
        "/linux/opt/firefox/libnss3.so",
        "/linux/opt/firefox/libmozsqlite3.so",
        "/linux/opt/firefox/libmozavutil.so",
        "/linux/opt/firefox/libssl3.so",
        "/linux/opt/firefox/libsoftokn3.so",
        "/linux/opt/firefox/libfreeblpriv3.so",
        "/linux/opt/firefox/libmozsandbox.so",
        "/linux/opt/firefox/omni.ja",
        "/linux/opt/firefox/libxul.so",
    };
    for (unsigned i = 0; i < sizeof first / sizeof first[0]; i++)
        if (!warm(first[i], 0, buf))
            break;
    free(buf);
    return 0;
}
