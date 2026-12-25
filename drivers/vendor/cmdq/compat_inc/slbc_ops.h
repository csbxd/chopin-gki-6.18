#pragma once
#define FG_POWER	BIT(0)
#define MAX_FREQ_STEP	10
#define CORE_NUM	2
struct slbc_data {
	unsigned int uid;
	unsigned int type;
	unsigned int flag;
	ssize_t size;
	unsigned int paddr;
	void __iomem *vaddr;
	unsigned int slot_used;
	void *config;
	int ref;
	int pwr_ref;
	struct slbc_ops *ops;
};
enum { UID_MM_VENC = 0, UID_MM_VDEC = 1, TP_BUFFER = 0 };
static inline int slbc_request(struct slbc_data *d) { return -ENODEV; }
static inline int slbc_release(struct slbc_data *d) { return 0; }
static inline int slbc_status(struct slbc_data *d) { return 0; }
static inline int slbc_power_on(struct slbc_data *d) { return 0; }
static inline int slbc_power_off(struct slbc_data *d) { return 0; }
