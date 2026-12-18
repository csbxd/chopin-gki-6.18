/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_CPU_RAILS_H
#define CHOPIN_CPU_RAILS_H

/* Both fields are in 6.25 mV units relative to zero. The MT6359P
 * selector itself has a 500 mV offset. The range below is specific to
 * the measured PP/VBUCK1 + VSRAM_PROC1 pair on this handset.
 */
#define CPU_UV_STEP	6250
#define SRAM_ZERO	80
#define CPU_MIN		104
#define CPU_BOOT	104
#define CPU_CEILING	142
#define SRAM_MARGIN	16
#define MAX_MOVE	8
#define RAIL_STEPS	12

struct chopin_rails {
	int cpu, sram;
};

static inline int valid_rails(struct chopin_rails r)
{
	return r.cpu >= CPU_MIN && r.cpu <= CPU_CEILING &&
	       r.sram >= r.cpu + SRAM_MARGIN && r.sram <= r.cpu + SRAM_MARGIN + MAX_MOVE &&
	       r.sram <= CPU_CEILING + SRAM_MARGIN;
}

/* Return one physically ordered step. A changed rail has to be observed
 * at its new level before asking for the next step. Raising SRAM comes
 * first on ascent and lowering the core comes first on descent.
 */
static inline int next_rail(struct chopin_rails *r, int target)
{
	int gap;

	if (target < CPU_MIN || target > CPU_CEILING || !valid_rails(*r))
		return -1;
	gap = r->sram - r->cpu;
	if (gap > SRAM_MARGIN) {
		if (target > r->cpu) {
			r->cpu = r->sram - SRAM_MARGIN;
			if (r->cpu > target)
				r->cpu = target;
		} else {
			r->sram = r->cpu + SRAM_MARGIN;
		}
	} else if (target > r->cpu) {
		r->sram += target - r->cpu > MAX_MOVE ? MAX_MOVE : target - r->cpu;
	} else if (target < r->cpu) {
		r->cpu -= r->cpu - target > MAX_MOVE ? MAX_MOVE : r->cpu - target;
	} else {
		return 0;
	}
	return valid_rails(*r) ? 1 : -1;
}

#endif
