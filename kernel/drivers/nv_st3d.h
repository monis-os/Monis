/* kernel/drivers/nv_st3d.h - pure shadow table of the last value written to every 3D-class method
 * (subchannel 0, byte addresses 0x0000..0x3FFC) by a pushbuffer.  No kernel dependencies: the includer
 * provides uint32_t / uint8_t (kernel headers or <stdint.h>); a host test compiles it directly. */
#ifndef NV_ST3D_H
#define NV_ST3D_H

#define NV_ST3D_WORDS 4096U /* method byte address >> 2 */

struct nv_st3d {
    uint32_t v[NV_ST3D_WORDS];
    uint32_t bm[NV_ST3D_WORDS / 32U]; /* written bitmap */
};

static inline void nv_st3d_wr(struct nv_st3d *t, uint32_t byte_addr, uint32_t val)
{
    uint32_t i = byte_addr >> 2;
    if (!t || i >= NV_ST3D_WORDS)
        return; /* never index past the table */
    t->v[i] = val;
    t->bm[i >> 5] |= 1U << (i & 31U);
}

/* Apply ONE segment (a method header plus its data dwords); d points at the header and sl is the number
 * of valid dwords from d (so a truncated push never reads past sl).  Only writes on subchannel want_sc
 * are recorded.  INC: method advances per data dword; NON_INC: stays; ONE_INC: advances after the first;
 * IMMD: the 13-bit data lives in the count field. */
static inline void nv_st3d_seg(struct nv_st3d *t, uint32_t want_sc, const uint32_t *d, uint32_t sl)
{
    if (!t || !d || sl == 0U)
        return;
    uint32_t w = d[0], op = w >> 29, cnt = (w >> 16) & 0x1FFFU, sc = (w >> 13) & 7U, m = (w & 0xFFFU) << 2;
    if (sc != want_sc)
        return;
    if (op == 4U) {
        nv_st3d_wr(t, m, cnt);
    } else if (op == 1U || op == 3U || op == 5U) {
        for (uint32_t k = 0; k < cnt && 1U + k < sl; k++) {
            uint32_t a = (op == 1U) ? m + 4U * k : (op == 5U ? m + (k ? 4U : 0U) : m);
            nv_st3d_wr(t, a, d[1U + k]);
        }
    }
}

/* Walk a whole buffer of n dwords segment by segment (same segmentation as the bisect); returns the number
 * of segments seen.  Used by the host test; the kernel calls nv_st3d_seg per segment. */
static inline uint32_t nv_st3d_walk(struct nv_st3d *t, uint32_t want_sc, const uint32_t *d, uint32_t n)
{
    uint32_t i = 0, segs = 0;
    while (i < n) {
        uint32_t w = d[i], op = w >> 29, cnt = (w >> 16) & 0x1FFFU, sl;
        if (op == 1U || op == 3U || op == 5U) sl = 1U + cnt;
        else if (op == 4U) sl = 1U;
        else sl = 1U; /* unknown header: skip one dword (the bisect would send the rest unsplit) */
        if (sl > n - i) sl = n - i;
        nv_st3d_seg(t, want_sc, &d[i], sl);
        i += sl;
        segs++;
    }
    return segs;
}

#endif
