/* beep [freq_hz] [ms]: play a sine tone (default 440 Hz, 200 ms) on the HDA
 * audio device through SYS_AUDIO.  48 kHz s16le stereo, 5 ms fade in/out. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <monis.h>
#include <monis/abi.h>
#include <monis/i18n.h>

#define RATE 48000

int main(int argc, char **argv)
{
    int freq = argc > 1 ? atoi(argv[1]) : 440;
    int ms = argc > 2 ? atoi(argv[2]) : 200;
    if (freq < 20 || freq > 20000 || ms < 1 || ms > 60000) {
        fprintf(stderr, "%s", T("usage: beep [freq 20..20000] [ms 1..60000]\n"));
        return 1;
    }
    struct audio_info ai;
    if (audio(AUDIO_INFO, (long)&ai, 0) < 0 || ai.state == AUDIO_S_NONE) {
        fprintf(stderr, "%s", T("beep: no audio device\n"));
        return 1;
    }
    long total = (long)RATE * ms / 1000;
    long fade = RATE * 5 / 1000;
    static int16_t buf[2048 * 2];
    /* sine by the recurrence y[n+1] = 2cos(w) y[n] - y[n-1]: sin() per sample is too slow under emulation */
    double w = 2.0 * 3.14159265358979323846 * freq / RATE;
    double k2 = 2.0 * cos(w), y1 = -sin(w), y0 = 0;
    for (long done = 0; done < total;) {
        long n = total - done < 2048 ? total - done : 2048;
        for (long i = 0; i < n; i++) {
            long f = done + i;
            double env = 1.0;
            if (f < fade)
                env = (double)f / fade;
            else if (total - f < fade)
                env = (double)(total - f) / fade;
            int16_t s = (int16_t)(y0 * 16000.0 * env);
            double y2 = k2 * y0 - y1;
            y1 = y0;
            y0 = y2;
            buf[2 * i] = buf[2 * i + 1] = s;
        }
        long r = audio(AUDIO_WRITE, (long)buf, n * 4);
        if (r < 0) {
            fprintf(stderr, "beep: %s\n", strerror(errno));
            return 1;
        }
        done += n;
    }
    audio(AUDIO_DRAIN, 0, 0);
    return 0;
}
