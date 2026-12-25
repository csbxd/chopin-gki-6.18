#ifndef _CHOPIN_PMIC_API_BUCK_H_
#define _CHOPIN_PMIC_API_BUCK_H_
static inline unsigned int pmic_config_interface(unsigned int RegNum, unsigned int val, unsigned int MASK, unsigned int SHIFT) { return 0; }
static inline unsigned int pmic_read_interface(unsigned int RegNum, unsigned int *val, unsigned int MASK, unsigned int SHIFT) { if (val) *val = 0; return 0; }
#endif
