/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_IDLE_H
#define CHOPIN_IDLE_H
/* DIS must stay active for upstream mtk_iommu. */
static inline bool chopin_idle_allowed(bool requested)
{
	(void)requested;
	return false;
}

static inline unsigned long long chopin_remaining_ns(unsigned long long ms,
						    unsigned long long elapsed)
{
	unsigned long long interval = ms * 1000000ULL;

	return elapsed < interval ? interval - elapsed : 0;
}

static inline bool chopin_idle_commit(int rc)
{
	return rc == 0;
}

/* Logical CRTC references control admission. Temporary commit references
 * keep the clocks alive without independently admitting interrupts.
 */
struct chopin_votes {
	unsigned int temporary;
	bool held;
};

static inline bool chopin_can_drop(struct chopin_votes v, int crtc, int isr)
{
	return v.held && !v.temporary && !crtc && !isr;
}
#endif
