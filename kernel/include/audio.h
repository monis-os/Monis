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
    void (*set_volume)(int percent);  /* 0..100 */
};

void audio_register(const struct audio_ops *ops);
void audio_poll(void);                /* timer tick, interrupts off */
int64_t audio_write(const void *buf, size_t n);   /* blocks while the ring is full */
int64_t audio_volume(int64_t v);      /* v < 0 or > 100: query only; returns the volume */
void audio_drain(void);               /* wait until everything written has been played */
void audio_stop(void);
void audio_get_info(struct audio_info *ai);
