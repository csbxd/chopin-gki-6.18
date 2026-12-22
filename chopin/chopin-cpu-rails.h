/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_CPU_RAILS_H
#define CHOPIN_CPU_RAILS_H

/* Both MT6315 rails use absolute 6.25 mV units. The MT6359P selector
 * has a 500 mV offset. Keep the boot-only SP handoff outside this range.
 */
#define CPU_UV_STEP	6250
#define SRAM_ZERO	80
#define CPU_MIN		88
#define CPU_BOOT	104
#define CPU_CEILING	142
#define SRAM_FLOOR	120
#define SRAM_MARGIN	16
#define SRAM_MAX_DIFF	40
#define MAX_MOVE	8
#define RAIL_STEPS	20

struct chopin_rails {
	int cpu, sram;
};

static inline int target_sram(int cpu)
{
	return cpu + SRAM_MARGIN < SRAM_FLOOR ? SRAM_FLOOR : cpu + SRAM_MARGIN;
}

static inline int valid_rails(struct chopin_rails r)
{
	return r.cpu >= CPU_MIN && r.cpu <= CPU_CEILING &&
	       r.sram >= target_sram(r.cpu) && r.sram <= r.cpu + SRAM_MAX_DIFF;
}

/* Move one rail. The caller must confirm BOTH monitors before advancing.
 * At the floor several consecutive core steps can share a single SRAM value.
 */
static inline int next_rail(struct chopin_rails *r, int target)
{
	int cpu, sram;

	if (target < CPU_MIN || target > CPU_CEILING || !valid_rails(*r))
		return -1;
	if (target > r->cpu) {
		cpu = target - r->cpu > MAX_MOVE ? r->cpu + MAX_MOVE : target;
		sram = target_sram(cpu);
		if (r->sram < sram)
			r->sram = sram;
		else
			r->cpu = cpu;
	} else if (r->sram > target_sram(r->cpu)) {
		sram = target_sram(r->cpu);
		r->sram -= r->sram - sram > MAX_MOVE ? MAX_MOVE : r->sram - sram;
	} else if (target < r->cpu) {
		r->cpu -= r->cpu - target > MAX_MOVE ? MAX_MOVE : r->cpu - target;
	} else {
		return 0;
	}
	return valid_rails(*r) ? 1 : -1;
}

#endif
