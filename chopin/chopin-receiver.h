/* SPDX-License-Identifier: GPL-2.0-only */
/* MT6893 sensor discovery ABI. Included only by the K10A sensor module. */
#ifndef CHOPIN_RECEIVER_H
#define CHOPIN_RECEIVER_H

#include "chopin-sensor-info.h"
#include "chopin-sensor-standby.h"
#include <linux/iopoll.h>

struct sensor_range {
	u32 start, bytes;
};
struct sensor_regions {
	struct sensor_range core, phy, gpio;
};
struct camera_mclk {
	u8 on, pad[3];
	u32 mhz;
	u8 tg, pad2[3];
};
struct camera_feature {
	u32 slot, number;
	u64 result, size;
};
struct camera_info {
	u32 id;
	u8 name[32];
	u32 pad;
	u64 reserved;
};
struct camera_metadata {
	u32 slot, pad;
	u64 info, resolution;
};
struct ov_request {
	u32 slot, scenario;
	u64 window, config;
};
struct isp_rates {
	u8 count, pad[3];
	u32 mhz[10];
};

#define SEN_GET_RANGES	_IOWR('s', 40, struct sensor_regions)
#define SEN_SET_MCLK	_IOWR('s', 60, struct camera_mclk)
#define SEN_ISP_RATES	_IOWR('s', 100, struct isp_rates)
#define SEN_CURRENT_ISP	_IOWR('s', 105, u32)
#define KD_FEATURE	_IOWR('i', 15, struct camera_feature)
#define KD_CONTROL	_IOWR('i', 20, struct ov_request)
#define KD_STREAM_OFF	3103
#define KD_STREAM_ON	3104
#define KD_CUR_PERIOD	3002
#define KD_CUR_CLOCK	3003
#define KD_EXPOSURE	3004
#define KD_GAIN		3006
#define KD_SET_FPS	3079
#define KD_SET_HDR	3080
#define KD_PDAF_INFO	3086
#define KD_PDAF_CAP	3089
#define KD_SET_PDAF	3093
#define KD_HDR_CAP	3098
#define KD_AWB_REQ	3138
#define KD_BINNING	3131
#define KD_AE_FRAMES	3125
#define KD_GET_INFO	_IOWR('i', 65, struct camera_metadata)
#define KD_CHECK_ID	3041
#define KD_SET_FLICKER	3042
#define KD_SET_MAX_FPS	3058
#define KD_GET_TEMP	3063
#define KD_OPEN		3105
#define KD_CLOSE	3106
#define KD_SELECT	3107
#define KD_ALIVE	3108
#define KD_FPS		3059
#define KD_CROP		3081
#define KD_VC		3082
#define KD_MIPI_RATE	3111
#define KD_DRIVE	3123
#define KD_VC2		3124
#define KD_EXP_OFFSET	3128
#define KD_PIXEL_CLOCK	3129
#define KD_PERIOD	3130
#define KD_GAIN_RANGE	3133
#define KD_BASE_GAIN	3134
#define KD_SHUTTER	3135
#define KD_FRAME_CTRL	3137
#define CAL_SET_ID	_IOW('i', 10, u32)
#define CAL_LENGTH	16384

static const struct sensor_regions sen_ranges = {
	.core = { 0x1a004000, 0xa000 },
	.phy = { 0x11c80000, 0x10000 },
	.gpio = { U32_MAX, 0 },
};
static const char * const sensor_names[] = {
	"ov64b40sunny_mipi_raw", "ov16a1qofilm_mipi_raw",
	"gc02m1sunny_mipi_raw", "imx355sunny_mipi_raw",
};

struct calibration_port {
	struct miscdevice misc;
	struct receiver *rx;
	u32 index;
};

struct receiver {
	struct cam *cam;
	struct cam_heap *heap;
	struct cam_mdp *mdp;
	struct cam_raw *raw;
	struct isp_interrupts *irq;
	struct isp_buffers *buffers;
	struct image_bus *images;
	struct dip_client *dip;
	struct rsc_client *rsc;
	struct mfb_client *mfb;
	struct main_af *af;
	struct apu_stub *apu;
	struct mdp_discovery *discovery;
	struct preview_link *link;
	u32 ge_users, ge_opens, ge_reads, ge_writes, ge_fail;
	int ge_last;
	struct cam_control *ccu;
	struct control_provider *provider;
	u32 image_isolation[3], owned_img;
	struct miscdevice isp;
	bool isp_enabled;
	bool chart, live, mode_set, streaming, execute;
	u32 controls, mode_writes, scenario[ARRAY_SIZE(sensors)], fps[ARRAY_SIZE(sensors)], width, height;
	u32 stream_on, stream_off, view_on, view_off, view_fail;
	u32 exposures, gains, frame_lines, last_control;
	u32 pdaf_calls, pdaf_mode, output_step, output_reg, expected, observed;
	int output_error;
	u32 isp_opens, isp_users, isp_clocks, isp_unknown, isp_map_calls, isp_windows;
	u32 isp_votes, isp_rate_mhz, isp_times, isp_qos, reset_calls, reset_failed, reset_node, reset_blocked;
	int reset_errno;
	u64 isp_requests;
	u32 owned_raw, raw_isolation;
	struct miscdevice sen, kd;
	void __iomem *spm, *infra, *cg;
	bool armed;
	u8 mclk_before[ARRAY_SIZE(sensors)];
	unsigned long enabled;
	u32 sen_opens, kd_opens, sen_users, kd_users;
	u32 range_queries, clock_calls, maps, selections, metadata;
	u32 last_sen, last_kd, last_feature, map_kind, map_kb;
	int last_result;
	bool domain_owned, gate_owned, proven;
	u32 cycles, stage, cam_gates;
	int domain_err;
	u32 visible, rate_queries, unknown_cmd;
	u32 scalars, crops, vc2_absent, drives, failed_queries;
	u32 vc_queries, gain_queries, failed_feature, drive_mask;
	int query_error;
	struct calibration_port cal[ARRAY_SIZE(sensors)];
	u32 cal_users, cal_opens, cal_reads, cal_bytes, cal_errors;
	int cal_last;
	struct file *owner;
	struct attempt *held;
	u32 init_calls, standby_ok, pdc_ok, power_downs, last_write, held_slot;
	int init_status;
	u32 unsupported[192];
};

/* The MT6893 4.14 tree uses clk-mt6885-pg.c. These are the four CAM
 * interconnect handshakes in shutdown order. The display, MDP, M4U,
 * SMI and RAW power domains are never reconfigured by this driver.
 */
struct cam_bus_gate {
	u16 reg, set, clear, ack;
	u32 mask;
};
static const struct cam_bus_gate cam_isolate[] = {
	{ 0x710, 0x714, 0x718, 0x724, BIT(1) },
	{ 0x2d0, 0x2d4, 0x2d8, 0x2ec, BIT(0) | BIT(2) | BIT(4) },
	{ 0x250, 0x2a8, 0x2ac, 0x258, BIT(22) },
	{ 0x2d0, 0x2d4, 0x2d8, 0x2ec, BIT(1) | BIT(3) | BIT(5) },
};

#define CAM_MAIN		BIT(23)
#define CAM_PARENTS		(BIT(19) | BIT(20))
#define CAM_RAW			GENMASK(26, 24)
#define CAM_SRAM		BIT(8)
#define CAM_SRAM_ACK		BIT(12)
#define CAM_SEN_CG		BIT(8)
#define CAM_POWER_REG		0x35c

static bool domain_is(struct receiver *r, u32 mask, u32 state)
{
	return (readl(r->spm + 0x16c) & mask) == state &&
	       (readl(r->spm + 0x170) & mask) == state;
}

static void domain_bits(struct receiver *r, u32 clear, u32 set)
{
	void __iomem *reg = r->spm + CAM_POWER_REG;

	writel((readl(reg) & ~clear) | set, reg);
	readl(reg);
}

static int cam_power_off(struct receiver *r)
{
	u32 val;
	int i, rc;

	if (!r->domain_owned)
		return 0;
	if (!domain_is(r, CAM_MAIN | CAM_RAW | CAM_PARENTS, CAM_MAIN | CAM_PARENTS))
		return -EBUSY;
	if (r->gate_owned) {
		writel(CAM_SEN_CG, r->cg + 4);
		rc = readl_poll_timeout(r->cg, val, val & CAM_SEN_CG, 5, 5000);
		if (rc)
			return rc;
		r->gate_owned = false;
	}
	for (i = 0; i < ARRAY_SIZE(cam_isolate); ++i) {
		const struct cam_bus_gate *g = &cam_isolate[i];

		r->stage = 20 + i;
		writel(g->mask, r->infra + g->set);
		rc = readl_poll_timeout(r->infra + g->ack, val,
					(val & g->mask) == g->mask, 10, 20000);
		if (rc)
			return rc;
	}
	r->stage = 24;
	domain_bits(r, 0, CAM_SRAM);
	rc = readl_poll_timeout(r->spm + CAM_POWER_REG, val, val & CAM_SRAM_ACK, 10, 20000);
	if (rc)
		return rc;
	domain_bits(r, 0, BIT(1));
	domain_bits(r, 0, BIT(4));
	domain_bits(r, BIT(0), 0);
	domain_bits(r, BIT(2), 0);
	domain_bits(r, BIT(3), 0);
	r->stage = 25;
	rc = readl_poll_timeout(r->spm + 0x16c, val,
				!(val & CAM_MAIN) && domain_is(r, CAM_MAIN, 0), 10, 20000);
	if (rc || (readl(r->spm + CAM_POWER_REG) & 0x111f) != 0x1112)
		return rc ?: -EIO;
	r->domain_owned = false;
	r->cycles++;
	r->stage = 0;
	return 0;
}

static bool sen_live(struct receiver *r);

static int cam_power_on(struct receiver *r)
{
	static const u8 order[] = { 2, 3, 0, 1 };
	u32 a, b, c, d, val;
	int i, rc;

	r->stage = 1;
	if (r->domain_owned || r->cam->fault ||
	    !domain_is(r, CAM_PARENTS | CAM_MAIN | CAM_RAW, CAM_PARENTS) ||
	    (readl(r->spm + CAM_POWER_REG) & 0x111f) != 0x1112)
		return -EBUSY;
	/* CLK_CFG_1/2/10/11 were handed off with all four SENINF muxes
	 * enabled. Require that exact state instead of changing any parent.
	 */
	if (regmap_read(r->cam->top, 0x20, &a) || regmap_read(r->cam->top, 0x30, &b) ||
	    regmap_read(r->cam->top, 0xb0, &c) || regmap_read(r->cam->top, 0xc0, &d))
		return -EIO;
	if ((a >> 8 & 0x8f) != 8 || (b >> 16 & 0x8f) != 3 ||
	    (c >> 16 & 0x8787) != 0x0505 || (d & 0x8787) != 0x0505)
		return -ERANGE;
	r->stage = 2;
	domain_bits(r, 0, BIT(2));
	domain_bits(r, 0, BIT(3));
	rc = readl_poll_timeout(r->spm + 0x16c, val,
				(val & CAM_MAIN) && domain_is(r, CAM_MAIN, CAM_MAIN), 10, 20000);
	if (rc) {
		domain_bits(r, BIT(2) | BIT(3), 0);
		return rc;
	}
	r->domain_owned = true;
	r->stage = 3;
	domain_bits(r, BIT(4), 0);
	domain_bits(r, BIT(1), 0);
	domain_bits(r, 0, BIT(0));
	domain_bits(r, CAM_SRAM, 0);
	rc = readl_poll_timeout(r->spm + CAM_POWER_REG, val, !(val & CAM_SRAM_ACK), 10, 20000);
	if (rc || (val & 0x111f) != 0xd)
		return rc ?: -EIO;
	for (i = 0; i < ARRAY_SIZE(order); i++) {
		const struct cam_bus_gate *g = &cam_isolate[order[i]];

		r->stage = 4 + i;
		writel(g->mask, r->infra + g->clear);
		rc = readl_poll_timeout(r->infra + g->reg, val, !(val & g->mask), 10, 20000);
		if (rc)
			return rc;
	}
	r->stage = 8;
	if (!domain_is(r, CAM_PARENTS | CAM_MAIN | CAM_RAW, CAM_PARENTS | CAM_MAIN))
		return -EIO;
	r->cam_gates = readl(r->cg);
	if (r->cam_gates & CAM_SEN_CG) {
		writel(CAM_SEN_CG, r->cg + 8);
		r->gate_owned = true;
		rc = readl_poll_timeout(r->cg, val, !(val & CAM_SEN_CG), 5, 5000);
		if (rc)
			return rc;
	}
	r->stage = 9;
	return sen_live(r) ? 0 : -EIO;
}

static int receiver_vote(struct receiver *r, bool on)
{
	int rc;

	lockdep_assert_held(&r->cam->lock);
	rc = on ? cam_power_on(r) : cam_power_off(r);
	if (rc && r->domain_owned) {
		if (!on || cam_power_off(r))
			r->cam->fault = true;
	}
	r->domain_err = rc;
	return rc;
}

static bool camera_uid(void)
{
	return uid_eq(current_euid(), KUIDT_INIT(1047));
}

#include "chopin-cam-mdp.h"
#include "chopin-cam-heap.h"
#include "chopin-cam-raw.h"

static int sen_open(struct inode *inode, struct file *file)
{
	struct receiver *r = container_of(file->private_data, struct receiver, sen);
	int rc;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if (!r->armed || r->cam->fault)
		return -EHOSTDOWN;
	if (!r->sen_users && (!r->mdp || !r->mdp->pm_on)) {
		rc = receiver_vote(r, true);
		if (rc)
			return rc;
	}
	r->sen_users++;
	r->sen_opens++;
	file->private_data = r;
	return 0;
}

static int kd_open(struct inode *inode, struct file *file)
{
	struct receiver *r = container_of(file->private_data, struct receiver, kd);

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if (!r->armed || r->cam->fault)
		return -EHOSTDOWN;
	r->kd_opens++;
	r->kd_users++;
	file->private_data = r;
	return 0;
}

static void isp_stop_input(struct receiver *r);
static int af_park_hw(struct main_af *af);

static int ov_setting(struct attempt *a, u32 word)
{
	bool one = a->sensor->addr == 0x37;
	u8 data[] = { word >> 16, word >> 8, word };
	struct i2c_msg msg = {
		.addr = a->chip->addr,
		.len = one ? 2 : 3,
		.buf = data + one,
	};
	int rc;

	if (one) {
		if ((word >> 8) == 0x3e && (word & 0xff))
			return -EINVAL;
	} else if (word >> 8 == 0x0100) {
		return -EINVAL;
	}
	rc = i2c_transfer(a->chip->adapter, &msg, 1);
	return rc == 1 ? 0 : rc < 0 ? rc : -EIO;
}

static int ov_read(struct attempt *a, u16 reg, u8 *result)
{
	bool one = a->sensor->addr == 0x37;
	u8 addr[] = { reg >> 8, reg }, read = 0;
	struct i2c_msg req[] = {
		{ .addr = a->chip->addr, .len = one ? 1 : 2, .buf = addr + one },
		{ .addr = a->chip->addr, .len = 1, .flags = I2C_M_RD, .buf = &read },
	};
	int rc = i2c_transfer(a->chip->adapter, req, ARRAY_SIZE(req));

	if (rc != ARRAY_SIZE(req))
		return rc < 0 ? rc : -EIO;
	*result = read;
	return 0;
}

static int ov_verify(struct attempt *a, u16 reg, u8 val)
{
	u8 actual;
	int rc = ov_read(a, reg, &actual);

	if (rc)
		return rc;
	return actual == val ? 0 : -EIO;
}

/* On the two qualified OV64B40 module layouts, load the private PDC
 * slice into volatile sensor registers. Never expose it to diagnostics.
 */
/* Cache the factory-immutable 720B OV64B40 PDC EEPROM in RAM after first read
 * so subsequent camera opens / lens switches skip 180 I2C EEPROM reads.
 */
static u8 ov_pdc_cache[720];
static bool ov_pdc_cached;

static int ov_pdc(struct attempt *a)
{
	struct attempt req = *a;
	u8 vendor;
	int rc = 0, i;

	if (!ov_pdc_cached) {
		req.cal_offset = 1;
		req.cal_size = 1;
		req.cal_data = &vendor;
		rc = read_calibration(&req);
		if (rc)
			return rc;
		if (vendor != 1 && vendor != 7)
			return -ENODEV;
		req.cal_offset = vendor == 1 ? 0x12d2 : 0x1e2c;
		req.cal_size = sizeof(ov_pdc_cache);
		req.cal_data = ov_pdc_cache;
		rc = read_calibration(&req);
		if (!rc && !memchr_inv(ov_pdc_cache, ov_pdc_cache[0], sizeof(ov_pdc_cache)))
			rc = -ENODATA;
		if (rc)
			return rc;
		ov_pdc_cached = true;
	}
	for (i = 0; !rc && i < sizeof(ov_pdc_cache); i++)
		rc = ov_setting(a, ((0x5f80 + i) << 8) | ov_pdc_cache[i]);
	return rc;
}

static int ov_startup(struct receiver *r, unsigned int slot)
{
	const u32 *table;
	u8 expected[8] = {};
	u32 seen = 0;
	int i, count, rc;

	switch (slot) {
	case 0:
		table = init_ov64b40sunny;
		count = ARRAY_SIZE(init_ov64b40sunny);
		break;
	case 1:
		table = init_ov16a1qofilm;
		count = ARRAY_SIZE(init_ov16a1qofilm);
		break;
	case 2:
		table = init_gc02m1sunny;
		count = ARRAY_SIZE(init_gc02m1sunny);
		break;
	case 3:
		table = init_imx355sunny;
		count = ARRAY_SIZE(init_imx355sunny);
		break;
	default:
		return -EINVAL;
	}
	for (i = 0; i < count; ++i) {
		u16 reg = table[i] >> 8;

		r->last_write = i + 1;
		rc = ov_setting(r->held, table[i]);
		if (rc)
			return rc;
		if (slot < 2 && reg == 0x0103)
			usleep_range(5000, 5500);
		if (slot < 2 && reg >= 0x3808 && reg <= 0x380f) {
			expected[reg - 0x3808] = table[i];
			seen |= BIT(reg - 0x3808);
		}
	}
	if (slot < 2 && seen != 255)
		return -EINVAL;
	if (!slot) {
		rc = ov_pdc(r->held);
		if (rc)
			return rc;
		r->pdc_ok++;
	}
	usleep_range(1000, 1500);
	if (slot == 2) {
		rc = ov_verify(r->held, 0x3e, 0);
	} else {
		rc = ov_verify(r->held, 0x0100, 0);
		if (slot < 2)
			for (i = 0; !rc && i < ARRAY_SIZE(expected); i++)
				rc = ov_verify(r->held, 0x3808 + i, expected[i]);
	}
	if (!rc)
		r->standby_ok++;
	return rc;
}

#include "chopin-cam-preview.h"

static int ov_end(struct receiver *r)
{
	struct attempt *a = r->held;
	struct id_result end = {};
	int rc = 0;

	lockdep_assert_held(&r->cam->lock);
	if (!a)
		return 0;
	if (r->cam->occupied) {
		if (r->af && !r->held_slot)
			af_park_hw(r->af);
		rc = ov_finish_output(r);
		rc = sensor_release(a, &end) ?: rc;
		r->cam->occupied = false;
		r->power_downs++;
	}
	if (a->cal)
		put_device(&a->cal->dev);
	if (a->chip)
		put_device(&a->chip->dev);
	if (a->rail)
		put_device(&a->rail->dev);
	kfree(a);
	r->held = NULL;
	r->owner = NULL;
	if (r->heap && !r->streaming && !r->cam->fault)
		cam_heap_reclaim(r->heap, !r->provider);
	return rc;
}

static int ov_begin(struct receiver *r, struct file *file, u32 slot)
{
	static const u8 cal_addrs[ARRAY_SIZE(sensors)] = { 0x51, 0x51, 0x52, 0x50 };
	struct cam *cam = r->cam;
	struct id_result check = {};
	struct id_result *s;
	struct attempt *a;
	int rc = -ENXIO;

	lockdep_assert_held(&cam->lock);
	if (slot >= ARRAY_SIZE(sensors) || cam->fault)
		return -ENODEV;
	s = &cam->sample[slot];
	if (!s->tests || s->result || s->id != sensors[slot].id)
		return -ENODEV;
	if (!r->domain_owned || !r->sen_users || !sen_live(r))
		return -EHOSTDOWN;
	if (r->held)
		return r->owner == file && r->held_slot == slot ? 0 : -EBUSY;
	a = kzalloc(sizeof(*a), GFP_KERNEL);
	if (!a)
		return -ENOMEM;
	r->init_calls++;
	r->owner = file;
	r->held = a;
	r->held_slot = slot;
	r->scenario[slot] = 0;
	r->pdaf_mode = 0;
	r->frame_lines = 0;
	r->last_write = 0;
	a->cam = cam;
	a->sensor = &sensors[slot];
	a->rail = find_client(cam, "xiaomi,regulators", a->sensor->wl);
	a->chip = find_client(cam, "xiaomi,sensors", slot);
	a->mck = select_clock_pin(cam, slot);
	a->reset = cam->reset[slot];
	a->retain = true;
	if (a->rail && a->chip)
		rc = sensor_cycle(a, &check);
	if (!rc) {
		if (slot < 2 && cam->request8[slot])
			cam->applied8++;
		a->cal = find_client(cam, "xiaomi,calibration", slot);
		rc = a->cal && a->cal->addr == cal_addrs[slot] ? ov_startup(r, slot) : -ENXIO;
	}
	if (rc)
		ov_end(r);
	r->init_status = rc;
	return rc;
}

static int sen_clk(struct receiver *r, unsigned int i, bool on)
{
	struct attempt a = { .cam = r->cam, .sensor = &sensors[i] };
	int rc;

	if (!!(r->enabled & BIT(i)) == on)
		return 0;
	if (on) {
		rc = mux_read(a.cam, a.sensor, &r->mclk_before[i]);
		if (rc)
			return rc;
		if (r->mclk_before[i] != CAMTG_24M) {
			rc = mux_apply(&a, CAMTG_24M);
			if (rc) {
				if (mux_apply(&a, r->mclk_before[i]))
					r->cam->fault = true;
				return rc;
			}
		}
		r->enabled |= BIT(i);
	} else {
		if (r->mclk_before[i] != CAMTG_24M) {
			rc = mux_apply(&a, r->mclk_before[i]);
			if (rc) {
				r->cam->fault = true;
				return rc;
			}
		}
		r->enabled &= ~BIT(i);
	}
	r->clock_calls++;
	return 0;
}

static int sen_close(struct inode *inode, struct file *file)
{
	struct receiver *r = file->private_data;
	int i;

	guard(mutex)(&r->cam->lock);
	if (--r->sen_users == 0) {
		ov_end(r);
		for (i = 0; i < ARRAY_SIZE(sensors); i++)
			sen_clk(r, i, false);
		if (r->mdp && r->mdp->pm_on)
			return 0;
		return receiver_vote(r, false);
	}
	return 0;
}

static int kd_close(struct inode *inode, struct file *file)
{
	struct receiver *r = file->private_data;

	guard(mutex)(&r->cam->lock);
	r->kd_users--;
	if (file == r->owner)
		return ov_end(r);
	return 0;
}

/* The 4.14 driver reports a table ordered in MHz. The board currently
 * uses a single fixed univpll_d4 handoff, with no runtime DFS.
 */
static int isp_level_mhz(struct receiver *r)
{
	u32 mux, khz;

	if (!r->domain_owned || !sen_live(r) || regmap_read(r->cam->top, 0x30, &mux))
		return -EIO;
	khz = mclk_parent_khz(r->cam);
	if ((mux >> 16 & 0x8f) != 3 || khz != 2496000)
		return -ERANGE;
	return khz / 4000;
}

static int isp_rate(struct receiver *r, void __user *out, bool table)
{
	struct isp_rates rates = {};
	int mhz = isp_level_mhz(r);

	if (mhz < 0)
		return mhz;
	rates.mhz[0] = mhz;
	rates.count = 1;
	r->rate_queries++;
	if (!table)
		return put_user(rates.mhz[0], (u32 __user *)out);
	return copy_to_user(out, &rates, sizeof(rates)) ? -EFAULT : 0;
}

static long sen_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	static const u8 timing_generator[] = { 0, 4, 3, 2 };
	struct receiver *r = file->private_data;
	struct camera_mclk m;
	void __user *out = (void __user *)arg;
	int i;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	r->last_sen = _IOC_NR(cmd);
	switch (cmd) {
	case SEN_GET_RANGES:
		r->range_queries++;
		return copy_to_user(out, &sen_ranges, sizeof(sen_ranges)) ? -EFAULT : 0;
	case SEN_ISP_RATES:
	case SEN_CURRENT_ISP:
		return isp_rate(r, out, cmd == SEN_ISP_RATES);
	case SEN_SET_MCLK:
		if (copy_from_user(&m, out, sizeof(m)))
			return -EFAULT;
		if (m.on > 1 || m.mhz != 24)
			return -EINVAL;
		for (i = 0; i < ARRAY_SIZE(timing_generator); i++)
			if (timing_generator[i] == m.tg)
				return sen_clk(r, i, m.on);
		return -EINVAL;
	default:
		return -ENOTTY;
	}
}

/* The paired 64-bit ROM asks for two flat structures without pointers.
 * Only report the compiled sensor's capabilities after physical ID match.
 */
static int get_info2(struct receiver *r, void __user *arg)
{
	struct camera_metadata req;
	struct id_result *s;
	const u8 *data;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.slot >= ARRAY_SIZE(sensors) || !(r->visible & BIT(req.slot)))
		return -ENODEV;
	s = &r->cam->sample[req.slot];
	if (!s->tests || s->result || s->cleanup || s->id != sensors[req.slot].id)
		return -ENODEV;
	data = sensor_metadata[req.slot];
	if (copy_to_user(u64_to_user_ptr(req.info), data, 296) ||
	    copy_to_user(u64_to_user_ptr(req.resolution), data + 296, 148))
		return -EFAULT;
	r->metadata++;
	return 0;
}

/* The legacy driver puts scalar values directly in the caller's second
 * u64. Crop and virtual channel descriptions use an indirect output.
 */
static int sensor_query(struct receiver *r, const struct camera_feature *q)
{
	const struct sensor_scenario *mode;
	struct id_result *s = &r->cam->sample[q->slot];
	u32 __user *length = u64_to_user_ptr(q->size);
	u64 __user *args = u64_to_user_ptr(q->result);
	u64 pair[2];
	u32 size, drive, value;

	if (get_user(size, length))
		return -EFAULT;
	if (q->number == KD_DRIVE) {
		if (size < sizeof(drive))
			return -EMSGSIZE;
		if (copy_from_user(&drive, args, sizeof(drive)))
			return -EFAULT;
		r->drive_mask |= BIT(drive < 31 ? drive : 31);
		/* Stock code selects the requested pin state on next power-up. */
		if (drive > 4)
			return -ERANGE;
		if (q->slot < 2)
			r->cam->request8[q->slot] = drive == 3;
		r->drives++;
		return 0;
	}
	if (!s->tests || s->result || s->cleanup || s->id != sensors[q->slot].id)
		return -ENODEV;
	if (q->number == KD_SET_FLICKER) {
		u16 flicker[2];

		if (size < sizeof(flicker))
			return -EMSGSIZE;
		if (copy_from_user(flicker, args, sizeof(flicker)))
			return -EFAULT;
		r->scalars++;
		return 0;
	}
	if (q->number == KD_GET_TEMP) {
		u32 temp = 25;

		if (size < sizeof(temp))
			return -EMSGSIZE;
		if (put_user(temp, (u32 __user *)args) || put_user(4, length))
			return -EFAULT;
		r->scalars++;
		return 0;
	}
	if (q->slot < ARRAY_SIZE(sensors) &&
	    (q->number == KD_CUR_PERIOD || q->number == KD_CUR_CLOCK ||
	     q->number == KD_AE_FRAMES || q->number == KD_SET_FPS)) {
		if (size < 4)
			return -EMSGSIZE;
		mode = &sensor_modes[q->slot][r->scenario[q->slot]];
		if (q->number == KD_SET_FPS) {
			if (get_user(value, (u32 __user *)args))
				return -EFAULT;
			if (value > 2400)
				return -ERANGE;
			r->fps[q->slot] = value;
			return 0;
		}
		value = q->number == KD_CUR_PERIOD ? mode->period :
			q->number == KD_CUR_CLOCK ? mode->pclk : 2;
		if (q->number == KD_CUR_PERIOD && r->held && r->held_slot == q->slot && r->frame_lines)
			value = (value & 0xffff) | (r->frame_lines << 16);
		if (put_user(value, (u32 __user *)args) || put_user(4, length))
			return -EFAULT;
		r->scalars++;
		return 0;
	}
	if (size < sizeof(pair))
		return -EMSGSIZE;
	if (copy_from_user(pair, args, sizeof(pair)))
		return -EFAULT;
	if (q->number == KD_SET_MAX_FPS) {
		if (pair[0] >= ARRAY_SIZE(sensor_modes[0]) || pair[1] > 2400)
			return -EINVAL;
		r->scalars++;
		return 0;
	}
	if (q->number == KD_FRAME_CTRL && q->slot < ARRAY_SIZE(sensors)) {
		static const u64 margins[ARRAY_SIZE(sensors)] = { 24, 8, 16, 10 };
		u64 result[3] = { pair[0], 1, margins[q->slot] };

		if (size < sizeof(result))
			return -EMSGSIZE;
		if (copy_to_user(args, result, sizeof(result)))
			return -EFAULT;
		r->scalars++;
		return 0;
	}
	if (q->number == KD_PDAF_INFO && !q->slot) {
		struct sensor_pd_block_info {
			u32 offset_x, offset_y, pitch_x, pitch_y, pair_num, sub_w, sub_h;
			u32 pos_l[16][2], pos_r[16][2];
			u32 mirror_flip, blk_x, blk_y, le_first;
			u32 crop[20][2];
		};
		static const struct sensor_pd_block_info pd_info[2] = {
			{
				.offset_x = 40, .offset_y = 16, .pitch_x = 16, .pitch_y = 16,
				.pair_num = 8, .sub_w = 8, .sub_h = 4,
				.blk_x = 284, .blk_y = 215, .mirror_flip = 0,
				.pos_l = { { 47, 18 }, { 55, 18 }, { 43, 22 }, { 51, 22 },
					   { 47, 26 }, { 55, 26 }, { 43, 30 }, { 51, 30 } },
				.pos_r = { { 46, 18 }, { 54, 18 }, { 42, 22 }, { 50, 22 },
					   { 46, 26 }, { 54, 26 }, { 42, 30 }, { 50, 30 } },
			},
			{
				.offset_x = 40, .offset_y = 4, .pitch_x = 16, .pitch_y = 16,
				.pair_num = 8, .sub_w = 8, .sub_h = 4,
				.blk_x = 284, .blk_y = 162, .mirror_flip = 0,
				.pos_l = { { 47, 6 }, { 55, 6 }, { 43, 10 }, { 51, 10 },
					   { 47, 14 }, { 55, 14 }, { 43, 18 }, { 51, 18 } },
				.pos_r = { { 46, 6 }, { 54, 6 }, { 42, 10 }, { 50, 10 },
					   { 46, 14 }, { 54, 14 }, { 42, 18 }, { 50, 18 } },
			},
		};
		const struct sensor_pd_block_info *src;

		BUILD_BUG_ON(sizeof(pd_info[0]) != 460);
		if (pair[0] >= ARRAY_SIZE(sensor_modes[0]) || !pair[1])
			return -EINVAL;
		if (!(BIT(pair[0]) & 0x4b7))
			return 0;
		src = (pair[0] == 2 || pair[0] == 7) ? &pd_info[1] : &pd_info[0];
		if (copy_to_user(u64_to_user_ptr(pair[1]), src, sizeof(*src)))
			return -EFAULT;
		r->scalars++;
		return 0;
	}
	if (q->number == KD_BINNING && !q->slot) {
		if (pair[1] >= ARRAY_SIZE(sensor_modes[0]))
			return -EINVAL;
		value = pair[1] == 8 ? 1000 : pair[1] == 3 || pair[1] == 6 ? 2940 : 1470;
		if (put_user(value, (u32 __user *)args) || put_user(4, length))
			return -EFAULT;
		r->scalars++;
		return 0;
	}
	if (q->number == KD_GAIN_RANGE || q->number == KD_BASE_GAIN || q->number == KD_SHUTTER) {
		const u32 *entry;
		u64 result[3] = { pair[0] };

		if (q->slot >= ARRAY_SIZE(sensor_gain))
			return -EOPNOTSUPP;
		entry = sensor_gain[q->slot];
		if (q->number == KD_BASE_GAIN) {
			result[0] = entry[2];
			result[1] = entry[3];
			result[2] = entry[4];
		} else if (q->number == KD_GAIN_RANGE) {
			result[1] = entry[0];
			result[2] = entry[1];
		} else {
			result[1] = entry[5];
			result[2] = entry[6];
		}
		if (size < sizeof(result) && q->number != KD_SHUTTER)
			return -EMSGSIZE;
		if (copy_to_user(args, result, size >= sizeof(result) ? sizeof(result) : sizeof(pair)))
			return -EFAULT;
		r->gain_queries++;
		return 0;
	}
	if (pair[0] >= ARRAY_SIZE(sensor_modes[0]))
		return -EINVAL;
	mode = &sensor_modes[q->slot][pair[0]];
	switch (q->number) {
	case KD_HDR_CAP:
	case KD_AWB_REQ:
		value = 0;
		break;
	case KD_PDAF_CAP:
		value = !q->slot && !!(BIT(pair[0]) & 0x4b7);
		break;
	case KD_EXP_OFFSET:
		value = q->slot == 1 ? 6160000U : 6150000U;
		break;
	case KD_FPS:
		value = mode->fps10;
		break;
	case KD_MIPI_RATE:
		value = mode->mipi;
		break;
	case KD_PIXEL_CLOCK:
		value = mode->pclk;
		break;
	case KD_PERIOD:
		value = mode->period;
		break;
	case KD_CROP:
		if (copy_to_user(u64_to_user_ptr(pair[1]), mode->crop, sizeof(mode->crop)))
			return -EFAULT;
		r->crops++;
		return 0;
	case KD_VC:
		if (copy_to_user(u64_to_user_ptr(pair[1]), sensor_vc[q->slot][pair[0]],
				 sizeof(sensor_vc[0][0])))
			return -EFAULT;
		r->vc_queries++;
		return 0;
	case KD_VC2: {
		/* These four legacy drivers never fill VC_INFO2. Mirror the
		 * 4.14 wrapper's empty descriptor, with updated == 0.
		 */
		static const u16 absent[61];

		if (copy_to_user(u64_to_user_ptr(pair[1]), absent, sizeof(absent)))
			return -EFAULT;
		r->vc2_absent++;
		return 0;
	}
	default:
		return -EOPNOTSUPP;
	}
	if (put_user((u64)value, args + 1))
		return -EFAULT;
	r->scalars++;
	return 0;
}

static long kd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct receiver *r = file->private_data;
	struct camera_feature query;
	struct camera_info info = {};
	u32 __user *lenp;
	u32 len, bytes;
	int rc;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	r->last_kd = _IOC_NR(cmd);
	if (cmd == KD_GET_INFO)
		return get_info2(r, (void __user *)arg);
	if (cmd == KD_CONTROL)
		return ov_control(r, file, (void __user *)arg);
	if (cmd != KD_FEATURE)
		return -ENOTTY;
	if (copy_from_user(&query, (void __user *)arg, sizeof(query)))
		return -EFAULT;
	r->last_feature = query.number;
	if (query.slot >= ARRAY_SIZE(sensors) || !(r->visible & BIT(query.slot)))
		return -ENODEV;
	switch (query.number) {
	case KD_OPEN:
		return ov_begin(r, file, query.slot);
	case KD_CLOSE:
		if (r->held && (r->owner != file || r->held_slot != query.slot))
			return -EBUSY;
		return ov_end(r);
	case KD_SELECT:
		bytes = sizeof(info);
		break;
	case KD_CHECK_ID:
		bytes = sizeof(info.id);
		break;
	case KD_ALIVE:
		return identify_slot(r->cam, query.slot);
	case KD_STREAM_OFF:
	case KD_STREAM_ON:
		return ov_change_stream(r, file, query.slot, query.number == KD_STREAM_ON);
	case KD_EXPOSURE:
	case KD_GAIN:
	case KD_SET_HDR:
	case KD_SET_PDAF:
		return ov_set_control(r, file, &query);
	case KD_SET_FLICKER:
	case KD_SET_MAX_FPS:
	case KD_GET_TEMP:
	case KD_EXP_OFFSET:
	case KD_FRAME_CTRL:
	case KD_PDAF_INFO:
	case KD_PDAF_CAP:
	case KD_HDR_CAP:
	case KD_AWB_REQ:
	case KD_CUR_PERIOD:
	case KD_CUR_CLOCK:
	case KD_SET_FPS:
	case KD_AE_FRAMES:
	case KD_BINNING:
	case KD_FPS:
	case KD_MIPI_RATE:
	case KD_PIXEL_CLOCK:
	case KD_PERIOD:
	case KD_CROP:
	case KD_VC:
	case KD_VC2:
	case KD_DRIVE:
	case KD_GAIN_RANGE:
	case KD_BASE_GAIN:
	case KD_SHUTTER:
		rc = sensor_query(r, &query);
		if (rc) {
			r->failed_queries++;
			r->failed_feature = query.number;
			r->query_error = rc;
		}
		return rc;
	default:
		if (query.number - 3000U < ARRAY_SIZE(r->unsupported))
			r->unsupported[query.number - 3000U]++;
		else
			r->unknown_cmd++;
		return -EOPNOTSUPP;
	}
	lenp = u64_to_user_ptr(query.size);
	if (get_user(len, lenp))
		return -EFAULT;
	if (len < bytes)
		return -EMSGSIZE;
	rc = identify_slot(r->cam, query.slot);
	if (rc)
		return rc;
	info.id = r->cam->sample[query.slot].id;
	strscpy(info.name, sensor_names[query.slot], sizeof(info.name));
	if (copy_to_user(u64_to_user_ptr(query.result), &info, bytes) || put_user(bytes, lenp))
		return -EFAULT;
	r->selections++;
	return 0;
}

/* Mappings are intentionally unavailable until this particular boot
 * shows both domains active, reset released, isolation and bus protection
 * cleared, and the SENINF gate open. Never map a GPIO or ISP DMA window.
 */
static bool sen_live(struct receiver *r)
{
	u32 domains = BIT(19) | BIT(23);
	u32 state = readl(r->spm + 0x16c) & readl(r->spm + 0x170);
	u32 cam = readl(r->spm + 0x35c);

	if ((state & domains) != domains || (cam & 0x111f) != 0x0d)
		return false;
	if ((readl(r->infra + 0x710) & BIT(1)) || (readl(r->infra + 0x250) & BIT(22)) ||
	    (readl(r->infra + 0x2d0) & 0x3f))
		return false;
	return !(readl(r->cg) & BIT(8));
}

static int sen_mmap(struct file *file, struct vm_area_struct *area)
{
	struct receiver *r = file->private_data;
	const struct sensor_range *region;
	size_t size = area->vm_end - area->vm_start;
	unsigned long pfn = area->vm_pgoff;
	int rc;

	if (!camera_uid() || (area->vm_flags & VM_EXEC) || !(area->vm_flags & VM_SHARED))
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	r->maps++;
	r->map_kb = size >> 10;
	if (pfn == (sen_ranges.core.start >> PAGE_SHIFT)) {
		r->map_kind = 1;
		region = &sen_ranges.core;
	} else if (pfn == (sen_ranges.phy.start >> PAGE_SHIFT)) {
		r->map_kind = 2;
		region = &sen_ranges.phy;
	} else {
		r->map_kind = 3;
		return r->last_result = -EINVAL;
	}
	if (size != region->bytes)
		return r->last_result = -EINVAL;
	if (READ_ONCE(r->cam->pm_suspended_live)) {
		rc = cam_pm_restore_locked(r->cam);
		if (rc)
			return r->last_result = rc;
	}
	if (!r->armed)
		return r->last_result = -EINVAL;
	if (!r->proven || !r->domain_owned) {
		dev_warn(r->cam->dev, "sen_mmap EHOSTDOWN: proven=%u owned=%u armed=%u pm_susp=%u\n",
			 r->proven, r->domain_owned, r->armed, r->cam->pm_suspended_live);
		return r->last_result = -EHOSTDOWN;
	}
	/* Tolerate brief DIS/MM protect transition during fast cold-boot modeset. */
	if (!sen_live(r)) {
		int wait_i;

		for (wait_i = 0; wait_i < 200 && !sen_live(r); wait_i++)
			usleep_range(5000, 6000);
		if (!sen_live(r)) {
			u32 s0 = readl(r->spm + 0x16c), s1 = readl(r->spm + 0x170);
			u32 cam_pwr = readl(r->spm + 0x35c);
			u32 i710 = readl(r->infra + 0x710);
			u32 i250 = readl(r->infra + 0x250);
			u32 i2d0 = readl(r->infra + 0x2d0);
			bool cam_safe = ((s0 & s1) & (BIT(19) | BIT(23))) == (BIT(19) | BIT(23)) &&
					(cam_pwr & 0x111f) == 0x0d &&
					!(i710 & BIT(1)) && !(i250 & BIT(22)) && !(i2d0 & 0x3f);

			dev_warn(r->cam->dev,
				 "sen_mmap !sen_live: sts=%x,%x cam=%x i710=%x i250=%x i2d0=%x cg=%x\n",
				 s0, s1, cam_pwr, i710, i250, i2d0,
				 cam_safe ? readl(r->cg) : 0xdeadbeefU);
			return r->last_result = -EHOSTDOWN;
		}
	}
	vm_flags_clear(area, VM_MAYEXEC);
	vm_flags_set(area, VM_IO | VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
	area->vm_page_prot = pgprot_device(area->vm_page_prot);
	rc = io_remap_pfn_range(area, area->vm_start, pfn, size, area->vm_page_prot);
	r->last_result = rc;
	return rc;
}

static const struct file_operations sen_ops = {
	.owner = THIS_MODULE, .open = sen_open, .release = sen_close,
	.unlocked_ioctl = sen_ioctl, .mmap = sen_mmap,
};
static const struct file_operations kd_ops = {
	.owner = THIS_MODULE, .open = kd_open, .release = kd_close,
	.unlocked_ioctl = kd_ioctl,
};

static bool cal_ready(struct calibration_port *port)
{
	struct receiver *r = port->rx;
	const struct id_result *s = &r->cam->sample[port->index];

	return r->armed && !r->cam->fault && (r->visible & BIT(port->index)) &&
	       s->tests && !s->result && !s->cleanup && s->id == sensors[port->index].id;
}

static int cal_open(struct inode *inode, struct file *file)
{
	struct calibration_port *port = container_of(file->private_data, struct calibration_port, misc);
	struct receiver *r = port->rx;

	if (!camera_uid())
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if (!cal_ready(port))
		return -ENODEV;
	r->cal_users++;
	r->cal_opens++;
	file->private_data = port;
	return 0;
}

static int cal_close(struct inode *inode, struct file *file)
{
	struct calibration_port *port = file->private_data;

	guard(mutex)(&port->rx->cam->lock);
	port->rx->cal_users--;
	return 0;
}

static loff_t cal_seek(struct file *file, loff_t off, int whence)
{
	return fixed_size_llseek(file, off, whence, CAL_LENGTH);
}

static long cal_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct calibration_port *port = file->private_data;
	u32 id;

	if (!camera_uid())
		return -EACCES;
	if (cmd != CAL_SET_ID)
		return -ENOTTY;
	if (get_user(id, (u32 __user *)arg))
		return -EFAULT;
	return id == sensors[port->index].id ? 0 : -ENODEV;
}

static int cal_fetch(struct calibration_port *port, u8 *dst, u16 len, u16 off)
{
	static const u8 addresses[] = { 0x51, 0x51, 0x52, 0x50 };
	struct cam *cam = port->rx->cam;
	unsigned int i = port->index;
	struct attempt a = {
		.cam = cam, .sensor = &sensors[i], .mck = select_clock_pin(cam, i),
		.reset = cam->reset[i], .cal_data = dst, .cal_size = len, .cal_offset = off,
	};
	struct id_result check = {};
	int rc = -ENXIO;

	lockdep_assert_held(&cam->lock);
	if (port->rx->held) {
		struct attempt req = *port->rx->held;

		if (i != port->rx->held_slot || !cam->occupied)
			return -EBUSY;
		req.cal_data = dst;
		req.cal_size = len;
		req.cal_offset = off;
		return read_calibration(&req);
	}
	a.rail = find_client(cam, "xiaomi,regulators", a.sensor->wl);
	a.chip = find_client(cam, "xiaomi,sensors", i);
	a.cal = find_client(cam, "xiaomi,calibration", i);
	if (a.rail && a.chip && a.cal && a.cal->addr == addresses[i])
		rc = sensor_cycle(&a, &check);
	if (a.cal)
		put_device(&a.cal->dev);
	if (a.chip)
		put_device(&a.chip->dev);
	if (a.rail)
		put_device(&a.rail->dev);
	return rc;
}

static ssize_t cal_read(struct file *file, char __user *out, size_t len, loff_t *pos)
{
	struct calibration_port *port = file->private_data;
	struct receiver *r = port->rx;
	u8 *buf;
	int rc;

	if (!camera_uid())
		return -EACCES;
	if (*pos < 0 || *pos > CAL_LENGTH || len > CAL_LENGTH - *pos)
		return -EINVAL;
	if (!len)
		return 0;
	buf = kzalloc(len, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	scoped_guard(mutex, &r->cam->lock) {
		rc = cal_ready(port) ? cal_fetch(port, buf, len, *pos) : -ENODEV;
		r->cal_last = rc;
		if (rc)
			r->cal_errors++;
		else {
			r->cal_reads++;
			r->cal_bytes += len;
		}
	}
	if (!rc && copy_to_user(out, buf, len))
		rc = -EFAULT;
	kfree_sensitive(buf);
	if (rc)
		return rc;
	*pos += len;
	return len;
}

static const struct file_operations cal_ops = {
	.owner = THIS_MODULE, .open = cal_open, .release = cal_close,
	.read = cal_read, .llseek = cal_seek, .unlocked_ioctl = cal_ioctl,
};

#include "chopin-cam-irq.h"
#include "chopin-cam-queue.h"
#include "chopin-cam-isp.h"
#include "chopin-cam-image.h"
static void receiver_drop(void *data);
#include "chopin-cam-dip.h"
#include "chopin-cam-cmdq.h"
#include "chopin-cam-rsc.h"
#include "chopin-cam-af.h"
#include "chopin-cam-link.h"
#include "chopin-cam-mfb.h"
#include "chopin-cam-apu.h"
#include "chopin-cam-meta.h"
#include "chopin-cam-ccu.h"
#include "chopin-ccu-loader.h"
#include "chopin-ccu-boot.h"
#include "chopin-ccu-hal.h"
#include "chopin-cam-valid.h"
#include "chopin-cam-run.h"

static ssize_t receiver_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct receiver *r = cam->receiver;
	u32 a, b, c, d;
	int n, i;

	guard(mutex)(&cam->lock);
	if (regmap_read(cam->top, 0x20, &a) || regmap_read(cam->top, 0x30, &b) ||
	    regmap_read(cam->top, 0xb0, &c) || regmap_read(cam->top, 0xc0, &d))
		return -EIO;
	n = sysfs_emit(buf, "mdp=%x cam=%x sts=%x,%x top=%x,%x,%x,%x\n",
		       readl(r->spm + 0x34c), readl(r->spm + 0x35c),
		       readl(r->spm + 0x16c), readl(r->spm + 0x170),
		       a >> 8 & 255, b >> 16 & 255, c >> 16, d & 65535);
	n += sysfs_emit_at(buf, n, "interconnect=%x,%x,%x ack=%x,%x,%x\n",
			   readl(r->infra + 0x710), readl(r->infra + 0x250), readl(r->infra + 0x2d0),
			   readl(r->infra + 0x724), readl(r->infra + 0x258), readl(r->infra + 0x2ec));
	n += sysfs_emit_at(buf, n, "power=%u checked=%u cycles=%u stage=%u status=%d gates=%x\n",
			   r->domain_owned, r->proven, r->cycles, r->stage, r->domain_err, r->cam_gates);
	n += sysfs_emit_at(buf, n, "armed=%u sen_open=%u kd_open=%u active=%u,%u ranges=%u clock=%u maps=%u region=%u kb=%u result=%d\n",
			   r->armed, r->sen_opens, r->kd_opens, r->sen_users, r->kd_users,
			   r->range_queries, r->clock_calls, r->maps, r->map_kind, r->map_kb,
			   r->last_result);
	n += sysfs_emit_at(buf, n, "sen_cmd=%u kd_cmd=%u feature=%u selections=%u metadata=%u\n",
			   r->last_sen, r->last_kd, r->last_feature, r->selections, r->metadata);
	n += sysfs_emit_at(buf, n, "slots=%u rate_queries=%u unknown=%u\n",
			   r->visible, r->rate_queries, r->unknown_cmd);
	n += sysfs_emit_at(buf, n, "scalars=%u crops=%u vc2_absent=%u drives=%u failed_queries=%u\n",
			   r->scalars, r->crops, r->vc2_absent, r->drives, r->failed_queries);
	n += sysfs_emit_at(buf, n, "vc_queries=%u gain_queries=%u failed_feature=%u query_error=%d drive_mask=%u applied8=%u\n",
			   r->vc_queries, r->gain_queries, r->failed_feature, r->query_error,
			   r->drive_mask, cam->applied8);
	n += sysfs_emit_at(buf, n, "cal_users=%u cal_opens=%u cal_reads=%u cal_bytes=%u cal_errors=%u cal_last=%d\n",
			   r->cal_users, r->cal_opens, r->cal_reads, r->cal_bytes, r->cal_errors, r->cal_last);
	n += sysfs_emit_at(buf, n, "init_calls=%u held=%u slot=%u init_status=%d last_write=%u standby=%u pdc=%u down=%u\n",
			   r->init_calls, !!r->held, r->held_slot, r->init_status, r->last_write,
			   r->standby_ok, r->pdc_ok, r->power_downs);
	n += cam_heap_stats(r->heap, buf, n);
	n += sysfs_emit_at(buf, n, "isp_enabled=%u opens=%u users=%u clocks=%u unknown=%u requests=%llx map_calls=%u windows=%x\n",
			   r->isp_enabled, r->isp_opens, r->isp_users, r->isp_clocks, r->isp_unknown,
			   r->isp_requests, r->isp_map_calls, r->isp_windows);
	n += isp_irq_stats(r, buf, n);
	n += sysfs_emit_at(buf, n, "isp_client=%u failed=%u node=%u last=%d blocked=%u votes=%u mhz=%u times=%u qos=%u\n",
			   r->reset_calls, r->reset_failed, r->reset_node, r->reset_errno,
			   r->reset_blocked, r->isp_votes, r->isp_rate_mhz, r->isp_times, r->isp_qos);
	n += isp_buffer_stats(r, buf, n);
	n += image_stats(r, buf, n);
	n += dip_stats(r, buf, n);
	n += rsc_stats(r, buf, n);
	n += mfb_stats(r, buf, n);
	n += af_stats(r, buf, n);
	n += apu_stats(r, buf, n);
	n += mdp_info_stats(r, buf, n);
	n += preview_stats(r, buf, n);
	n += preview_result(r, buf, n);
	n += sysfs_emit_at(buf, n, "ge_opens=%u users=%u reads=%u writes=%u errors=%u last=%d\n",
			   r->ge_opens, r->ge_users, r->ge_reads, r->ge_writes, r->ge_fail, r->ge_last);
	n += ccu_stats(r, buf, n);
	n += controller_stats(r, buf, n);
	n += controller_boot_stats(r, buf, n);
	n += control_stats(r, buf, n);
	n += sysfs_emit_at(buf, n, "sensor_ctrl=%u exposures=%u gains=%u frame_lines=%u\n",
			   r->last_control, r->exposures, r->gains, r->frame_lines);
	n += sysfs_emit_at(buf, n, "sensor_step=%u register=%u expected=%u observed=%u pdaf_calls=%u pdaf_mode=%u\n",
			   r->output_step, r->output_reg, r->expected, r->observed, r->pdaf_calls, r->pdaf_mode);
	n += sysfs_emit_at(buf, n, "sensor_chart=%u set=%u controls=%u programs=%u modes=%u,%u size=%u,%u live=%u starts=%u stops=%u vf_on=%u vf_off=%u vf_errors=%u error=%d live_mode=%u\n",
			   r->chart, r->mode_set, r->controls, r->mode_writes, r->scenario[0],
			   r->scenario[1], r->width, r->height, r->streaming, r->stream_on,
			   r->stream_off, r->view_on, r->view_off, r->view_fail, r->output_error,
			   r->live);
	n += sysfs_emit_at(buf, n, "img1=%x img2=%x mux=%x,%x mm2=%x mm2ack=%x ipe=%x ipe_mux=%x\n",
			   readl(r->spm + 0x330), readl(r->spm + 0x334), (a >> 16) & 0x8f,
			   (a >> 24) & 0x8f, readl(r->infra + 0xdc8), readl(r->infra + 0xdd8),
			   readl(r->spm + 0x338), b & 0x8f);
	n += sysfs_emit_at(buf, n, "unsupported");
	for (i = 0; i < ARRAY_SIZE(r->unsupported); i++)
		if (r->unsupported[i])
			n += sysfs_emit_at(buf, n, " %u=%u", 3000 + i, r->unsupported[i]);
	return n + sysfs_emit_at(buf, n, "\n");
}

static ssize_t receiver_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct cam *cam = dev_get_drvdata(dev);
	struct receiver *r = cam->receiver;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&cam->lock);
	if (r->sen_users || r->kd_users || r->cal_users || r->isp_users || r->ge_users ||
	    (r->dip && r->dip->users) || (r->rsc && r->rsc->users) ||
	    (r->mfb && r->mfb->users) || (r->af && r->af->users) ||
	    (r->provider && r->provider->users) || (r->discovery && r->discovery->users))
		return -EBUSY;
	if (sysfs_streq(buf, "power") && !r->armed && !r->proven && !cam->fault) {
		int rc = receiver_vote(r, true);

		if (!rc)
			rc = receiver_vote(r, false);
		if (rc)
			return rc;
		r->proven = true;
	} else if (sysfs_streq(buf, "off")) {
		int rc = 0;

		if (atomic_read(&r->heap->clients))
			return -EBUSY;
		if (r->provider && r->provider->active) {
			rc = control_finish(r->provider);
			if (rc)
				return rc;
			r->provider->active = false;
		}
		if (r->link && r->link->on) {
			/* An unfinished writer still owns the camera mappings. */
			cam->fault = true;
			return -EBUSY;
		}
		if (r->rsc && READ_ONCE(r->rsc->enabled)) {
			rc = rsc_quiesce(r->rsc);
			if (rc)
				return rc;
		}
		if (r->mfb && READ_ONCE(r->mfb->enabled)) {
			rc = mfb_quiesce(r->mfb);
			if (rc)
				return rc;
		}
		if (r->dip && r->dip->enabled) {
			rc = dip_idle(r);
			if (rc)
				return rc;
			r->dip->enabled = false;
		}
		if (r->isp_enabled) {
			rc = isp_irq_close(r);
			if (rc)
				return rc;
			isp_unpin(r->buffers, -1);
		}
		cam_heap_drop(r->heap);
		r->armed = false;
		r->chart = false;
		r->live = false;
		r->execute = false;
		r->visible = 0;
		if (r->ccu && r->ccu->refs) {
			rc = ccu_detach(r->ccu);
			if (rc)
				return rc;
		}
		if (r->mdp && r->mdp->post_refs) {
			rc = image_stop(r->images);
			if (rc)
				return rc;
		}
		if (r->isp_enabled) {
			r->isp_enabled = false;
			rc = raw_session_stop(r->raw);
			r->mdp->last = rc;
		} else if (r->mdp && r->mdp->pm_on) {
			rc = mdp_endpoint_stop(r->mdp);
			rc = mdp_quiesce(r->mdp) ?: rc;
			r->mdp->last = rc;
		}
		if (rc)
			return rc;
	} else if (!cam->fault && r->proven && !r->armed) {
		if (sysfs_streq(buf, "discovery"))
			r->visible = GENMASK(3, 0);
		else if (sysfs_streq(buf, "pair"))
			r->visible = BIT(0) | BIT(1);
		else if (sysfs_streq(buf, "pairmem")) {
			int rc = cam_heap_enable(r->heap);

			if (rc)
				return rc;
			r->visible = BIT(0) | BIT(1);
		} else if (sysfs_streq(buf, "linkcheck")) {
			int rc = preview_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "ccuboot")) {
			int rc = controller_boot_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "ccuload")) {
			int rc = controller_load_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "ccumem")) {
			int rc = ccu_memory_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "dipcheck")) {
			int rc = dip_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "rsccheck")) {
			int rc = rsc_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "imagecheck")) {
			int rc = image_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "ispcheck")) {
			int rc = isp_irq_trial(r);

			return rc ? rc : count;
		} else if (sysfs_streq(buf, "isp") || sysfs_streq(buf, "post") ||
			   sysfs_streq(buf, "pipeline") || sysfs_streq(buf, "ccupipe") ||
			   sysfs_streq(buf, "chart") || sysfs_streq(buf, "tiles") ||
			   sysfs_streq(buf, "live")) {
			bool live = sysfs_streq(buf, "live");
			bool execute = live || sysfs_streq(buf, "tiles");
			bool chart = !live && (execute || sysfs_streq(buf, "chart"));
			bool controller = live || chart || sysfs_streq(buf, "ccupipe");
			bool pipeline = controller || sysfs_streq(buf, "pipeline");
			bool post = pipeline || sysfs_streq(buf, "post");
			int rc;

			if ((execute && (!r->link || !r->link->verified || r->link->on ||
					 !r->rsc || !r->rsc->verified)) ||
			    (controller && (!r->provider || !r->ccu->core->service->complete)) ||
			    (pipeline && (!r->dip || !r->dip->verified)) ||
			    !r->irq || !r->irq->checked || !r->raw->routes_ok ||
			    (!r->heap->online && atomic_read(&r->heap->clients)))
				return -EHOSTDOWN;
			rc = raw_session_start(r->raw, false);
			if (rc)
				return rc;
			if (post) {
				rc = image_start(r->images, false);
				if (rc)
					return cam->fault ? rc : raw_session_stop(r->raw) ?: rc;
			}
			if (controller)
				rc = ccu_attach(r->ccu, false);
			if (!rc)
				rc = isp_irq_open(r, false);
			if (!rc) {
				r->heap->mdp = r->mdp;
				rc = cam_heap_enable(r->heap);
				if (rc) {
					r->heap->mdp = NULL;
					rc = isp_irq_close(r) ?: rc;
				}
			}
			if (rc) {
				if (!cam->fault && controller && r->ccu->refs)
					rc = ccu_detach(r->ccu) ?: rc;
				if (!cam->fault && post)
					rc = image_stop(r->images) ?: rc;
				return cam->fault ? rc : raw_session_stop(r->raw) ?: rc;
			}
			r->visible = execute ? GENMASK(3, 0) : (BIT(0) | BIT(1));
			r->isp_enabled = true;
			r->dip->enabled = pipeline;
			if (r->rsc)
				WRITE_ONCE(r->rsc->enabled, execute);
			if (r->mfb)
				WRITE_ONCE(r->mfb->enabled, execute);
			r->provider->active = controller;
			r->chart = chart;
			r->live = live;
			r->execute = execute;
		} else if (sysfs_streq(buf, "mapped")) {
			struct cam_mdp *m = r->mdp;
			int rc;

			if (!m || !m->test_ok ||
			    (!r->heap->online && atomic_read(&r->heap->clients)))
				return -EHOSTDOWN;
			rc = mdp_wake(m);
			if (!rc)
				rc = mdp_endpoint_start(m);
			if (!rc) {
				r->heap->mdp = m;
				rc = cam_heap_enable(r->heap);
			}
			if (rc) {
				r->heap->mdp = NULL;
				rc = mdp_endpoint_stop(m) ?: rc;
				rc = mdp_quiesce(m) ?: rc;
				m->last = rc;
				return rc;
			}
			r->visible = BIT(0) | BIT(1);
		} else if (sysfs_streq(buf, "main"))
			r->visible = BIT(0);
		else if (sysfs_streq(buf, "front"))
			r->visible = BIT(1);
		else
			return -EINVAL;
		r->armed = true;
	} else
		return -EINVAL;
	return count;
}
static struct device_attribute dev_attr_receiver =
	__ATTR(receiver, 0600, receiver_show, receiver_store);

static void receiver_drop(void *data)
{
	misc_deregister(data);
}

static int receiver_register(struct cam *cam)
{
	static const char *const names[] = {
		"camera_eeprom0", "camera_eeprom1", "camera_eeprom2", "camera_eeprom3"
	};
	struct device *dev = cam->dev;
	struct receiver *r;
	int rc, i;

	BUILD_BUG_ON(sizeof(struct camera_info) != 48);
	BUILD_BUG_ON(sizeof(struct ov_request) != 24);
	BUILD_BUG_ON(ARRAY_SIZE(names) != ARRAY_SIZE(sensors));
	BUILD_BUG_ON(sizeof(struct camera_metadata) != 24);
	BUILD_BUG_ON(ARRAY_SIZE(sensor_metadata) != ARRAY_SIZE(sensors));
	BUILD_BUG_ON(ARRAY_SIZE(sensor_modes) != ARRAY_SIZE(sensors));
	BUILD_BUG_ON(sizeof(struct sensor_scenario) != 48);
	BUILD_BUG_ON(sizeof(sensor_metadata[0]) != 296 + 148);
	BUILD_BUG_ON(sizeof(struct camera_feature) != 24);
	BUILD_BUG_ON(sizeof(struct sensor_regions) != 24);
	BUILD_BUG_ON(sizeof(struct camera_mclk) != 12);
	BUILD_BUG_ON(sizeof(struct isp_rates) != 44);
	r = devm_kzalloc(dev, sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	r->cam = cam;
	cam->receiver = r;
	rc = cam_heap_setup(dev, &r->heap);
	if (rc)
		return rc;
	rc = cam_heap_enable(r->heap);
	if (rc)
		return rc;
	r->spm = devm_ioremap(dev, 0x10006000, 0x1000);
	r->infra = devm_ioremap(dev, 0x10001000, 0x1000);
	r->cg = devm_ioremap(dev, 0x1a000000, 0x1000);
	if (!r->spm || !r->infra || !r->cg)
		return -ENOMEM;
	rc = mdp_setup(r);
	if (rc)
		return rc;
	rc = raw_setup(r);
	if (rc)
		return rc;
	if (r->raw) {
		BUILD_BUG_ON(sizeof(struct cq_buffer_ctrl) != 40);
		BUILD_BUG_ON(sizeof(struct cq_buffer_id) != 104);
		BUILD_BUG_ON(sizeof(struct cq_note) != 44);
		r->buffers = devm_kzalloc(dev, sizeof(*r->buffers), GFP_KERNEL);
		if (!r->buffers)
			return -ENOMEM;
		rc = image_setup(r);
		if (rc)
			return rc;
		rc = isp_irq_setup(r);
		if (rc)
			return rc;
		rc = dip_setup(r);
		if (rc)
			return rc;
		rc = rsc_setup(r);
		if (rc)
			return rc;
		rc = af_setup(r);
		if (rc)
			return rc;
		rc = mdp_info_setup(r);
		if (rc)
			return rc;
		rc = preview_setup(r);
		if (rc)
			return rc;
		rc = mfb_setup(r);
		if (rc)
			return rc;
		rc = apu_setup(r);
		if (rc)
			return rc;
		rc = cam_ge_setup(r);
		if (rc)
			return rc;
		rc = ccu_setup(r);
		if (rc)
			return rc;
		rc = controller_setup(r);
		if (rc)
			return rc;
		rc = controller_irq_setup(r);
		if (rc)
			return rc;
		rc = control_device_setup(r);
		if (rc)
			return rc;
		r->isp = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "camera-isp",
			.fops = &isp_ops, .parent = dev, .mode = 0600 };
		rc = misc_register(&r->isp);
		if (rc)
			return rc;
		rc = devm_add_action_or_reset(dev, receiver_drop, &r->isp);
		if (rc)
			return rc;
	}
	r->sen = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "seninf",
		.fops = &sen_ops, .parent = dev, .mode = 0600 };
	r->kd = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "kd_camera_hw",
		.fops = &kd_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&r->sen);
	if (rc)
		return rc;
	rc = devm_add_action_or_reset(dev, receiver_drop, &r->sen);
	if (rc)
		return rc;
	rc = misc_register(&r->kd);
	if (rc)
		return rc;
	rc = devm_add_action_or_reset(dev, receiver_drop, &r->kd);
	if (rc)
		return rc;
	for (i = 0; i < ARRAY_SIZE(sensors); i++) {
		struct calibration_port *port = &r->cal[i];

		port->rx = r;
		port->index = i;
		port->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR,
			.name = names[i], .fops = &cal_ops, .parent = dev, .mode = 0400 };
		rc = misc_register(&port->misc);
		if (rc)
			return rc;
		rc = devm_add_action_or_reset(dev, receiver_drop, &port->misc);
		if (rc)
			return rc;
	}
	return 0;
}
#endif
