/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#include "gl_os.h"

#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
#include <uapi/linux/sched/types.h>
#include <linux/sched/task.h>
#include <linux/cpufreq.h>
#elif KERNEL_VERSION(4, 19, 0) <= CFG80211_VERSION_CODE
#include <cpu_ctrl.h>
#include <topo_ctrl.h>
#include <linux/soc/mediatek/mtk-pm-qos.h>
#include <helio-dvfsrc-opp.h>
#define pm_qos_add_request(_req, _class, _value) \
		mtk_pm_qos_add_request(_req, _class, _value)
#define pm_qos_update_request(_req, _value) \
		mtk_pm_qos_update_request(_req, _value)
#define pm_qos_remove_request(_req) \
		mtk_pm_qos_remove_request(_req)
#define pm_qos_request mtk_pm_qos_request
#define PM_QOS_DDR_OPP MTK_PM_QOS_DDR_OPP
#define ppm_limit_data cpu_ctrl_data
#else
#include <cpu_ctrl.h>
#include <topo_ctrl.h>
#include <linux/pm_qos.h>
#include <helio-dvfsrc-opp-mt6885.h>
#endif

#include "precomp.h"

#ifdef CONFIG_WLAN_MTK_EMI
#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
#include <soc/mediatek/emi.h>
#else
#include <memory/mediatek/emi.h>
#endif
#define	REGION_WIFI	26
#define WIFI_EMI_MEM_SIZE      0x140000
#define WIFI_EMI_MEM_OFFSET    0x2B0000
#define	DOMAIN_AP	0
#define	DOMAIN_CONN	2
#endif


#define MAX_CPU_FREQ (3 * 1024 * 1024) /* in kHZ */
#define MAX_CLUSTER_NUM  3
#define CPU_ALL_CORE (0xff)
#define CPU_BIG_CORE (0xf0)
#define CPU_LITTLE_CORE (CPU_ALL_CORE - CPU_BIG_CORE)

#define CONNSYS_VERSION_ID  0x20010101

enum ENUM_CPU_BOOST_STATUS {
	ENUM_CPU_BOOST_STATUS_INIT = 0,
	ENUM_CPU_BOOST_STATUS_START,
	ENUM_CPU_BOOST_STATUS_STOP,
	ENUM_CPU_BOOST_STATUS_NUM
};

static uint32_t u4EmiMetOffset = 0x247000;

uint32_t kalGetCpuBoostThreshold(void)
{
	DBGLOG(SW4, TRACE, "enter kalGetCpuBoostThreshold\n");
	/* 5, stands for 250Mbps */
	return 5;
}

int32_t kalCheckTputLoad(IN struct ADAPTER *prAdapter,
			 IN uint32_t u4CurrPerfLevel,
			 IN uint32_t u4TarPerfLevel,
			 IN int32_t i4Pending,
			 IN uint32_t u4Used)
{
	uint32_t pendingTh =
		CFG_TX_STOP_NETIF_PER_QUEUE_THRESHOLD *
		prAdapter->rWifiVar.u4PerfMonPendingTh / 100;
	uint32_t usedTh = (HIF_TX_MSDU_TOKEN_NUM / 2) *
		prAdapter->rWifiVar.u4PerfMonUsedTh / 100;
	return u4TarPerfLevel >= 3 &&
	       u4TarPerfLevel < prAdapter->rWifiVar.u4BoostCpuTh &&
	       i4Pending >= pendingTh &&
	       u4Used >= usedTh ?
	       TRUE : FALSE;
}

void kalSetTaskUtilMinPct(IN int pid, IN unsigned int min);

void kalSetTaskUtilMinPct(IN int pid, IN unsigned int min)
{
#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
	struct task_struct *p;
	struct sched_attr attr = {};
	int ret;

	if (pid <= 0 || min > 100)
		return;

	/* Match set_task_util_min_pct(): only the floor belongs to Wi-Fi.
	 * Both normal and boosted requests must preserve the task's ceiling.
	 */
	attr.sched_policy = -1;
	attr.sched_flags = SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN;
	attr.sched_util_min = (min * SCHED_CAPACITY_SCALE) / 100U;

	/* get task_struct */
	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (likely(p))
		get_task_struct(p);
	rcu_read_unlock();

	/* sched_setattr */
	if (likely(p)) {
		ret = sched_setattr(p, &attr);
		put_task_struct(p);
		if (ret)
			pr_debug_ratelimited("Wi-Fi task utilization floor failed: %d\n",
					     ret);
	}
#elif KERNEL_VERSION(4, 19, 0) <= CFG80211_VERSION_CODE
	/* TODO */
#else
	set_task_util_min_pct(pid, min);
#endif
}

/* The 4.14 PPM vote is per cluster, not per logical CPU. Serialize
 * the vote and monitor state across stop, reset and normal samples.
 */
static DEFINE_MUTEX(wlan_boost_lock);

#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
struct wlan_policy {
	struct cpufreq_policy *policy;
	struct freq_qos_request req;
};

static struct wlan_policy wlan_votes[MAX_CLUSTER_NUM];
static unsigned int wlan_vote_count;

static void wlan_drop_votes(void)
{
	while (wlan_vote_count) {
		struct wlan_policy *vote = &wlan_votes[--wlan_vote_count];

		freq_qos_remove_request(&vote->req);
		cpufreq_cpu_put(vote->policy);
		vote->policy = NULL;
	}
}
#endif

static int kalSetCpuFreq(int32_t freq)
{
#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
	unsigned int cpu, i;
	int ret;

	if (freq < 0) {
		wlan_drop_votes();
		return 0;
	}
	if (wlan_vote_count)
		return 0;

	for_each_possible_cpu(cpu) {
		struct cpufreq_policy *policy = cpufreq_cpu_get(cpu);
		struct wlan_policy *vote;

		if (!policy)
			continue;
		for (i = 0; i < wlan_vote_count; i++)
			if (wlan_votes[i].policy == policy)
				break;
		if (i < wlan_vote_count) {
			cpufreq_cpu_put(policy);
			continue;
		}
		if (i == ARRAY_SIZE(wlan_votes)) {
			cpufreq_cpu_put(policy);
			ret = -E2BIG;
			goto rollback;
		}
		vote = &wlan_votes[i];
		ret = freq_qos_add_request(&policy->constraints, &vote->req,
					   FREQ_QOS_MIN, freq);
		if (ret < 0) {
			cpufreq_cpu_put(policy);
			goto rollback;
		}
		vote->policy = policy;
		wlan_vote_count++;
	}
	return wlan_vote_count ? 0 : -ENODEV;

rollback:
	wlan_drop_votes();
	return ret;
#else
	int32_t i = 0;
	struct ppm_limit_data *freq_to_set;
	uint32_t u4ClusterNum = topo_ctrl_get_nr_clusters();

	freq_to_set = kmalloc_array(u4ClusterNum, sizeof(struct ppm_limit_data),
			GFP_KERNEL);
	if (!freq_to_set)
		return -ENOMEM;

	for (i = 0; i < u4ClusterNum; i++) {
		freq_to_set[i].min = freq;
		freq_to_set[i].max = freq;
	}

	update_userlimit_cpu_freq(CPU_KIR_WIFI,
		u4ClusterNum, freq_to_set);

	kfree(freq_to_set);
	return 0;
#endif
}

void kalSetDramBoost(IN struct ADAPTER *prAdapter, IN u_int8_t onoff);

void kalSetDramBoost(IN struct ADAPTER *prAdapter, IN u_int8_t onoff)
{
#if KERNEL_VERSION(5, 4, 0) <= CFG80211_VERSION_CODE
	/* TODO */
#else
	static struct pm_qos_request wifi_qos_request;

	KAL_ACQUIRE_MUTEX(prAdapter, MUTEX_BOOST_CPU);
	if (onoff == TRUE) {
		pr_info("Max Dram Freq start\n");
		pm_qos_add_request(&wifi_qos_request,
				   PM_QOS_DDR_OPP,
				   DDR_OPP_2);
		pm_qos_update_request(&wifi_qos_request, DDR_OPP_2);
	} else {
		pr_info("Max Dram Freq end\n");
		pm_qos_update_request(&wifi_qos_request, DDR_OPP_UNREQ);
		pm_qos_remove_request(&wifi_qos_request);
	}
	KAL_RELEASE_MUTEX(prAdapter, MUTEX_BOOST_CPU);
#endif
}

int32_t kalBoostCpu(IN struct ADAPTER *prAdapter,
		    IN uint32_t u4TarPerfLevel,
		    IN uint32_t u4BoostCpuTh)
{
	struct GLUE_INFO *prGlueInfo = NULL;
	int ret = 0;
	static u_int8_t fgRequested = ENUM_CPU_BOOST_STATUS_INIT;

	prGlueInfo = prAdapter->prGlueInfo;
	mutex_lock(&wlan_boost_lock);

	if (fgRequested == ENUM_CPU_BOOST_STATUS_INIT) {
		/* initially enable rps working at small cores */
#ifdef CONFIG_MTK_NET_RPS
		kalSetRpsMap(prGlueInfo, CPU_LITTLE_CORE);
#endif
		fgRequested = ENUM_CPU_BOOST_STATUS_STOP;
	}

	if (u4TarPerfLevel >= u4BoostCpuTh) {
		if (fgRequested == ENUM_CPU_BOOST_STATUS_STOP) {
			pr_info("kalBoostCpu start (%d>=%d)\n",
				u4TarPerfLevel, u4BoostCpuTh);
			ret = kalSetCpuFreq(MAX_CPU_FREQ);
			if (ret)
				goto out;
			fgRequested = ENUM_CPU_BOOST_STATUS_START;

			kalSetTaskUtilMinPct(prGlueInfo->u4TxThreadPid, 100);
			kalSetTaskUtilMinPct(prGlueInfo->u4RxThreadPid, 100);
			kalSetTaskUtilMinPct(prGlueInfo->u4HifThreadPid, 100);
#ifdef CONFIG_MTK_NET_RPS
			kalSetRpsMap(prGlueInfo, CPU_BIG_CORE);
#endif
			kalSetDramBoost(prAdapter, TRUE);
		}
	} else {
		if (fgRequested == ENUM_CPU_BOOST_STATUS_START) {
			pr_info("kalBoostCpu stop (%d<%d)\n",
				u4TarPerfLevel, u4BoostCpuTh);
			fgRequested = ENUM_CPU_BOOST_STATUS_STOP;

			kalSetTaskUtilMinPct(prGlueInfo->u4TxThreadPid, 0);
			kalSetTaskUtilMinPct(prGlueInfo->u4RxThreadPid, 0);
			kalSetTaskUtilMinPct(prGlueInfo->u4HifThreadPid, 0);
#ifdef CONFIG_MTK_NET_RPS
			kalSetRpsMap(prGlueInfo, CPU_LITTLE_CORE);
#endif
			kalSetCpuFreq(-1);
			kalSetDramBoost(prAdapter, FALSE);
		}
	}
	kalTraceInt(fgRequested == ENUM_CPU_BOOST_STATUS_START, "kalBoostCpu");
out:
	mutex_unlock(&wlan_boost_lock);
	return ret;
}

uint32_t kalGetEmiMetOffset(void)
{
	return u4EmiMetOffset;
}

void kalSetEmiMetOffset(uint32_t newEmiMetOffset)
{
	u4EmiMetOffset = newEmiMetOffset;
}

#ifdef CONFIG_WLAN_MTK_EMI
void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable)
{
}

void kalSetDrvEmiMpuProtection(phys_addr_t emiPhyBase, uint32_t offset,
			       uint32_t size)
{
	struct emimpu_region_t region;
	unsigned long long start = emiPhyBase + offset;
	unsigned long long end = emiPhyBase + offset + size - 1;
	int ret;

	DBGLOG(INIT, INFO, "emiPhyBase: 0x%p, offset: %d, size: %d\n",
				emiPhyBase, offset, size);

	ret = mtk_emimpu_init_region(&region, 18);
	if (ret) {
		DBGLOG(INIT, ERROR, "mtk_emimpu_init_region failed, ret: %d\n",
				ret);
		return;
	}
	mtk_emimpu_set_addr(&region, start, end);
	mtk_emimpu_set_apc(&region, DOMAIN_AP, MTK_EMIMPU_NO_PROTECTION);
	mtk_emimpu_set_apc(&region, DOMAIN_CONN, MTK_EMIMPU_NO_PROTECTION);
	mtk_emimpu_lock_region(&region, MTK_EMIMPU_LOCK);
	ret = mtk_emimpu_set_protection(&region);
	if (ret)
		DBGLOG(INIT, ERROR,
			"mtk_emimpu_set_protection failed, ret: %d\n",
			ret);
	mtk_emimpu_free_region(&region);
}

#endif

const char* kalGetFwFlavorByPlat(void)
{
	return "a";
}

int32_t kalGetConnsysVerId(void)
{
	return CONNSYS_VERSION_ID;
}

