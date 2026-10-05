/* sndtest (WP-228): plays 1.5 s of a 440 Hz tone through the Monis ALSA PCM emulation with the raw
 * kernel UAPI (no libasound), the same ioctl sequence alsa-lib's hw plugin uses.  Built against the
 * real <sound/asound.h> so struct layouts and ioctl numbers are checked against Linux itself.
 *   gcc -static -O2 -o rootfs/linux/usr/bin/sndtest scripts/sndtest.c -lm */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sound/asound.h>

static struct snd_mask *mask(struct snd_pcm_hw_params *p, int v) { return &p->masks[v - SNDRV_PCM_HW_PARAM_FIRST_MASK]; }
static struct snd_interval *ival(struct snd_pcm_hw_params *p, int v) { return &p->intervals[v - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL]; }

static void any(struct snd_pcm_hw_params *p)
{
    memset(p, 0, sizeof *p);
    for (int i = 0; i < 3; i++)
        memset(&p->masks[i], 0xFF, sizeof p->masks[i]);
    for (int i = 0; i < 12; i++) {
        p->intervals[i].min = 0;
        p->intervals[i].max = ~0u;
    }
    p->rmask = ~0u;
}

static void set_iv(struct snd_pcm_hw_params *p, int v, unsigned lo, unsigned hi)
{
    ival(p, v)->min = lo;
    ival(p, v)->max = hi;
}

int main(void)
{
    int fd = open("/dev/snd/pcmC0D0p", O_RDWR);
    if (fd < 0) { perror("open pcm"); return 1; }
    int ver = 0;
    if (ioctl(fd, SNDRV_PCM_IOCTL_PVERSION, &ver) < 0) { perror("PVERSION"); return 1; }
    printf("pcm protocol %d.%d.%d\n", ver >> 16, (ver >> 8) & 0xff, ver & 0xff);
    struct snd_pcm_hw_params hp;
    any(&hp);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_REFINE, &hp) < 0) { perror("HW_REFINE any"); return 1; }
    printf("any: rate %u..%u ch %u..%u period %u..%u buffer %u..%u\n", ival(&hp, SNDRV_PCM_HW_PARAM_RATE)->min,
           ival(&hp, SNDRV_PCM_HW_PARAM_RATE)->max, ival(&hp, SNDRV_PCM_HW_PARAM_CHANNELS)->min,
           ival(&hp, SNDRV_PCM_HW_PARAM_CHANNELS)->max, ival(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min,
           ival(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->max, ival(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min,
           ival(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->max);
    memset(mask(&hp, SNDRV_PCM_HW_PARAM_ACCESS), 0, sizeof(struct snd_mask));
    mask(&hp, SNDRV_PCM_HW_PARAM_ACCESS)->bits[0] = 1u << SNDRV_PCM_ACCESS_RW_INTERLEAVED;
    memset(mask(&hp, SNDRV_PCM_HW_PARAM_FORMAT), 0, sizeof(struct snd_mask));
    mask(&hp, SNDRV_PCM_HW_PARAM_FORMAT)->bits[0] = 1u << SNDRV_PCM_FORMAT_S16_LE;
    set_iv(&hp, SNDRV_PCM_HW_PARAM_CHANNELS, 2, 2);
    set_iv(&hp, SNDRV_PCM_HW_PARAM_RATE, 48000, 48000);
    set_iv(&hp, SNDRV_PCM_HW_PARAM_BUFFER_TIME, 100000, 100000);       /* 100 ms like a small cubeb buffer */
    set_iv(&hp, SNDRV_PCM_HW_PARAM_PERIOD_TIME, 25000, 25000);
    hp.rmask = ~0u;
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp) < 0) { perror("HW_PARAMS"); return 1; }
    unsigned period = ival(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min, buffer = ival(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
    printf("params: period %u buffer %u frames\n", period, buffer);
    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof sw);
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.avail_min = period;
    sw.start_threshold = period;
    sw.stop_threshold = buffer;
    sw.xfer_align = 1;
    sw.proto = ver;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) { perror("SW_PARAMS"); return 1; }
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) { perror("PREPARE"); return 1; }
    struct snd_pcm_sync_ptr sp;
    memset(&sp, 0, sizeof sp);
    sp.flags = SNDRV_PCM_SYNC_PTR_HWSYNC;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SYNC_PTR, &sp) < 0) { perror("SYNC_PTR"); return 1; }
    printf("state %d\n", sp.s.status.state);
    int total = 48000 * 3 / 2, done = 0;
    short *buf = malloc(sizeof(short) * 2 * 4096);
    while (done < total) {
        int n = total - done < 1024 ? total - done : 1024;
        for (int i = 0; i < n; i++)
            buf[2 * i] = buf[2 * i + 1] = (short)(9000 * sin(2 * M_PI * 440.0 * (done + i) / 48000.0));
        struct snd_xferi x = { 0, buf, (snd_pcm_uframes_t)n };
        int r = ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x);
        if (r < 0) { perror("WRITEI"); return 1; }
        done += (int)x.result;
    }
    if (ioctl(fd, SNDRV_PCM_IOCTL_DRAIN) < 0)
        perror("DRAIN");
    printf("played %d frames\n", done);
    close(fd);
    return 0;
}
