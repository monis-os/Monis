#pragma once
/* Audio core (WP-215): one PCM output device behind the SYS_AUDIO system call.
 * A driver (hda.c) registers an audio_ops with a DMA ring that the hardware
 * plays in a loop; the core fills it, keeps the unplayed part silent, and
 * blocks writers while the ring is full.  Format is fixed: s16le, 48 kHz,
 * stereo (4-byte frames). */
#include "types.h"
#include <monis/abi.h>

struct audio_ops {
    const char *name;                 /* e.g. "Intel HDA 8086:06c8" */
    const char *codec;                /* e.g. "Realtek ALC274, speaker nid 0x17" */
    uint8_t *ring;                    /* DMA ring, kernel virtual address */
    uint32_t ring_size;               /* bytes, multiple of 4 */
    void (*start)(void);              /* (re)start the cyclic DMA from ring offset 0 */
    void (*stop)(void);
    uint64_t (*position)(void);       /* total bytes consumed by the hardware since start() */
    void (*set_volume)(int percent);  /* 0..100 (the mixer keeps this fixed; master is software) */
    void (*describe)(char *buf, size_t n);   /* optional: vendor/device/subsystem, path, pin sense */
};

void audio_register(const struct audio_ops *ops);
void audio_poll(void);                /* timer tick, interrupts off */
int64_t audio_write(const void *buf, size_t n);   /* blocks while the ring is full */
int64_t audio_volume(int64_t v);      /* v < 0 or > 100: query only; returns the volume */
void audio_drain(void);               /* wait until everything written has been played */
void audio_stop(void);
void audio_get_info(struct audio_info *ai);

/* WP-228: mixer controls and the Rail system sounds.  All are callable from interrupt
 * context except audio_sound_load(); sounds not loaded (no device) are skipped silently. */
void audio_sound_load(void);          /* read the Rail .wav files (after the VFS is up) */
void audio_sound(int snd);            /* SND_* (abi.h): plays if the system-sound switch is on */
void audio_startup_arm(void);         /* the lock screen is up: the boot sequence waits for audio_boot_ready() */
void audio_warm_release(void);        /* WP-238: boot sequence over: the warm-up stream may idle-stop */
uint32_t audio_sound_start_delay_ms(void);   /* WP-238: ms until a sound queued now is audible */
bool audio_clock_ms(uint64_t *ms);     /* WP-238: ms the hardware has played since the stream started */
bool audio_next_start_ms(uint64_t *ms);/* WP-238: audio clock value at which a sound queued now begins */
bool audio_boot_ready(void);          /* WP-232: settings applied (max 1.5 s) or no audio device */
int audio_master(void);               /* 0..100 */
void audio_set_master(int v);
bool audio_muted(void);
void audio_set_mute(int m);           /* 0, 1, or 2 = toggle */
bool audio_syssnd(void);
void audio_set_syssnd(bool on);
int audio_sndscheme(void);            /* WP-293: SNDSCHEME_* */
void audio_set_sndscheme(int s);
int audio_sndvol(void);               /* 0..100, relative to the master volume */
void audio_set_sndvol(int v);
bool audio_sound_busy(void);          /* a system sound is still playing (the shutdown sound waits for it) */
bool audio_cfg_take_dirty(uint64_t *since_tick);   /* master/mute/switch changed: persist them */
int audio_level(void);                /* 0..100 right now (what the speaker glyph shows) */
int64_t audio_stream_op(const struct audio_sreq *rq, const void *buf);   /* AUDIO_STREAM */
void audio_cfg_done(void);            /* settings --apply finished */

/* kernel clients (the Linux ALSA emulation): one 48 kHz stereo s16 stream per handle */
int audio_ks_open(void);                                   /* handle > 0, or -errno */
int audio_ks_write(int h, const void *buf, size_t frames); /* never blocks; frames accepted */
bool audio_ks_pos(int h, uint64_t *wr, uint64_t *rd, uint32_t *cap);   /* frames queued / consumed, ring size */
void audio_ks_flush(int h);
void audio_ks_pause(int h, bool on);
void audio_ks_close(int h);
void audio_ks_pollers(int delta);                          /* wake poll() waiters every tick while > 0 */
void snd_dev_init(void);              /* /dev/snd nodes (linux_snd.c), called from dev_init */
