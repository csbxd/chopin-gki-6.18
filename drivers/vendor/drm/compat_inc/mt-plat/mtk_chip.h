#ifndef _CHOPIN_MTK_CHIP_H_
#define _CHOPIN_MTK_CHIP_H_
enum chip_sw_ver { CHIP_SW_VER_01 = 0x0000, CHIP_SW_VER_02 = 0x0001 };
static inline enum chip_sw_ver mt_get_chip_sw_ver(void) { return CHIP_SW_VER_01; }
static inline unsigned int mt_get_chip_hw_code(void) { return 0x6893; }
#endif
