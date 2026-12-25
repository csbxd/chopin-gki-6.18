# SPDX-License-Identifier: GPL-2.0
UBSAN_SANITIZE := n
MALI_SRC := $(srctree)/drivers/misc/mediatek/chopin_mali
MID := $(MALI_SRC)/midgard

obj-m += chopin_mali.o

ccflags-y += -include $(MALI_SRC)/compat_inc/chopin_mali_compat.h
ccflags-y += -I$(MALI_SRC)/compat_inc
ccflags-y += -I$(MID)
ccflags-y += -I$(MID)/include
ccflags-y += -I$(MID)/platform/mt6893
ccflags-y += -I$(MALI_SRC)/base
ccflags-y += -I$(MALI_SRC)/ged
ccflags-y += -DMALI_CUSTOMER_RELEASE=1
ccflags-y += -DMALI_USE_CSF=0
ccflags-y += -DMALI_KERNEL_TEST_API=0
ccflags-y += -DMALI_UNIT_TEST=0
ccflags-y += -DMALI_COVERAGE=0
ccflags-y += -DMALI_RELEASE_NAME=\"r32p1-01eac0\"
ccflags-y += -DMALI_JIT_PRESSURE_LIMIT_BASE=1
ccflags-y += -DMALI_INCREMENTAL_RENDERING=0
ccflags-y += -DMALI_KBASE_BUILD
ccflags-y += -DMALI_PLATFORM_DIR=mt6893
ccflags-y += -DMALI_KBASE_PLATFORM_PATH=$(MID)/platform/mt6893
ccflags-y += -DCONFIG_MALI_MIDGARD=1
ccflags-y += -DCONFIG_MALI_DEVFREQ=1
ccflags-y += -DCONFIG_MALI_DMA_FENCE=1
ccflags-y += -DCONFIG_SYNC_FILE=1
ccflags-y += -DCONFIG_MALI_BIFROST_EXPERT=0
ccflags-y += -DDEFAULT_PM_POWEROFF_TICK_SHADER=25
ccflags-y += -Wno-error -Wno-unused-function -Wno-unused-variable -Wno-missing-prototypes -Wno-missing-declarations -Wno-format -Wno-sign-compare -Wno-switch -Wno-tautological-compare -Wno-enum-conversion
ccflags-y += -Werror=implicit-function-declaration

chopin_mali-y := \
	midgard/mali_kbase_cache_policy.o \
	midgard/mali_kbase_ccswe.o \
	midgard/mali_kbase_mem.o \
	midgard/mali_kbase_mem_pool_group.o \
	midgard/mali_kbase_native_mgm.o \
	midgard/mali_kbase_ctx_sched.o \
	midgard/mali_kbase_gpuprops.o \
	midgard/mali_kbase_pm.o \
	midgard/mali_kbase_config.o \
	midgard/mali_kbase_vinstr.o \
	midgard/mali_kbase_hwcnt.o \
	midgard/mali_kbase_hwcnt_gpu.o \
	midgard/mali_kbase_hwcnt_legacy.o \
	midgard/mali_kbase_hwcnt_types.o \
	midgard/mali_kbase_hwcnt_virtualizer.o \
	midgard/mali_kbase_softjobs.o \
	midgard/mali_kbase_hw.o \
	midgard/mali_kbase_debug.o \
	midgard/mali_kbase_gpu_memory_debugfs.o \
	midgard/mali_kbase_mem_linux.o \
	midgard/mali_kbase_core_linux.o \
	midgard/mali_kbase_mem_profile_debugfs.o \
	midgard/mali_kbase_disjoint_events.o \
	midgard/mali_kbase_gator_api.o \
	midgard/mali_kbase_debug_mem_view.o \
	midgard/mali_kbase_smc.o \
	midgard/mali_kbase_mem_pool.o \
	midgard/mali_kbase_mem_pool_debugfs.o \
	midgard/mali_kbase_debugfs_helper.o \
	midgard/mali_kbase_strings.o \
	midgard/mali_kbase_as_fault_debugfs.o \
	midgard/mali_kbase_regs_history_debugfs.o \
	midgard/mali_kbase_dvfs_debugfs.o \
	midgard/mali_power_gpu_frequency_trace.o \
	midgard/mali_kbase_trace_gpu_mem.o \
	midgard/mali_kbase_jm.o \
	midgard/mali_kbase_hwcnt_backend_jm.o \
	midgard/mali_kbase_dummy_job_wa.o \
	midgard/mali_kbase_debug_job_fault.o \
	midgard/mali_kbase_event.o \
	midgard/mali_kbase_jd.o \
	midgard/mali_kbase_jd_debugfs.o \
	midgard/mali_kbase_js.o \
	midgard/mali_kbase_js_ctx_attr.o \
	midgard/mali_kbase_kinstr_jm.o \
	midgard/mali_kbase_fence_ops.o \
	midgard/mali_kbase_sync_file.o \
	midgard/mali_kbase_sync_common.o \
	midgard/mali_kbase_dma_fence.o \
	midgard/mali_kbase_fence.o \
	midgard/context/mali_kbase_context.o \
	midgard/context/backend/mali_kbase_context_jm.o \
	midgard/debug/mali_kbase_debug_ktrace.o \
	midgard/debug/backend/mali_kbase_debug_ktrace_jm.o \
	midgard/device/mali_kbase_device.o \
	midgard/device/mali_kbase_device_hw.o \
	midgard/device/backend/mali_kbase_device_jm.o \
	midgard/device/backend/mali_kbase_device_hw_jm.o \
	midgard/backend/gpu/mali_kbase_cache_policy_backend.o \
	midgard/backend/gpu/mali_kbase_gpuprops_backend.o \
	midgard/backend/gpu/mali_kbase_irq_linux.o \
	midgard/backend/gpu/mali_kbase_js_backend.o \
	midgard/backend/gpu/mali_kbase_pm_backend.o \
	midgard/backend/gpu/mali_kbase_pm_driver.o \
	midgard/backend/gpu/mali_kbase_pm_metrics.o \
	midgard/backend/gpu/mali_kbase_pm_ca.o \
	midgard/backend/gpu/mali_kbase_pm_always_on.o \
	midgard/backend/gpu/mali_kbase_pm_coarse_demand.o \
	midgard/backend/gpu/mali_kbase_pm_policy.o \
	midgard/backend/gpu/mali_kbase_time.o \
	midgard/backend/gpu/mali_kbase_l2_mmu_config.o \
	midgard/backend/gpu/mali_kbase_clk_rate_trace_mgr.o \
	midgard/backend/gpu/mali_kbase_instr_backend.o \
	midgard/backend/gpu/mali_kbase_jm_as.o \
	midgard/backend/gpu/mali_kbase_debug_job_fault_backend.o \
	midgard/backend/gpu/mali_kbase_jm_hw.o \
	midgard/backend/gpu/mali_kbase_jm_rb.o \
	midgard/backend/gpu/mali_kbase_devfreq.o \
	midgard/mmu/mali_kbase_mmu.o \
	midgard/mmu/mali_kbase_mmu_hw_direct.o \
	midgard/mmu/mali_kbase_mmu_mode_aarch64.o \
	midgard/mmu/backend/mali_kbase_mmu_jm.o \
	midgard/tl/mali_kbase_timeline.o \
	midgard/tl/mali_kbase_timeline_io.o \
	midgard/tl/mali_kbase_tlstream.o \
	midgard/tl/mali_kbase_tracepoints.o \
	midgard/tl/backend/mali_kbase_timeline_jm.o \
	midgard/gpu/mali_kbase_gpu.o \
	midgard/gpu/backend/mali_kbase_gpu_fault_jm.o \
	midgard/thirdparty/mali_kbase_mmap.o \
	midgard/platform/mt6893/mali_kbase_config_mt6893.o \
	ged/chopin_ged.o
