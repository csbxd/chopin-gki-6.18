#ifndef _CHOPIN_SMI_PUBLIC_H_
#define _CHOPIN_SMI_PUBLIC_H_
#include <linux/types.h>
#define SMI_LARB0 0
#define SMI_LARB1 1
#define SMI_LARB_NON_SEC_CON 0x380
int chopin_disp_smi_enable(int larb_id, const char *user);
int chopin_disp_smi_disable(int larb_id, const char *user);
static inline s32 smi_bus_prepare_enable(const u32 larb_id, const char *user)
{
	return chopin_disp_smi_enable(larb_id, user);
}
static inline s32 smi_bus_disable_unprepare(const u32 larb_id, const char *user)
{
	return chopin_disp_smi_disable(larb_id, user);
}
static inline s32 smi_debug_bus_hang_detect(bool gce, char *user) { return 0; }
#endif
