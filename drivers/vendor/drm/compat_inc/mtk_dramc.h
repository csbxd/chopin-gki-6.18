#ifndef _CHOPIN_MTK_DRAMC_H_
#define _CHOPIN_MTK_DRAMC_H_
enum DDRTYPE { TYPE_DDR1 = 1, TYPE_LPDDR2, TYPE_LPDDR3, TYPE_PCDDR3, TYPE_LPDDR4, TYPE_LPDDR4X, TYPE_LPDDR4P, TYPE_LPDDR5 };
static inline int get_ddr_type(void) { return TYPE_LPDDR4X; }
static inline int get_dram_data_rate(void) { return 4266; }
static inline int dram_steps_freq(unsigned int step) { return 4266; }
static inline int get_emi_ch_num(void) { return 4; }
static inline unsigned int get_dram_type(void) { return TYPE_LPDDR4X; }
#endif
