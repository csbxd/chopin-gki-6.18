// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include "../drivers/vendor/drm/mediatek/chopin_idle.h"

int main(void)
{
	assert(!chopin_idle_allowed(true));
	assert(!chopin_idle_allowed(false));
	assert(chopin_remaining_ns(17, 17000000) == 0);
	assert(chopin_remaining_ns(17, UINT64_MAX) == 0);
	assert(chopin_remaining_ns(5000, 1) == 4999999999ULL);
	for (int entering = 0; entering <= 1; entering++) {
		for (int rc = -5; rc <= 1; rc++) {
			bool idle = !entering, vblank = entering;

			if (chopin_idle_commit(rc)) {
				vblank = !entering;
				idle = entering;
			}
			assert(idle == (rc ? !entering : entering));
			assert(vblank != idle);
		}
	}
}
