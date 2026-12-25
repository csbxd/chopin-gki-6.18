#ifndef CHOPIN_MTK_GPU_UTIL_STUB_H
#define CHOPIN_MTK_GPU_UTIL_STUB_H
#include <linux/types.h>
typedef struct {
	unsigned int id;
	const char *name;
	unsigned int value;
	int overflow;
} GPU_PMU;
static inline bool mtk_get_gpu_loading(unsigned int *pLoading) { if (pLoading) *pLoading = 0; return true; }
static inline bool mtk_get_gpu_block(unsigned int *pBlock) { if (pBlock) *pBlock = 0; return true; }
static inline bool mtk_get_gpu_idle(unsigned int *pIdle) { if (pIdle) *pIdle = 100; return true; }
#endif
