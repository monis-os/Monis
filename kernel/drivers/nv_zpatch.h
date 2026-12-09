/* Pure pushbuffer walker for the "linear RT + zeta" workaround.  No kernel dependencies, so it can be
 * unit-tested on the host (see the Fermi+ restriction described at nv_linear_rt_zeta_workaround).
 *
 * Header format: op bits 31:29, count bits 28:16, subchannel bits 15:13, method dword index bits 11:0
 * (method address = idx * 4).  op 1 INC, 3 NON_INC, 4 IMMD (13-bit data in the count field, no data
 * dwords), 5 ONE_INC.  Anything else (op 7 END_PB_SEGMENT, 0, 2, 6) stops the walk.
 */
#ifndef NV_ZPATCH_H
#define NV_ZPATCH_H

#include <stdint.h>
#include <stdbool.h>

#define NV_ZP_RT0_TILEMODE 0x814U  /* RT(0) tile_mode, 6th data dword of the RT0 block at 0x800 */
#define NV_ZP_ZETA_ENABLE  0x1538U
#define NV_ZP_CLEAR_BUFS   0x19D0U

struct nv_zp_state {
    bool     rt0_linear;
    bool     zeta_forced_off;
    uint32_t zeta_off;         /* ZETA_ENABLE writes forced to 0 */
    uint32_t clear_masked;     /* CLEAR_BUFFERS writes with depth/stencil bits removed */
    uint32_t rt0_linear_seen;  /* writes of RT0 tile_mode that carried the linear flag */
};

/* Apply the rules to one 3D-subchannel method write; returns the (possibly rewritten) value. */
static inline uint32_t nv_zp_apply(struct nv_zp_state *st, uint32_t a, uint32_t v, uint32_t *patched)
{
    if (a == NV_ZP_RT0_TILEMODE) {
        st->rt0_linear = (v & 0x1000U) != 0U;
        if (st->rt0_linear) st->rt0_linear_seen++;
    } else if (a == NV_ZP_ZETA_ENABLE) {
        if (v != 0U) {
            if (st->rt0_linear) {
                st->zeta_forced_off = true;
                st->zeta_off++;
                (*patched)++;
                return 0U;
            }
            st->zeta_forced_off = false;
        }
    } else if (a == NV_ZP_CLEAR_BUFS) {
        if (st->rt0_linear && (v & 0x3U) != 0U) {
            st->clear_masked++;
            (*patched)++;
            return v & ~0x3U; /* a result of 0 is a harmless empty clear */
        }
    }
    return v;
}

/* Walk n dwords of pushbuffer dw[] in place.  Never reads or writes at or beyond dw[n].  Returns the
 * number of dwords patched.  Bounded: every iteration advances i by at least 1. */
static inline uint32_t nv_zpatch_walk(uint32_t *dw, uint32_t n, struct nv_zp_state *st)
{
    uint32_t i = 0, patched = 0;
    while (i < n) {
        uint32_t w = dw[i], op = w >> 29, cnt = (w >> 16) & 0x1FFFU, sc = (w >> 13) & 7U, m = (w & 0xFFFU) << 2;
        if (op == 4U) {
            if (sc == 0U) {
                uint32_t nv = nv_zp_apply(st, m, cnt, &patched);
                if (nv != cnt) dw[i] = (w & ~(0x1FFFU << 16)) | ((nv & 0x1FFFU) << 16);
            }
            i += 1U;
        } else if (op == 1U || op == 3U || op == 5U) {
            uint32_t avail = n - i - 1U;
            uint32_t lim = cnt < avail ? cnt : avail;
            if (sc == 0U) {
                for (uint32_t k = 0; k < lim; k++) {
                    uint32_t a = (op == 1U) ? m + 4U * k : (op == 5U ? m + (k ? 4U : 0U) : m);
                    dw[i + 1U + k] = nv_zp_apply(st, a, dw[i + 1U + k], &patched);
                }
            }
            i += 1U + cnt; /* cnt > avail ends the loop (i >= n) */
        } else {
            break;
        }
    }
    return patched;
}

#endif
