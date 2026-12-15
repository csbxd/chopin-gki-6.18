/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_DISP_BUS_H
#define CHOPIN_DISP_BUS_H

/* MT6885 DIS and CAM share MM bits 0 and 1. CAM step 1 requests
 * bits 0/2/4 in one write, then step 2 requests 1/3/5. On power-up
 * these two writes are reversed. A lone bit 0 or 1 can still indicate
 * display isolation. Only exempt the two complete CAM signatures.
 */
#define CHOPIN_DISP_MM_MASK	0x0f33d7c3U
static inline bool chopin_disp_mm_blocked(u32 req, u32 ack)
{
	u32 shared = req & 0x3f;
	u32 raw = (req >> 18) & 0x3f;

	if (shared == 0x15 || shared == 0x3f)
		req &= ~3U;
	/* RAWB shares bits 20/21 with DIS. Isolate A, B, C in that
	 * order and release C, B, A. Both A bits must already be set.
	 * Reject a standalone B request and all unrelated DIS requests.
	 */
	if (raw == 7 || raw == 15 || raw == 31 || raw == 63)
		req &= ~0x00300000U;
	return (req & CHOPIN_DISP_MM_MASK) ||
		(ack & CHOPIN_DISP_MM_MASK) == CHOPIN_DISP_MM_MASK;
}

/* ISP2 shares MM bits 14/15 with DIS. Only its two valid steps are
 * independent of display, and only while the first image block is
 * fully isolated and off. A standalone step 2 remains a hard stop.
 */
static inline bool chopin_disp_img_blocked(u32 req, u32 ack, u32 aux, u32 power)
{
	u32 img = req & 0xc000;

	if ((img == 0x4000 || img == 0xc000) && (aux & 0xbd7) == 0x300 &&
	    (power & 0x111f) == 0x1112)
		req &= ~0xc000U;
	return chopin_disp_mm_blocked(req, ack);
}

/* IPE's two MM steps overlap DIS. This board isolates IPE last
 * and releases it first. Require the full isolation signature and
 * powered-off state of both image islands, including the MM2 side.
 */
static inline bool chopin_disp_ipe_blocked(u32 req, u32 ack, u32 aux, u32 img1, u32 img2)
{
	u32 path = req & 0x3c000;

	if ((path == 0x1c000 || path == 0x3c000) && (aux & 0xbd7) == 0x300 &&
	    (img1 & 0x111f) == 0x1112 && (img2 & 0x111f) == 0x1112)
		req &= ~0x30000U;
	return chopin_disp_img_blocked(req, ack, aux, img1);
}
#endif
