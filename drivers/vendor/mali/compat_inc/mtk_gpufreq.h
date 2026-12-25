#ifndef CHOPIN_MTK_GPUFREQ_STUB_H
#define CHOPIN_MTK_GPUFREQ_STUB_H
#include <linux/types.h>
extern u32 chopin_mfg_get_cur_freq(void);

static const unsigned int chopin_gpu_opp_khz[] = {
	836000, 825000, 815000, 805000, 795000, 785000, 775000, 765000,
	755000, 745000, 735000, 725000, 715000, 705000, 695000, 685000,
	675000, 654000, 634000, 614000, 593000, 573000, 553000, 532000,
	512000, 492000, 471000, 451000, 431000, 410000, 390000, 370000,
	350000,
};

static inline unsigned int mt_gpufreq_get_dvfs_table_num(void)
{
	return sizeof(chopin_gpu_opp_khz) / sizeof(chopin_gpu_opp_khz[0]);
}

static inline unsigned int mt_gpufreq_get_freq_by_idx(int idx)
{
	if (idx < 0)
		idx = 0;
	if (idx >= (int)mt_gpufreq_get_dvfs_table_num())
		idx = (int)mt_gpufreq_get_dvfs_table_num() - 1;
	return chopin_gpu_opp_khz[idx];
}

static inline unsigned int mt_gpufreq_get_cur_freq_index(void)
{
	u32 khz = chopin_mfg_get_cur_freq();
	unsigned int i, n = mt_gpufreq_get_dvfs_table_num();

	if (!khz)
		return n - 1;
	for (i = 0; i < n; i++) {
		if (khz >= chopin_gpu_opp_khz[i])
			return i;
	}
	return n - 1;
}

static inline unsigned int mt_gpufreq_get_shader_present(void) { return 0x660067; }
static inline bool mt_gpufreq_not_ready(void) { return false; }
#endif
