// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the production JM governor decision with a single metrics owner. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint64_t u64;
#define lockdep_assert_held(lock) ((void)0)

struct devfreq_simple_ondemand_data {
	unsigned int upthreshold, downdifferential;
};

struct devfreq_dev_status {
	unsigned long total_time, busy_time, current_frequency;
};

struct kbase_device {
	struct devfreq_simple_ondemand_data ondemand_cfg;
	u8 peak_hold, high_load_polls;
};

#include "mali_ondemand.h"

static struct kbase_device gpu;

static bool sample(unsigned int mhz, unsigned int busy)
{
	struct devfreq_dev_status stat = {
		.total_time = 100000,
		.busy_time = busy * 1000,
		.current_frequency = mhz * 1000000UL,
	};

	return kbase_devfreq_hysteresis(&gpu, &stat, true);
}

static unsigned int down(void)
{
	return gpu.ondemand_cfg.upthreshold - gpu.ondemand_cfg.downdifferential;
}

int main(void)
{
	struct devfreq_dev_status short_poll = { 39062, 39062, 836000000 };
	struct devfreq_dev_status full = { 39063, 39063, 836000000 };
	struct devfreq_dev_status empty = { 0 };

	/* One isolated dip can be held. Alternating loads must still decay. */
	assert(!sample(715, 50));
	assert(!sample(715, 50));
	assert(!sample(715, 29) && down() == 15);
	assert(!sample(715, 29) && down() == 41);
	for (int i = 0; i < 8; ++i) {
		assert(!sample(715, 43));
		assert(!sample(715, 29) && down() == 41);
	}
	assert(!sample(715, 50));
	assert(!sample(715, 50));
	assert(!sample(715, 25) && down() == 41);

	/* Two consecutive busy peak samples request the LITTLE minimum. */
	assert(!sample(836, 48));
	assert(sample(836, 48));
	assert(!sample(836, 26) && down() == 15);
	assert(!sample(836, 26) && down() == 15);
	assert(!sample(836, 26) && down() == 41);
	assert(!sample(836, 60));
	assert(!sample(836, 0) && down() == 41);
	assert(!sample(795, 100));
	assert(!sample(836, 100));
	assert(!kbase_devfreq_hysteresis(&gpu, &empty, true));
	assert(!gpu.high_load_polls && !gpu.peak_hold);

	/* A short notifier window or compute-only sample breaks the pair. */
	assert(!kbase_devfreq_hysteresis(&gpu, &short_poll, true));
	assert(!kbase_devfreq_hysteresis(&gpu, &full, true));
	assert(kbase_devfreq_hysteresis(&gpu, &full, true));
	assert(!kbase_devfreq_hysteresis(&gpu, &full, false));
	assert(!kbase_devfreq_hysteresis(&gpu, &full, true));
	assert(kbase_devfreq_hysteresis(&gpu, &full, true));
	return 0;
}
