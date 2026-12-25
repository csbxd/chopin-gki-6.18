#ifndef _CHOPIN_MMDVFS_PMQOS_H_
#define _CHOPIN_MMDVFS_PMQOS_H_
#include <linux/plist.h>
#include <linux/notifier.h>
#include <linux/types.h>
#define VIRTUAL_DISP 0
#define BW_COMP_NONE 0
#define BW_COMP_DEFAULT 1
#define PM_QOS_DISP_FREQ 0
#define PM_QOS_MM_MEMORY_BANDWIDTH 1
#define PM_QOS_DISP_FREQ_DEFAULT_VALUE 0
#define SMI_PMQOS_ENC(larb, port) (((larb) << 16) | (port))
struct mm_qos_request {
	struct plist_node owner_node;
	u32 master_id;
	u32 bw_value;
	u32 hrt_value;
	u32 comp_type;
	bool init;
	bool updated;
};
static inline s32 mm_qos_add_request(struct plist_head *owner_list, struct mm_qos_request *req, u32 master_id) { return 0; }
static inline s32 mm_qos_set_request(struct mm_qos_request *req, u32 bw_value, u32 hrt_value, u32 comp_type) { return 0; }
static inline s32 mm_qos_set_bw_request(struct mm_qos_request *req, u32 bw_value, u32 comp_type) { return 0; }
static inline s32 mm_qos_set_hrt_request(struct mm_qos_request *req, u32 hrt_value) { return 0; }
static inline void mm_qos_update_all_request(struct plist_head *owner_list) { }
static inline void mm_qos_remove_all_request(struct plist_head *owner_list) { }
static inline void mm_qos_update_all_request_zero(struct plist_head *owner_list) { }
static inline s32 mm_hrt_get_available_hrt_bw(u32 master_id) { return 8000; }
static inline s32 mm_hrt_add_bw_throttle_notifier(struct notifier_block *nb) { return 0; }
static inline s32 mm_hrt_remove_bw_throttle_notifier(struct notifier_block *nb) { return 0; }
static inline u32 get_virtual_port(u32 port) { return port; }
static inline int mmdvfs_qos_get_freq_steps(u32 pm_qos_class, u64 *freq_steps, u32 *step_size)
{
	if (freq_steps && step_size) {
		freq_steps[0] = 273;
		freq_steps[1] = 364;
		freq_steps[2] = 458;
		freq_steps[3] = 546;
		*step_size = 4;
	}
	return 0;
}
static inline u64 mmdvfs_qos_get_freq(u32 pm_qos_class) { return 546; }
#endif
#ifndef PM_QOS_DDR_OPP_DEFAULT_VALUE
#define PM_QOS_DDR_OPP_DEFAULT_VALUE 0
#define PM_QOS_VCORE_OPP_DEFAULT_VALUE 0
#define PM_QOS_VCORE_DVFS_FORCE_OPP_DEFAULT_VALUE 0
#define PM_QOS_MM_FREQ_DEFAULT_VALUE 0
#define MAX_FREQ_STEP 8
#define BW_THROTTLE_START 1
#define BW_THROTTLE_END 2
#endif
