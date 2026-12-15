// SPDX-License-Identifier: GPL-2.0-only
/* Run the exact selector planner against every possible intermediate pair. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../chopin/chopin-cpu-rails.h"

int main(void)
{
	int valid = 0, rejected = 0, longest = 0;

	for (int cpu = 100; cpu <= 146; cpu++) {
		for (int sram = 116; sram <= 165; sram++) {
			for (int target = 101; target <= 144; target++) {
				struct chopin_rails r = { cpu, sram };
				int n = 0;

				if (cpu < 104 || cpu > 142 || target < 104 || target > 142 ||
				    sram < cpu + 16 || sram > cpu + 24 || sram > 158) {
					assert(next_rail(&r, target) < 0);
					assert(cpu == r.cpu && sram == r.sram);
					rejected++;
					continue;
				}
				for (;;) {
					struct chopin_rails old = r;
					int rc = next_rail(&r, target);

					assert(rc >= 0);
					if (!rc)
						break;
					assert(++n <= RAIL_STEPS);
					assert((r.sram != old.sram) != (r.cpu != old.cpu));
					assert(abs(r.cpu - old.cpu) <= 8 && abs(r.sram - old.sram) <= 8);
					assert(r.cpu >= 104 && r.cpu <= 142 && r.sram <= 158);
					assert(r.sram - r.cpu >= 16 && r.sram - r.cpu <= 24);
					assert(abs(r.cpu - target) <= abs(old.cpu - target));
				}
				assert(r.cpu == target && r.sram == target + 16);
				if (longest < n)
					longest = n;
				valid++;
			}
		}
	}
	printf("valid=%d rejected=%d longest=%d\n", valid, rejected, longest);
	return 0;
}
