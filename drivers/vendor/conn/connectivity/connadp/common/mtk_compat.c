// SPDX-License-Identifier: GPL-2.0
#include <linux/chopin_bus.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/types.h>

#include "mtk_disp_notify.h"

/* Bus ABI from drm/compat_inc/drm/mi_disp_notifier.h (private to DRM). */
#define MI_DISP_DPMS_EVENT       0x01
#define MI_DISP_DPMS_EARLY_EVENT 0x02
#define MI_DISPLAY_PRIMARY       0
#define MI_DISP_DPMS_ON          0
#define MI_DISP_DPMS_POWERDOWN   5

struct mi_disp_notifier {
	int disp_id;
	void *data;
};

/* MI sends a display ID and a borrowed pointer to a DPMS mode. All MTK
 * clients (conninfra, WLAN and BT) expect a pointer to a blank code.
 */
static BLOCKING_NOTIFIER_HEAD(disp_notifier_list);
static DEFINE_MUTEX(disp_lock);
static unsigned int disp_clients;

static int mtk_disp_notify(struct notifier_block *nb, unsigned long event, void *v)
{
	const struct mi_disp_notifier *mi = v;
	unsigned long action;
	int blank;

	if (event == MI_DISP_DPMS_EVENT)
		action = MTK_DISP_EVENT_BLANK;
	else if (event == MI_DISP_DPMS_EARLY_EVENT)
		action = MTK_DISP_EARLY_EVENT_BLANK;
	else
		return NOTIFY_DONE;

	if (!mi || mi->disp_id != MI_DISPLAY_PRIMARY || !mi->data)
		return NOTIFY_DONE;

	switch (*(const int *)mi->data) {
	case MI_DISP_DPMS_ON:
		blank = MTK_DISP_BLANK_UNBLANK;
		break;
	case MI_DISP_DPMS_POWERDOWN:
		blank = MTK_DISP_BLANK_POWERDOWN;
		break;
	default:
		return NOTIFY_DONE;
	}
	return blocking_notifier_call_chain(&disp_notifier_list, action, &blank);
}

static struct notifier_block disp_bridge = {
	.notifier_call = mtk_disp_notify,
};

int mtk_disp_notifier_register(const char *source, struct notifier_block *nb)
{
	int ret;

	mutex_lock(&disp_lock);
	ret = blocking_notifier_chain_register(&disp_notifier_list, nb);
	if (ret)
		goto out;
	if (!disp_clients) {
		ret = chopin_bus_disp_register_notifier(&disp_bridge);
		if (ret) {
			blocking_notifier_chain_unregister(&disp_notifier_list, nb);
			goto out;
		}
	}
	disp_clients++;
out:
	mutex_unlock(&disp_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_disp_notifier_register);

int mtk_disp_notifier_unregister(struct notifier_block *nb)
{
	int ret;

	mutex_lock(&disp_lock);
	ret = blocking_notifier_chain_unregister(&disp_notifier_list, nb);
	if (!ret && !--disp_clients)
		ret = chopin_bus_disp_unregister_notifier(&disp_bridge);
	mutex_unlock(&disp_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(mtk_disp_notifier_unregister);

MODULE_DESCRIPTION("MediaTek connectivity adapters for Chopin");

/* Minimal EMI MPU stubs used by the downstream gen4m plat_priv.c. */
struct emimpu_region_t {
unsigned long long start;
unsigned long long end;
unsigned int rg_num;
bool lock;
unsigned int *apc;
};

int mtk_emimpu_init_region(struct emimpu_region_t *rg_info, unsigned int rg_num);

int mtk_emimpu_init_region(struct emimpu_region_t *rg_info, unsigned int rg_num)
{
return 0;
}
EXPORT_SYMBOL(mtk_emimpu_init_region);

int mtk_emimpu_set_addr(struct emimpu_region_t *rg_info,
unsigned long long start, unsigned long long end);

int mtk_emimpu_set_addr(struct emimpu_region_t *rg_info,
unsigned long long start, unsigned long long end)
{
return 0;
}
EXPORT_SYMBOL(mtk_emimpu_set_addr);

int mtk_emimpu_set_apc(struct emimpu_region_t *rg_info,
       unsigned int d_num, unsigned int apc);

int mtk_emimpu_set_apc(struct emimpu_region_t *rg_info,
       unsigned int d_num, unsigned int apc)
{
return 0;
}
EXPORT_SYMBOL(mtk_emimpu_set_apc);

int mtk_emimpu_lock_region(struct emimpu_region_t *rg_info, bool lock);

int mtk_emimpu_lock_region(struct emimpu_region_t *rg_info, bool lock)
{
return 0;
}
EXPORT_SYMBOL(mtk_emimpu_lock_region);

int mtk_emimpu_set_protection(struct emimpu_region_t *rg_info);

int mtk_emimpu_set_protection(struct emimpu_region_t *rg_info)
{
return 0;
}
EXPORT_SYMBOL(mtk_emimpu_set_protection);

int mtk_emimpu_free_region(struct emimpu_region_t *rg_info);

int mtk_emimpu_free_region(struct emimpu_region_t *rg_info)
{
return 0;
}
EXPORT_SYMBOL(mtk_emimpu_free_region);
