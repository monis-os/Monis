/* play [-v vol] file.wav: play a PCM WAV (16-bit, mono or stereo, any sample
 * rate) on the audio device.  Converts to 48 kHz stereo with linear
 * interpolation.  Also: play -i prints the device info. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <monis.h>
#include <monis/abi.h>

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int main(int argc, char **argv)
{
    int ai_ = 1;
    if (argc > 1 && !strcmp(argv[1], "-i")) {
        struct audio_info in;
        if (audio(AUDIO_INFO, (long)&in, 0) < 0)
            return 1;
        printf("%s\n%s\n%u Hz %u ch %u bit, volume %u%s, system sounds %s, state %u, mixer streams %u of %u, played %lu bytes\n",
               in.name, in.codec, in.rate, in.channels, in.bits, in.volume, in.muted ? " (muted)" : "",
               in.syssnd ? "on" : "off", in.state, in.nstreams, in.nslots, (unsigned long)in.played);
        if (in.detail[0])
            printf("%s\n", in.detail);
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "-s")) {            /* play -s name: a Rail system sound */
        return sound_play(argv[2]) < 0 ? 1 : 0;
    }
    if (argc > 1 && !strcmp(argv[1], "-e")) {            /* play -e: WP-293 per-sound counters: requested / played */
        struct audio_info in;
        if (audio(AUDIO_INFO, (long)&in, 0) < 0)
            return 1;
        printf("scheme %u sysvol %u sounds %u\n", in.scheme, in.sysvol, in.syssnd);
        for (int i = 0; i < SND_COUNT && i < SND_MAX; i++)
            if (in.snd_req[i])
                printf("%-12s req %u played %u\n", sound_name(i), in.snd_req[i], in.snd_played[i]);
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "-S")) {            /* play -S 0|1|2: Standard / Quiet / Off */
        printf("scheme: %ld\n", audio(AUDIO_SNDSCHEME, atoi(argv[2]), 0));
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "-V")) {            /* play -V 0..100: system sound volume */
        printf("system sound volume: %ld\n", audio(AUDIO_SNDVOL, atoi(argv[2]), 0));
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "-m")) {            /* play -m: toggle mute */
        printf("muted: %ld\n", audio(AUDIO_MUTE, 2, 0));
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "-v")) {
        audio(AUDIO_VOLUME, atoi(argv[2]), 0);
        ai_ = 3;
    }
    if (ai_ >= argc) {
        fprintf(stderr, "usage: play [-v 0..100] file.wav | play -i\n");
        return 1;
    }
    FILE *f = fopen(argv[ai_], "rb");
    if (!f) {
        fprintf(stderr, "play: %s: %s\n", argv[ai_], strerror(errno));
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 44 || sz > 64 * 1024 * 1024) {
        fprintf(stderr, "play: bad file size\n");
        return 1;
    }
    uint8_t *d = malloc((size_t)sz);
    if (!d || fread(d, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "play: read error\n");
        return 1;
    }
    fclose(f);
    if (memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) {
        fprintf(stderr, "play: not a WAV file\n");
        return 1;
    }
    int ch = 0, bits = 0;
    uint32_t rate = 0;
    const uint8_t *pcm = NULL;
    uint32_t pcm_len = 0;
    for (long o = 12; o + 8 <= sz;) {
        uint32_t len = le32(d + o + 4);
        if (!memcmp(d + o, "fmt ", 4) && o + 8 + 16 <= sz) {
            if (le16(d + o + 8) != 1) {
                fprintf(stderr, "play: only PCM WAV is supported\n");
                return 1;
            }
            ch = le16(d + o + 10);
            rate = le32(d + o + 12);
            bits = le16(d + o + 22);
        } else if (!memcmp(d + o, "data", 4)) {
            pcm = d + o + 8;
            pcm_len = len > (uint32_t)(sz - o - 8) ? (uint32_t)(sz - o - 8) : len;
            break;
        }
        o += 8 + (long)len + (len & 1);
    }
    if (!pcm || bits != 16 || (ch != 1 && ch != 2) || rate < 4000 || rate > 192000) {
        fprintf(stderr, "play: need 16-bit PCM, 1 or 2 channels (got %d ch, %d bit, %u Hz)\n", ch, bits, rate);
        return 1;
    }
    long in_frames = pcm_len / (2 * ch);
    long out_frames = (long)((long long)in_frames * 48000 / rate);
    const int16_t *in = (const int16_t *)pcm;     /* data chunk is 2-byte aligned in practice */
    static int16_t out[1024 * 2];
    long i0 = 0;
    int fr = 0;                                   /* fractional position in 1/48000 frames */
    for (long done = 0; done < out_frames;) {
        long n = out_frames - done < 1024 ? out_frames - done : 1024;
        for (long i = 0; i < n; i++) {
            long j0 = i0 < in_frames ? i0 : in_frames - 1;
            long i1 = j0 + 1 < in_frames ? j0 + 1 : j0;
            for (int c = 0; c < 2; c++) {
                int cc = ch == 1 ? 0 : c;
                int a = in[j0 * ch + cc], b = in[i1 * ch + cc];
                out[2 * i + c] = (int16_t)(a + (int)((long long)(b - a) * fr / 48000));
            }
            fr += (int)rate;
            while (fr >= 48000) {
                fr -= 48000;
                i0++;
            }
        }
        long r = audio(AUDIO_WRITE, (long)out, n * 4);
        if (r < 0) {
            fprintf(stderr, "play: %s\n", strerror(errno));
            return 1;
        }
        done += n;
    }
    audio(AUDIO_DRAIN, 0, 0);
    free(d);
    return 0;
}
