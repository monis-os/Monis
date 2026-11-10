/* audiod (WP-228): keeps the sound settings on disk.  The kernel notes when the master volume,
 * the mute state or the system-sounds switch change (keyboard volume keys, the status sheet,
 * Settings) and AUDIO_CFGTAKE reports that once; this daemon then rewrites the volume=, muted=
 * and sounds= lines of /home/.settings and leaves every other line alone. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <monis.h>
#include <monis/abi.h>

#define PATH "/home/.settings"

static void save(const struct audio_info *ai)
{
    static char keep[2048];
    size_t n = 0;
    FILE *f = fopen(PATH, "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "volume=", 7) || !strncmp(line, "muted=", 6) || !strncmp(line, "sounds=", 7) || !strncmp(line, "sndscheme=", 10) || !strncmp(line, "sndvol=", 7))
                continue;
            size_t l = strlen(line);
            if (n + l < sizeof keep) {
                memcpy(keep + n, line, l);
                n += l;
            }
        }
        fclose(f);
    }
    f = fopen(PATH, "w");
    if (!f)
        return;
    fwrite(keep, 1, n, f);
    fprintf(f, "volume=%u\nmuted=%u\nsounds=%u\nsndscheme=%u\nsndvol=%u\n", ai->volume, ai->muted, ai->syssnd, ai->scheme, ai->sysvol);
    fclose(f);
}

int main(void)
{
    for (;;) {
        msleep(500);
        if (audio(AUDIO_CFGTAKE, 0, 0) == 1) {
            struct audio_info ai;
            if (audio(AUDIO_INFO, (long)&ai, 0) == 0)
                save(&ai);
        }
    }
}
