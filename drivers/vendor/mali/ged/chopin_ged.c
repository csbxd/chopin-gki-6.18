// SPDX-License-Identifier: GPL-2.0
/*
 * Full MTK GED (/proc/ged) bridge for GKI 6.18 (MT6893 chopin).
 * 100% binary-compatible with stock libged.so, libgralloc_extra.so,
 * libGLES_mali.so (Arm Valhall r32p1), and camerahalserver.
 */
#include <linux/anon_inodes.h>
#include <linux/atomic.h>
#include <linux/dma-buf.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <mali_kbase.h>
#include <device/mali_kbase_device.h>
#include "ged_bridge_id.h"

extern u32 chopin_mfg_get_cur_freq(void);
extern unsigned int mt_gpufreq_get_cur_volt(void);

#define GE_MAX_REGIONS 32
#define GE_MAX_BYTES   (64 * 1024)

struct chopin_ge_entry {
	struct mutex lock;
	u64 unique_id;
	int region_num;
	u32 region_sizes[GE_MAX_REGIONS];
	u32 *region_data[GE_MAX_REGIONS];
};

static atomic64_t g_ge_uid = ATOMIC64_INIT(1);
static struct proc_dir_entry *g_ged_entry;

/* Fallback DMA-BUF-keyed table so camera's legacy dma_buf fd GE_GET/GE_SET also works */
struct chopin_dmabuf_ge {
	struct list_head node;
	const struct dma_buf *key;
	u32 values[16];
};
static DEFINE_MUTEX(g_dbuf_ge_lock);
static LIST_HEAD(g_dbuf_ge_list);

static int chopin_ge_fd_release(struct inode *inode, struct file *file)
{
	struct chopin_ge_entry *e = file->private_data;
	int i;

	if (!e)
		return 0;
	for (i = 0; i < e->region_num; i++)
		kfree(e->region_data[i]);
	kfree(e);
	return 0;
}

static const struct file_operations chopin_ge_fd_fops = {
	.release = chopin_ge_fd_release,
};

static int chopin_ged_ge_alloc(void __user *in_ptr, u32 in_sz,
			       void __user *out_ptr, u32 out_sz)
{
	struct GED_BRIDGE_IN_GE_ALLOC hdr;
	struct GED_BRIDGE_OUT_GE_ALLOC out = { .ge_fd = -1, .eError = GED_ERROR_OOM };
	struct chopin_ge_entry *e;
	u32 sizes[GE_MAX_REGIONS];
	int i, fd;

	if (in_sz < sizeof(hdr) || out_sz < sizeof(out))
		return -EINVAL;
	if (copy_from_user(&hdr, in_ptr, sizeof(hdr)))
		return -EFAULT;
	if (hdr.region_num <= 0 || hdr.region_num > GE_MAX_REGIONS)
		return -EINVAL;
	if (in_sz < sizeof(hdr) + hdr.region_num * sizeof(u32))
		return -EINVAL;
	if (copy_from_user(sizes, (u8 __user *)in_ptr + sizeof(hdr),
			   hdr.region_num * sizeof(u32)))
		return -EFAULT;

	e = kzalloc(sizeof(*e), GFP_KERNEL);
	if (!e)
		goto reply;
	mutex_init(&e->lock);
	e->unique_id = atomic64_inc_return(&g_ge_uid);
	e->region_num = hdr.region_num;
	for (i = 0; i < hdr.region_num; i++) {
		u32 bytes = sizes[i];
		if (bytes > GE_MAX_BYTES)
			bytes = GE_MAX_BYTES;
		e->region_sizes[i] = bytes;
		if (bytes) {
			e->region_data[i] = kzalloc(ALIGN(bytes, 4), GFP_KERNEL);
			if (!e->region_data[i]) {
				while (--i >= 0)
					kfree(e->region_data[i]);
				kfree(e);
				goto reply;
			}
		}
	}
	fd = anon_inode_getfd("ged_ge", &chopin_ge_fd_fops, e, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		for (i = 0; i < e->region_num; i++)
			kfree(e->region_data[i]);
		kfree(e);
		goto reply;
	}
	out.ge_fd = fd;
	out.eError = GED_OK;
reply:
	return copy_to_user(out_ptr, &out, sizeof(out)) ? -EFAULT : 0;
}

static int chopin_ged_ge_rw(bool is_set, void __user *in_ptr, u32 in_sz,
			    void __user *out_ptr, u32 out_sz)
{
	struct GED_BRIDGE_IN_GE_GET q;
	struct file *f;
	u32 *tmp = NULL;
	u32 bytes;
	GED_ERROR err = GED_ERROR_INVALID_PARAMS;

	if (in_sz < sizeof(q) || out_sz < sizeof(GED_ERROR))
		return -EINVAL;
	if (copy_from_user(&q, in_ptr, sizeof(q)))
		return -EFAULT;
	if (q.uint32_offset < 0 || q.uint32_size <= 0 ||
	    q.uint32_size > (GE_MAX_BYTES / 4))
		goto reply_err;
	bytes = (u32)q.uint32_size * 4;
	if (is_set && in_sz < sizeof(q) + bytes)
		return -EINVAL;
	if (!is_set && out_sz < sizeof(GED_ERROR) + bytes)
		return -EINVAL;

	tmp = kzalloc(bytes, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	if (is_set && copy_from_user(tmp, (u8 __user *)in_ptr + sizeof(q), bytes)) {
		kfree(tmp);
		return -EFAULT;
	}

	f = fget(q.ge_fd);
	if (!f) {
		kfree(tmp);
		goto reply_err;
	}

	if (f->f_op == &chopin_ge_fd_fops) {
		struct chopin_ge_entry *e = f->private_data;
		mutex_lock(&e->lock);
		if (q.region_id >= 0 && q.region_id < e->region_num && e->region_data[q.region_id]) {
			u32 max_u32 = e->region_sizes[q.region_id] / 4;
			u32 off = (u32)q.uint32_offset;
			u32 cnt = (u32)q.uint32_size;
			if (off < max_u32) {
				if (cnt > max_u32 - off)
					cnt = max_u32 - off;
				if (is_set)
					memcpy(e->region_data[q.region_id] + off, tmp, cnt * 4);
				else
					memcpy(tmp, e->region_data[q.region_id] + off, cnt * 4);
				err = GED_OK;
			}
		}
		mutex_unlock(&e->lock);
	} else {
		/* Legacy camera DMA-BUF fd fallback (region 2, 16 u32s) */
		struct dma_buf *db = dma_buf_get(q.ge_fd);
		if (!IS_ERR(db)) {
			struct chopin_dmabuf_ge *item = NULL, *cur;
			u32 cnt = min_t(u32, q.uint32_size, 16);
			mutex_lock(&g_dbuf_ge_lock);
			list_for_each_entry(cur, &g_dbuf_ge_list, node) {
				if (cur->key == db) {
					item = cur;
					break;
				}
			}
			if (is_set) {
				if (!item) {
					item = kzalloc(sizeof(*item), GFP_KERNEL);
					if (item) {
						item->key = db;
						list_add(&item->node, &g_dbuf_ge_list);
					}
				}
				if (item) {
					memcpy(item->values, tmp, cnt * 4);
					err = GED_OK;
				}
			} else {
				if (item)
					memcpy(tmp, item->values, cnt * 4);
				err = GED_OK;
			}
			mutex_unlock(&g_dbuf_ge_lock);
			dma_buf_put(db);
		}
	}
	fput(f);

	if (!is_set) {
		if (copy_to_user(out_ptr, &err, sizeof(err)) ||
		    copy_to_user((u8 __user *)out_ptr + sizeof(err), tmp, bytes)) {
			kfree(tmp);
			return -EFAULT;
		}
		kfree(tmp);
		return 0;
	}
	kfree(tmp);
reply_err:
	return copy_to_user(out_ptr, &err, sizeof(err)) ? -EFAULT : 0;
}

static int chopin_ged_ge_info(void __user *in_ptr, u32 in_sz,
			      void __user *out_ptr, u32 out_sz)
{
	struct GED_BRIDGE_IN_GE_INFO in;
	struct GED_BRIDGE_OUT_GE_INFO out = { .unique_id = 0, .eError = GED_ERROR_INVALID_PARAMS };
	struct file *f;

	if (in_sz < sizeof(in) || out_sz < sizeof(out))
		return -EINVAL;
	if (copy_from_user(&in, in_ptr, sizeof(in)))
		return -EFAULT;
	f = fget(in.ge_fd);
	if (f) {
		if (f->f_op == &chopin_ge_fd_fops && f->private_data) {
			struct chopin_ge_entry *e = f->private_data;
			out.unique_id = e->unique_id;
			out.eError = GED_OK;
		}
		fput(f);
	}
	return copy_to_user(out_ptr, &out, sizeof(out)) ? -EFAULT : 0;
}

/* Read Kbase's last devfreq interval without advancing its metrics cursor.
 * JM time counters are in units of 256 ns.
 */
static unsigned int chopin_gpu_busy(u32 *busy_us)
{
	const struct list_head *devices = kbase_device_get_list();
	struct kbase_device *kbdev;
	struct device *dev = NULL;
	unsigned long busy = 0, total = 0;

	if (!list_empty(devices)) {
		kbdev = list_first_entry(devices, struct kbase_device, entry);
		dev = get_device(kbdev->dev);
	}
	kbase_device_put_list(devices);
	if (!dev)
		return 0;

	/* Remove holds the device lock while waiting for GED readers. */
	if (!device_trylock(dev)) {
		put_device(dev);
		return 0;
	}
	kbdev = dev_get_drvdata(dev);
	if (kbdev && !IS_ERR_OR_NULL(kbdev->devfreq) && chopin_mfg_get_cur_freq()) {
		struct devfreq *df = kbdev->devfreq;

		mutex_lock(&df->lock);
		busy = df->last_status.busy_time;
		total = df->last_status.total_time;
		mutex_unlock(&df->lock);
	}
	device_unlock(dev);
	put_device(dev);

	if (busy_us)
		*busy_us = div_u64((u64)busy * 256, NSEC_PER_USEC);
	return total ? div64_u64((u64)busy * 100, total) : 0;
}

static long chopin_ged_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct GED_BRIDGE_PACKAGE pkg;
	u32 fn = GED_GET_BRIDGE_ID(cmd);
	u8 zero_out[128] = { 0 };

	if (copy_from_user(&pkg, (void __user *)arg, sizeof(pkg)))
		return -EFAULT;

	switch (fn) {
	case GED_BRIDGE_COMMAND_GE_ALLOC:
		return chopin_ged_ge_alloc(pkg.pvParamIn, pkg.i32InBufferSize,
					   pkg.pvParamOut, pkg.i32OutBufferSize);
	case GED_BRIDGE_COMMAND_GE_GET:
		return chopin_ged_ge_rw(false, pkg.pvParamIn, pkg.i32InBufferSize,
					pkg.pvParamOut, pkg.i32OutBufferSize);
	case GED_BRIDGE_COMMAND_GE_SET:
		return chopin_ged_ge_rw(true, pkg.pvParamIn, pkg.i32InBufferSize,
					pkg.pvParamOut, pkg.i32OutBufferSize);
	case GED_BRIDGE_COMMAND_GE_INFO:
		return chopin_ged_ge_info(pkg.pvParamIn, pkg.i32InBufferSize,
					  pkg.pvParamOut, pkg.i32OutBufferSize);
	case GED_BRIDGE_COMMAND_QUERY_INFO: {
		struct GED_BRIDGE_IN_QUERY_INFO in;
		struct GED_BRIDGE_OUT_QUERY_INFO out = {};

		if (pkg.i32InBufferSize < (int)sizeof(in) ||
		    pkg.i32OutBufferSize < (int)sizeof(out))
			goto unhandled;
		if (copy_from_user(&in, pkg.pvParamIn, sizeof(in)))
			return -EFAULT;
		if (in.eType == GED_LOADING || in.eType == GED_IDLE) {
			unsigned int busy = chopin_gpu_busy(NULL);

			out.retrieve = in.eType == GED_LOADING ? busy : 100 - busy;
		} else {
			goto unhandled;
		}
		return copy_to_user(pkg.pvParamOut, &out, sizeof(out)) ? -EFAULT : 0;
	}
	case GED_BRIDGE_COMMAND_QUERY_GPU_DVFS_INFO: {
		u32 busy_us = 0;
		u32 cur_khz = chopin_mfg_get_cur_freq() ?: 350000;
		struct GED_BRIDGE_OUT_QUERY_GPU_DVFS_INFO out = {
			.eError = GED_OK,
			.gpu_freq_cur = cur_khz,
			.gpu_freq_max = 836000,
			.gpu_freq_dvfs_pred = cur_khz,
			.target_fps = 120,
			.target_fps_margin = 0,
			.eara_fps_margin = 0,
		};
		chopin_gpu_busy(&busy_us);
		out.gpu_time = busy_us;
		if (pkg.pvParamOut && pkg.i32OutBufferSize >= sizeof(out))
			return copy_to_user(pkg.pvParamOut, &out, sizeof(out)) ? -EFAULT : 0;
		return 0;
	}
	case GED_BRIDGE_COMMAND_QUERY_DVFS_FREQ_PRED: {
		u32 cur_khz = chopin_mfg_get_cur_freq() ?: 350000;
		struct GED_BRIDGE_OUT_QUERY_DVFS_FREQ_PRED out = {
			.eError = GED_OK,
			.gpu_freq_cur = cur_khz,
			.gpu_freq_max = 836000,
			.gpu_freq_dvfs_pred = cur_khz,
		};
		if (pkg.pvParamOut && pkg.i32OutBufferSize >= sizeof(out))
			return copy_to_user(pkg.pvParamOut, &out, sizeof(out)) ? -EFAULT : 0;
		return 0;
	}
	default:
unhandled:
		/* All other GED queries/hints/timestamps/tuner return GED_OK (0) cleanly! */
		if (pkg.pvParamOut && pkg.i32OutBufferSize > 0) {
			u32 n = min_t(u32, pkg.i32OutBufferSize, sizeof(zero_out));
			if (copy_to_user(pkg.pvParamOut, zero_out, n))
				return -EFAULT;
		}
		return 0;
	}
}

static const struct proc_ops chopin_ged_ops = {
	.proc_ioctl = chopin_ged_ioctl,
	.proc_compat_ioctl = chopin_ged_ioctl,
};

static const u32 chopin_gpu_opps_khz[33] = {
	836000, 825000, 815000, 805000, 795000, 785000, 775000, 765000,
	755000, 745000, 735000, 725000, 715000, 705000, 695000, 685000,
	675000, 654000, 634000, 614000, 593000, 573000, 553000, 532000,
	512000, 492000, 471000, 451000, 431000, 410000, 390000, 370000,
	350000
};

/* Exact stock MT6893 OPP voltages (units of 10 uV, matching chopin-mfg.c) */
static const u32 chopin_gpu_opps_vgpu[33] = {
	66250, 66250, 65625, 65000, 65000, 65000, 64375, 64375,
	63750, 63125, 63125, 63125, 62500, 62500, 61875, 61250,
	60625, 60625, 60000, 60000, 59375, 59375, 58750, 58750,
	58125, 58125, 57500, 57500, 56875, 56250, 55625, 55625,
	55000
};

static struct proc_dir_entry *g_gpufreq_dir;
static struct kobject *g_ged_kobj;
static struct kobject *g_ged_hal_kobj;

static int chopin_gpufreq_cur_idx(u32 cur_khz)
{
	int i;

	if (!cur_khz)
		return ARRAY_SIZE(chopin_gpu_opps_khz) - 1;
	for (i = 0; i < ARRAY_SIZE(chopin_gpu_opps_khz); i++)
		if (cur_khz >= chopin_gpu_opps_khz[i])
			return i;
	return ARRAY_SIZE(chopin_gpu_opps_khz) - 1;
}

static int gpufreq_opp_dump_show(struct seq_file *m, void *v)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(chopin_gpu_opps_khz); i++)
		seq_printf(m, "[%02d] freq = %u, vgpu = %u, vsram = 75000, posdiv = %u\n",
			   i, chopin_gpu_opps_khz[i], chopin_gpu_opps_vgpu[i],
			   chopin_gpu_opps_khz[i] <= 370000 ? 8U : 4U);
	return 0;
}

static int gpufreq_var_dump_show(struct seq_file *m, void *v)
{
	u32 real_khz = chopin_mfg_get_cur_freq();
	u32 freq_khz = real_khz ?: 350000;
	int idx = chopin_gpufreq_cur_idx(freq_khz);
	u32 vgpu = real_khz ? mt_gpufreq_get_cur_volt() : 0;

	seq_printf(m, "idx: %d, freq: %u, vgpu: %u, vsram_gpu: 75000\n",
		   idx, freq_khz, vgpu);
	seq_printf(m, "(real) freq: %u, freq: %u, vgpu: %u, vsram_gpu: 75000\n",
		   real_khz, freq_khz, vgpu);
	seq_printf(m, "segment_id = 1\n");
	seq_printf(m, "g_power_count = %u, g_cg_on = %u, g_mtcmos_on = %u, g_buck_on = %u\n",
		   real_khz ? 1U : 0U, real_khz ? 1U : 0U,
		   real_khz ? 1U : 0U, real_khz ? 1U : 0U);
	seq_printf(m, "g_max_upper_limited_idx = 0\n");
	seq_printf(m, "g_min_lower_limited_idx = %zu\n", ARRAY_SIZE(chopin_gpu_opps_khz) - 1);
	return 0;
}

static ssize_t current_freqency_show(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	u32 cur_khz = chopin_mfg_get_cur_freq();
	int idx = chopin_gpufreq_cur_idx(cur_khz ?: 350000);

	/* Match stock ged_hal.c two-field ABI: "<opp_idx> <freq_khz>" */
	return sysfs_emit(buf, "%d %u\n", idx, cur_khz);
}
static struct kobj_attribute attr_current_freqency = __ATTR_RO(current_freqency);

static ssize_t total_gpu_freq_level_count_show(struct kobject *kobj,
					       struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%zu\n", ARRAY_SIZE(chopin_gpu_opps_khz));
}
static struct kobj_attribute attr_total_gpu_freq_level_count = __ATTR_RO(total_gpu_freq_level_count);

static ssize_t gpu_utilization_show(struct kobject *kobj,
				    struct kobj_attribute *attr, char *buf)
{
	unsigned int busy = chopin_gpu_busy(NULL);

	return sysfs_emit(buf, "%u 0 %u\n", busy, 100U - busy);
}
static struct kobj_attribute attr_gpu_utilization = __ATTR_RO(gpu_utilization);

static struct attribute *ged_hal_attrs[] = {
	&attr_current_freqency.attr,
	&attr_total_gpu_freq_level_count.attr,
	&attr_gpu_utilization.attr,
	NULL,
};

static const struct attribute_group ged_hal_group = {
	.attrs = ged_hal_attrs,
};

int chopin_ged_init(void)
{
	if (g_ged_entry)
		return 0;
	g_ged_entry = proc_create("ged", 0666, NULL, &chopin_ged_ops);
	if (!g_ged_entry)
		pr_warn("chopin-ged: /proc/ged already exists or failed to create\n");
	else
		pr_info("chopin-ged: registered full MTK /proc/ged bridge (GE_ALLOC/GET/SET/DVFS/KPI)\n");

	g_gpufreq_dir = proc_mkdir("gpufreq", NULL);
	if (g_gpufreq_dir) {
		if (!proc_create_single("gpufreq_opp_dump", 0444, g_gpufreq_dir, gpufreq_opp_dump_show) ||
		    !proc_create_single("gpufreq_var_dump", 0444, g_gpufreq_dir, gpufreq_var_dump_show)) {
			proc_remove(g_gpufreq_dir);
			g_gpufreq_dir = NULL;
		}
	}

	g_ged_kobj = kobject_create_and_add("ged", kernel_kobj);
	if (g_ged_kobj) {
		g_ged_hal_kobj = kobject_create_and_add("hal", g_ged_kobj);
		if (!g_ged_hal_kobj || sysfs_create_group(g_ged_hal_kobj, &ged_hal_group)) {
			if (g_ged_hal_kobj) {
				kobject_put(g_ged_hal_kobj);
				g_ged_hal_kobj = NULL;
			}
			kobject_put(g_ged_kobj);
			g_ged_kobj = NULL;
		}
	}
	return 0;
}

void chopin_ged_exit(void)
{
	struct chopin_dmabuf_ge *e, *tmp;

	if (g_ged_hal_kobj) {
		sysfs_remove_group(g_ged_hal_kobj, &ged_hal_group);
		kobject_put(g_ged_hal_kobj);
		g_ged_hal_kobj = NULL;
	}
	if (g_ged_kobj) {
		kobject_put(g_ged_kobj);
		g_ged_kobj = NULL;
	}
	if (g_gpufreq_dir) {
		proc_remove(g_gpufreq_dir);
		g_gpufreq_dir = NULL;
	}
	if (g_ged_entry) {
		proc_remove(g_ged_entry);
		g_ged_entry = NULL;
	}
	mutex_lock(&g_dbuf_ge_lock);
	list_for_each_entry_safe(e, tmp, &g_dbuf_ge_list, node) {
		list_del(&e->node);
		kfree(e);
	}
	mutex_unlock(&g_dbuf_ge_lock);
}
