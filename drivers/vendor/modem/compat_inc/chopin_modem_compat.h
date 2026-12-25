#ifndef __CHOPIN_MODEM_COMPAT_H__
#define __CHOPIN_MODEM_COMPAT_H__
#include <linux/version.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/time.h>
#include <linux/ktime.h>
#include <linux/timer.h>
#include <linux/io.h>
#include <linux/vmalloc.h>
#include <linux/device.h>
#include <linux/pm_wakeup.h>
#include <linux/proc_fs.h>
#include <linux/netdevice.h>
#include <linux/sched/clock.h>
#include <linux/arm-smccc.h>
#ifndef MTK_SIP_SMC_AARCH_BIT
#define MTK_SIP_SMC_AARCH_BIT		0x40000000
#endif
#ifndef MTK_SIP_KERNEL_CCCI_CONTROL
#define MTK_SIP_KERNEL_CCCI_CONTROL	(0x82000505 | MTK_SIP_SMC_AARCH_BIT)
#endif
#ifndef MTK_SIP_EMIMPU_CONTROL
#define MTK_SIP_EMIMPU_CONTROL		(0x8200050B | MTK_SIP_SMC_AARCH_BIT)
#endif
#ifndef MTK_SIP_KERNEL_SPM_ARGS
#define MTK_SIP_KERNEL_SPM_ARGS		(0x8200022A | MTK_SIP_SMC_AARCH_BIT)
#endif

#ifndef ioremap_nocache
#define ioremap_nocache(addr, size) ioremap((addr), (size))
#endif

#ifndef del_timer
#define del_timer(t) timer_delete(t)
#endif
#ifndef del_timer_sync
#define del_timer_sync(t) timer_delete_sync(t)
#endif

#ifndef netif_rx_ni
#define netif_rx_ni(skb) netif_rx(skb)
#endif

struct chopin_timeval {
	long tv_sec;
	long tv_usec;
};
#define timeval chopin_timeval
static inline void do_gettimeofday(struct chopin_timeval *tv)
{
	struct timespec64 ts;
	ktime_get_real_ts64(&ts);
	tv->tv_sec = (long)ts.tv_sec;
	tv->tv_usec = (long)(ts.tv_nsec / 1000);
}

/* Kernel 6.18 class_create takes 1 arg */
#define CHOPIN_CLASS_CREATE_1(name) class_create(name)
#define CHOPIN_CLASS_CREATE_2(owner, name) class_create(name)
#define CHOPIN_GET_CC_MACRO(_1, _2, NAME, ...) NAME
#define chopin_class_create(...) CHOPIN_GET_CC_MACRO(__VA_ARGS__, CHOPIN_CLASS_CREATE_2, CHOPIN_CLASS_CREATE_1)(__VA_ARGS__)

/* Wakeup source compat: allocate dynamically on 6.18 */
static inline struct wakeup_source *chopin_ws_register(const char *name)
{
	return wakeup_source_register(NULL, name);
}
static inline void chopin_ws_unregister(struct wakeup_source *ws)
{
	if (ws)
		wakeup_source_unregister(ws);
}

/* Boot mode: 0 = NORMAL_BOOT */
#ifndef NORMAL_BOOT
#define NORMAL_BOOT 0
#define META_BOOT 1
#define RECOVERY_BOOT 2
#define SW_REBOOT 3
#define FACTORY_BOOT 4
#define ADVMETA_BOOT 5
#define ATE_FACTORY_BOOT 6
#define ALARM_BOOT 7
#define KERNEL_POWER_OFF_CHARGING_BOOT 8
#define LOW_POWER_OFF_CHARGING_BOOT 9
#endif
static inline unsigned int get_boot_mode(void) { return NORMAL_BOOT; }

/* AEE / MET / PBM / EMI / SPM / DVFSRC stubs for GKI 6.18 */
#define DB_OPT_DEFAULT 0
#define DB_OPT_FTRACE 0
#define DB_OPT_DUMMY_DUMP 0
#define aee_kernel_warning_api(file, line, db_opt, mod, fmt, ...) pr_warn("ccci_aee_warn: " fmt, ##__VA_ARGS__)
#define aee_kernel_exception_api(file, line, db_opt, mod, fmt, ...) pr_err("ccci_aee_exc: " fmt, ##__VA_ARGS__)
#define aee_kernel_reminding_api(file, line, db_opt, mod, fmt, ...) pr_warn("ccci_aee_rem: " fmt, ##__VA_ARGS__)
#define aee_sram_fiq_log(msg) do { } while (0)
#define aed_md_exception_api(log, log_size, phy, phy_size, detail, db_opt) do { pr_err("ccci_md_ee: %s\n", detail ? detail : ""); } while (0)
#define aed_md32_exception_api(log, log_size, phy, phy_size, detail, db_opt) do { } while (0)
#define aed_combo_exception_api(log, log_size, phy, phy_size, detail, db_opt) do { } while (0)
#define aed_common_exception_api(assert_type, log, log_size, phy, phy_size, detail, db_opt) do { } while (0)
#define met_tag_oneshot(id, name, val) do { } while (0)
#define met_tag_start(id, name) do { } while (0)
#define met_tag_end(id, name) do { } while (0)

enum pbm_kicker { KR_MD1 = 0, KR_MD3 = 1 };
enum clk_buf_id { CLK_BUF_BB_MD = 0 };
enum subsys_id { SYS_MD1 = 0 };

/* Direct MT6893 MD1 SCPSYS power control implemented in chopin_md1_pwr.c */
int chopin_spm_mtcmos_ctrl_md1(int state);
#define spm_mtcmos_ctrl_md1(s) chopin_spm_mtcmos_ctrl_md1(s)
void chopin_vmd1_pmic_setting_on(void);
void chopin_vmd1_pmic_setting_off(void);
#define vmd1_pmic_setting_on() chopin_vmd1_pmic_setting_on()
#define vmd1_pmic_setting_off() chopin_vmd1_pmic_setting_off()

static inline void register_pg_callback(void *cb) { }
static inline void mtk_emimpu_prehandle_register(void *cb) { }
static inline void mtk_devapc_register_vio_callback(void *cb) { }
static inline int get_battery_voltage(void) { return 4200; }
static inline int bat_get_bat_voltage(void) { return 4200; }
static inline int pmic_get_battery_voltage(void) { return 4200; }
static inline int pmic_get_auxadc_value(int list) { return 0; }
static inline int clk_buf_ctrl(int id, bool on) { return 0; }
static inline int mtk_ccci_get_tx_power_limit(void) { return 0; }
static inline unsigned int mt_get_dram_type(void) { return 0; }
static inline int set_emi_mpu_region_info(void *info) { return 0; }
static inline int emi_mpu_set_protection(void *info) { return 0; }
static inline int get_devinfo_with_index(unsigned int index) { return 0; }
static inline unsigned int mt_get_chip_hw_code(void) { return 0x6893; }
static inline unsigned int mt_get_chip_sw_ver(void) { return 0; }
static inline int mtk_dvfsrc_query_opp_info(u32 id) { return 0; }
static inline void mtk_pm_qos_add_request(void *req, int cls, int val) { }
static inline void mtk_pm_qos_update_request(void *req, int val) { }
static inline void mtk_pm_qos_remove_request(void *req) { }
static inline void register_devapc_vio_callback(void *cb) { }
static inline void register_devapc_power_callback(void *cb) { }
static inline int is_meta_mode(void) { return 0; }
static inline int is_advanced_meta_mode(void) { return 0; }
static inline int ccci_rpc_get_gpio_val(int num) { return 0; }
static inline int ccci_rpc_get_adc_val(int num) { return 0; }
static inline void dump_last_bm(char *buf, unsigned int len) { }
static inline int get_dynamic_ddr_freq(void) { return 3200; }
static inline int vcorefs_get_curr_ddr(void) { return 3200; }
static inline unsigned long long get_max_DRAM_size(void) { return 0x200000000ULL; }
static inline phys_addr_t mtk_mem_base(void) { return 0x40000000ULL; }
static inline int register_low_battery_notify(void *cb, int prio) { return 0; }
static inline int register_battery_percent_notify(void *cb, int prio) { return 0; }
static inline int register_battery_oc_notify(void *cb, int prio) { return 0; }
static inline char *get_env(const char *name) { return NULL; }
static inline int set_env(char *name, char *value) { return 0; }
static inline void mt_rtc_get_time(void *tm) { }
static inline int hw_watchpoint_register(void *wp) { return 0; }
static inline void inform_nfc_vsim_change(int md_id, int md_state, int vsim_state) { }
static inline int update_userlimit_cpu_freq(int kicker, int num_cluster, void *freq_limit) { return 0; }
static inline int update_userlimit_cpu_core(int kicker, int num_cluster, void *core_limit) { return 0; }


#include <linux/rtc.h>
struct compat_timeval {
	s32 tv_sec;
	s32 tv_usec;
};
#define rtc_time_to_tm(time, tm) rtc_time64_to_tm((time64_t)(time), (tm))
#define time_to_tm(t, off, res) time64_to_tm((time64_t)(t), (off), (res))


void *vmap_reserved_mem(phys_addr_t start, phys_addr_t size, pgprot_t prot);
void __inval_dcache_area(void *addr, size_t len);
void netif_rx_list_ni(struct list_head *head);
int set_rps_map(struct netdev_rx_queue *queue, unsigned long rps_value);
bool crystal_exist_status(void);
void init_md_section_level(enum pbm_kicker kicker);
void ccmni_clr_flush_timer(void);
int gpio_set_debounce(unsigned int gpio, unsigned int debounce);
int switch_sim_mode(int id, char *buf, unsigned int len);
unsigned int get_sim_switch_type(void);
unsigned int mt_irq_get_pending(unsigned int irq);

#endif
