// SPDX-License-Identifier: GPL-2.0-only
// K10A sensor co-processor. Explicit cold start only, using LK's own image.
#include <linux/capability.h>
#include <clocksource/arm_arch_timer.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/regmap.h>
#include <linux/sizes.h>
#include <linux/unaligned.h>
#include "chopin-scp-wire.h"

#define SCP_TCM_BYTES	0x180000
#define SCP_DRAM		0x9fa00000
#define SCP_SHARED	0x8f000000
#define SCP_BYTES	0x500000
#define CORE_RESET	0x00
#define CORE_RESV	0x44
#define CORE_SIZE	0x48
#define CORE_REBOOT	0x54
#define CORE_STATUS	0x70
#define CORE_PC		0x80
#define K10A_FIFO	(SCP_SHARED + 0x4e300)
#define READY_PIN	BIT(20)
#define READY_PIN1	BIT(15)
#define MPOOL_IN	BIT(17)
#define MPOOL_OUT	BIT(0)
#define LOGGER_ADDR	(K10A_FIFO + SZ_1M)
#define LOGGER_SIZE	0x180000
#define LOGGER_RX	BIT(12)
#define LOGGER_TX	BIT(3)
#define LOGGER_INIT	0x4c4f4701

/* mt6885/scp_ipi_table.h uses 64-bit slots, count rounded up per pin.
 * MBOX1 TX: APCCCI 0, DVFS 1, SLEEP 2, TEST 3, ULTRA 4, CONNSYS 9.
 * RX: APCCCI 14, ERROR 15, READY 20, DUMP 21, ACK 22, ULTRA 23.
 * Elliptic uses legacy pool ID 4 in MBOX2, never the direct sound pin.
 */
#define ULTRA_TX	BIT(4)
#define ULTRA_ACK	BIT(22)
#define ULTRA_RX	BIT(23)
#define IPI_ELLIPTIC	4
#define ELLIPTIC_BYTES	40
/* VOW, sensors, logger, audio IPI, barge-in. No SCP_PARAMS on MT6885. */
#define ULTRA_BASE	(LOGGER_ADDR + LOGGER_SIZE + 0x19000 + 0x4600)
#define ULTRA_SIZE	0x19000
#define ELLIPTIC_BASE	(ULTRA_BASE + ULTRA_SIZE)
#define ELLIPTIC_SIZE	0x8000
static_assert(ELLIPTIC_BASE + ELLIPTIC_SIZE <= SCP_SHARED + SCP_BYTES);

static ATOMIC_NOTIFIER_HEAD(elliptic_chain);
static DEFINE_MUTEX(audio_bind_lock);
static struct scp_k10a *audio_scp;

int chopin_scp_audio_register(struct notifier_block *nb);
int chopin_scp_audio_unregister(struct notifier_block *nb);
int chopin_scp_audio_region(bool debug, phys_addr_t *base, size_t *size);
int chopin_scp_audio_send(unsigned int id, const void *data, size_t len);
int chopin_scp_audio_receive(unsigned int id, u32 *words, size_t count);

struct scp_k10a {
	struct device *dev;
	void __iomem *clk, *core[2], *tcm;
	void __iomem *m1_tx;
	void __iomem *m1, *m1_rx, *m2, *m2_tx, *m2_rx, *fifo;
	void __iomem *m3, *m3_rx, *m4, *m4_rx;
	void __iomem *cfg, *m3_tx, *logger;
	struct regmap *infra;
	struct mutex lock;
	bool image_reserved, share_reserved;
	bool attempted, ready, initialized, configured;
	bool owned;
	bool logger_init, logger_sent, awake, spm_acked;
	int lock_result, unlock_result;
	u32 logger_offset, logger_bytes;
	unsigned int packets, ack, notify, malformed, busy, tx, messages;
	u32 seen1, seen2, ready_size, id_mask, action_mask, seq;
	u32 seen3, seen4, ready_size1;
	u32 reply_seq, reply_reason;
	u8 reply_bytes, reply_status;
	u32 samples, bad_fifo, backwards, min_delta_us, max_delta_us;
	u32 wp, seen, off_sent, accel_info;
	s64 xyz[3];
	int last_result;
	struct k10a_hf *hf;
};

#ifdef CHOPIN_HF
static void hf_receive(struct scp_k10a *s, const u8 *packet, u32 len);
#endif

static bool scp_reserved(const char *name, phys_addr_t base)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, name);
	struct reserved_mem *region;
	struct resource res;
	bool match = false;

	if (!np)
		return false;
	if (!of_property_read_bool(np, "no-map"))
		goto done;
	region = of_reserved_mem_lookup(np);
	if (region)
		match = region->base == base && region->size == SCP_BYTES;
	else if (!of_address_to_resource(np, 0, &res))
		match = res.start == base && resource_size(&res) == SCP_BYTES;
done:
	of_node_put(np);
	return match;
}

static void __iomem *scp_window(struct platform_device *pdev, const char *name,
			       resource_size_t start, size_t size)
{
	struct resource *res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);

	if (!res || res->start != start || resource_size(res) != size)
		return ERR_PTR(-EINVAL);
	return devm_ioremap_resource(&pdev->dev, res);
}

static ssize_t handoff_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct scp_k10a *s = dev_get_drvdata(dev);
	u32 pd0, pd1, tail, l1, pc0, pc1, info[8];
	int n, i;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&s->lock);
	n = sysfs_emit(buf, "image_reserved=%d share_reserved=%d\n",
		       s->image_reserved, s->share_reserved);
	if (!s->image_reserved || !s->share_reserved)
		return n;
	pd0 = readl(s->clk + 0x80);
	pd1 = readl(s->clk + 0x84);
	l1 = readl(s->clk + 0x2c);
	tail = readl(s->clk + 0x94);
	n += sysfs_emit_at(buf, n, "mux=%x enable=%x safe=%x pd0=%x pd1=%x l1=%x tail=%x\n",
			   readl(s->clk), readl(s->clk + 4), readl(s->clk + 8),
			   pd0, pd1, l1, tail);
	pc0 = readl(s->core[0] + CORE_PC);
	pc1 = readl(s->core[1] + CORE_PC);
	usleep_range(2800, 3400);
	n += sysfs_emit_at(buf, n, "reset=%x,%x status=%x,%x pc_changed=%d,%d reboot=%x\n",
			   readl(s->core[0] + CORE_RESET), readl(s->core[1] + CORE_RESET),
			   readl(s->core[0] + CORE_STATUS), readl(s->core[1] + CORE_STATUS),
			   pc0 != readl(s->core[0] + CORE_PC),
			   pc1 != readl(s->core[1] + CORE_PC), readl(s->core[0] + CORE_REBOOT));
	n += sysfs_emit_at(buf, n, "shared_window=%d size=%x\n",
			   readl(s->core[0] + CORE_RESV) == SCP_SHARED,
			   readl(s->core[0] + CORE_SIZE));
	/* Only the loader's region table, never code, payloads or task pointers. */
	if (pd0 & BIT(0))
		return n;
	for (i = 0; i < ARRAY_SIZE(info); ++i)
		info[i] = readl(s->tcm + 4 + i * 4);
	n += sysfs_emit_at(buf, n,
			   "loader=%x/%x firmware=%x/%x pool=%x/%x backup=%x abi=%x\n",
			   info[0], info[1], info[2], info[3], info[4], info[5], info[6], info[7]);
	return n;
}
static DEVICE_ATTR_ADMIN_RO(handoff);

/* The MT6885 IPI table uses pairs of 32-bit words as mailbox pin slots.
 * READY0 and READY1 share the same stock callback. MBOX2 and MBOX4 each
 * have 34 outgoing words and 30 incoming words.
 * No interrupt line is requested during bring-up. Consume only these pins.
 */
static int hub_tx(struct scp_k10a *s, u32 id, const u8 *data, size_t len)
{
	u8 frame[34 * 4] = {};
	u32 pending;
	int i;

	if (len > sizeof(frame) - 8 || !s->ready)
		return -EINVAL;
	if (readl_poll_timeout(s->m2_tx, pending, !(pending & MPOOL_OUT), 100, 20000)) {
		s->busy++;
		return -EBUSY;
	}
	k10a_le32(frame, id);
	k10a_le32(frame + 4, len);
	memcpy(frame + 8, data, len);
	for (i = 0; i < sizeof(frame); i += 4)
		writel_relaxed(get_unaligned_le32(frame + i), s->m2 + i);
	wmb();
	writel(MPOOL_OUT, s->m2_tx);
	s->tx++;
	return 0;
}

static void hub_pool(struct scp_k10a *s, void __iomem *base, void __iomem *rx)
{
	u32 id, len;
	u8 packet[112];
	int i;

	id = readl(base + 34 * 4);
	len = readl(base + 35 * 4);
	if (!len || len > sizeof(packet) || id > 5) {
		s->malformed++;
		writel(MPOOL_IN, rx);
		return;
	}
	for (i = 0; i < len; i += 4)
		k10a_le32(packet + i, readl(base + 36 * 4 + i));
	writel(MPOOL_IN, rx);
	s->packets++;
	s->id_mask |= BIT(id);
	if (id == IPI_ELLIPTIC && base == s->m2 && len >= 8 && len <= ELLIPTIC_BYTES)
		atomic_notifier_call_chain(&elliptic_chain, len, packet);
	if (id == 3 && len >= 4) {
#ifdef CHOPIN_HF
		if (s->hf)
			hf_receive(s, packet, len);
#endif
		if (packet[1] < 32)
			s->action_mask |= BIT(packet[1]);
		if (packet[1] == 6) {
			s->notify++;
			if (!packet[2])
				s->initialized = true;
			else if (len >= 12 && (packet[2] == 1 || packet[2] == 4))
				s->wp = get_unaligned_le32(packet + 8);
		} else if (packet[1] == 4 && !packet[2]) {
			s->configured = true;
		} else if (packet[1] == 5 && packet[0] == 0 && !packet[2] &&
			   len >= 24 && get_unaligned_le32(packet + 4) == 12 &&
			   !strncmp((char *)packet + 8, "icm40607_acc", 12)) {
			s->accel_info++;
		}
	} else if (id == 1 && len >= 14 && packet[0] == 0x31 && s->ready) {
		u8 token[4];

		/* Match the shipping CHREX transport's consumed-length receipt. */
		k10a_le32(token, len);
		if (!hub_tx(s, 2, token, sizeof(token)))
			s->ack++;
		if (packet[9] + 14 == len &&
		    k10a_crc(packet, len - 4) == get_unaligned_le32(packet + len - 4)) {
			s->messages++;
			s->reply_seq = get_unaligned_le32(packet + 1);
			s->reply_reason = get_unaligned_le32(packet + 5);
			s->reply_bytes = packet[9];
			s->reply_status = packet[9] ? packet[10] : 0;
		} else {
			s->malformed++;
		}
	}
}

static void hub_rx(struct scp_k10a *s)
{
	u32 a = readl(s->m1_rx), b = readl(s->m2_rx);
	u32 c = readl(s->m3_rx), d = readl(s->m4_rx);

	s->seen1 |= a;
	s->seen2 |= b;
	s->seen3 |= c;
	s->seen4 |= d;
	if (a & READY_PIN) {
		s->ready_size = readl(s->m1 + 20 * 8);
		writel(READY_PIN, s->m1_rx);
	}
	if (c & READY_PIN1) {
		s->ready_size1 = readl(s->m3 + 15 * 8);
		writel(READY_PIN1, s->m3_rx);
	}
	s->ready = s->ready_size == SCP_TCM_BYTES || s->ready_size1 == SCP_TCM_BYTES;
	if (s->ready && (!s->spm_acked || a || b || c || d)) {
		writel(0x1, s->cfg + 0x94); /* MT6885 SCP_TO_SPM_REG bit 0 clear */
		s->spm_acked = true;
	}
	if (c & LOGGER_RX) {
		if (readl(s->m3 + 12 * 8) == LOGGER_INIT) {
			s->logger_init = true;
			s->logger_offset = readl(s->m3 + 12 * 8 + 4);
		}
		writel(LOGGER_RX, s->m3_rx);
	}
	if (b & MPOOL_IN)
		hub_pool(s, s->m2, s->m2_rx);
	if (d & MPOOL_IN)
		hub_pool(s, s->m4, s->m4_rx);
}

static void hub_service(struct scp_k10a *s, unsigned int ms)
{
	ktime_t end = ktime_add_ms(ktime_get(), ms);

	do {
		hub_rx(s);
		usleep_range(350, 650);
	} while (ktime_before(ktime_get(), end));
}

static bool stock_handoff(struct scp_k10a *s)
{
	static const u32 k10a[] = {
		0x9fa00000, 0x2000, 0x9fa02000, 0x14d800,
		0x9fc00000, 0x5a880, 0x9fcb5800, 0x38,
	};
	int i;

	if (!s->image_reserved || !s->share_reserved ||
	    readl(s->clk) != 0x100 || readl(s->clk + 4) ||
	    readl(s->clk + 0x80) || readl(s->clk + 0x84) ||
	    readl(s->clk + 0x2c) || readl(s->clk + 0x94) ||
	    readl(s->core[0] + CORE_RESET) != 0xff00 ||
	    readl(s->core[1] + CORE_RESET) != 0xff00 ||
	    readl(s->core[0] + CORE_STATUS) || readl(s->core[1] + CORE_STATUS) ||
	    readl(s->core[0] + CORE_REBOOT) || readl(s->core[0] + CORE_SIZE))
		return false;
	for (i = 0; i < ARRAY_SIZE(k10a); i++)
		if (readl(s->tcm + 4 + i * 4) != k10a[i])
			return false;
	return true;
}

/* MT6885 AP wake signalling. Never alter the shared clock mux or PMIC.
 * Only the two owner-specific request bits are used and each operation
 * is bounded. Drop the AP request on every exit from the diagnostic.
 */
static int hub_awake(struct scp_k10a *s, bool enable)
{
	u32 value, bit = enable ? BIT(0) : BIT(1);
	int ret, clear;

	ret = regmap_write(s->infra, 0xb14, 0xa0 | bit);
	if (ret)
		return ret;
	ret = regmap_read_poll_timeout(s->infra, 0xb14, value,
				       (value & 0xf0) == 0xa0 && !(value & bit), 15, 50000);
	clear = regmap_write(s->infra, 0xb18, 0xa0 | bit);
	if (!ret)
		s->awake = enable;
	return ret ?: clear;
}

static void prepare_logger(struct scp_k10a *s)
{
	/* Follow the shipping SCP shared-memory allocation. The first 24
	 * bytes describe the ring, followed by two 32-bit cursors.
	 */
	static const u32 control[] = { 0x504c5402, 24, 0, 24, 32, SZ_1M, 0, 0 };
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(control); ++i)
		writel(control[i], s->logger + 4 * i);
	wmb();
}

static int reply_logger(struct scp_k10a *s)
{
	static const u32 msg[6] = { LOGGER_INIT, LOGGER_ADDR, LOGGER_SIZE };
	u32 pending;
	int i;

	/* Do not write through any TCM pointer supplied in the notification. */
	if (!s->logger_init || !s->ready || s->logger_sent)
		return -EINVAL;
	if (readl_poll_timeout(s->m3_tx, pending, !(pending & LOGGER_TX), 100, 20000))
		return -EBUSY;
	for (i = 0; i < ARRAY_SIZE(msg); i++)
		writel_relaxed(msg[i], s->m3 + 3 * 8 + 4 * i);
	wmb();
	writel(LOGGER_TX, s->m3_tx);
	s->logger_sent = true;
	if (readl_poll_timeout(s->m3_tx, pending, !(pending & LOGGER_TX), 100, 50000))
		return -ETIMEDOUT;
	writel(1, s->logger + 8);
	return 0;
}

static int hub_cold_start(struct scp_k10a *s)
{
	ktime_t end;

	if (!stock_handoff(s))
		return -ENODEV;
	s->fifo = devm_ioremap_wc(s->dev, K10A_FIFO, SZ_1M);
	s->logger = devm_ioremap_wc(s->dev, LOGGER_ADDR, LOGGER_SIZE);
	if (!s->fifo || !s->logger)
		return -ENOMEM;
	prepare_logger(s);
	/* LK already staged the loader, both firmware images and their data.
	 * Follow reset_scp(SCP_ALL_ENABLE) from MT6893. No TCM rewrite, PMIC,
	 * clock rate or vendor firmware changes. Only release core zero.
	 */
	writel(SCP_SHARED, s->core[0] + CORE_RESV);
	writel(SCP_BYTES, s->core[0] + CORE_SIZE);
	if (readl(s->core[0] + CORE_RESV) != SCP_SHARED ||
	    readl(s->core[0] + CORE_SIZE) != SCP_BYTES)
		return -EIO;
	writel(1, s->core[0] + CORE_RESET);
	s->owned = true;
	end = ktime_add_ms(ktime_get(), 5500);
	do {
		hub_rx(s);
		if (s->ready && !s->awake) {
			s->lock_result = hub_awake(s, true);
			if (s->lock_result)
				return s->lock_result;
		}
		if (s->ready && s->logger_init && !s->logger_sent) {
			int ret = reply_logger(s);

			if (ret)
				return ret;
		}
		if (s->ready && s->initialized)
			return 0;
		usleep_range(800, 1400);
	} while (ktime_before(ktime_get(), end));
	return -ETIMEDOUT;
}

static int hub_query(struct scp_k10a *s, u8 sensor_id, u8 action)
{
	u8 req[48] = { sensor_id, action };
	int ret;

	if (action == 4)
		k10a_le32(req + 4, K10A_FIFO);
	else if (action == 5)
		k10a_le32(req + 4, 12); /* GET_SENSOR_INFO, accelerometer */
	else if (action == 8) {
		put_unaligned_le64(ktime_get_boottime_ns(), req + 16);
		put_unaligned_le64(arch_timer_read_counter(), req + 24);
	} else {
		return -EINVAL;
	}
	ret = hub_tx(s, 3, req, sizeof(req));
	if (!ret)
		hub_service(s, s->hf ? 30 : 90);
	return ret;
}

static int hub_request(struct scp_k10a *s, u8 action)
{
	return hub_query(s, 0, action);
}

static int hub_enable(struct scp_k10a *s, bool enabled)
{
	u8 cfg[K10A_PACKET_BYTES];
	int ret;

	k10a_nano_config(cfg, ++s->seq, 1, enabled, 100 * 1024);
	ret = hub_tx(s, 1, cfg, sizeof(cfg));
	if (!ret)
		hub_service(s, 65);
	return ret;
}

static int hub_configure(struct scp_k10a *s)
{
	void __iomem *f = s->fifo;
	int ret;

	/* The stock VOW reservation precedes SENS_MEM. Set up the 16-byte
	 * header once. Never clear a live producer's pointer on retries.
	 */
	writel(0, f);
	writel(0, f + 4);
	writel(K10A_FIFO_BYTES, f + 8);
	writel(0, f + 12);
	wmb();
	ret = hub_request(s, 4);
	if (ret || !s->configured)
		return ret ?: -ENOMSG;
	return 0;
}

static int hub_measure(struct scp_k10a *s)
{
	void __iomem *f = s->fifo;
	u32 rp, wp, size;
	u64 prev = 0;
	int ret = hub_configure(s);

	if (ret)
		return ret;
	ret = hub_request(s, 5);
	if (ret)
		return ret;
	ret = hub_request(s, 8);
	if (ret)
		return ret;
	ret = hub_enable(s, false);
	if (ret)
		return ret;
	ret = hub_enable(s, true);
	if (ret)
		return ret;
	hub_service(s, 1200);
	ret = hub_enable(s, false);
	if (ret)
		return ret;
	s->off_sent = 1;
	rp = readl(f);
	wp = readl(f + 4);
	size = readl(f + 8);
	if (!wp && s->wp)
		wp = s->wp;
	if (!k10a_fifo_valid(rp, wp, size)) {
		s->bad_fifo++;
		return -EPROTO;
	}
	rmb();
	while (rp != wp && s->seen < 512) {
		void __iomem *entry = f + K10A_HEADER_BYTES + rp;
		u32 header = readl(entry);
		u64 ts = readl(entry + 4) | ((u64)readl(entry + 8) << 32);
		int i;

		s->seen++;
		rp = k10a_next(rp);
		if ((header & 0xffff) || !ts)
			continue;
		if (prev && ts <= prev)
			s->backwards++;
		if (prev && ts > prev) {
			u32 us = min_t(u64, div_u64(ts - prev, 1000), U32_MAX);

			s->min_delta_us = min_not_zero(s->min_delta_us, us);
			s->max_delta_us = max(s->max_delta_us, us);
		}
		prev = ts;
		for (i = 0; i < 3; ++i)
			s->xyz[i] += (s32)readl(entry + 12 + 4 * i);
		s->samples++;
	}
	writel(rp, f);
	return s->samples >= 10 && !s->backwards && rp == wp ? 0 : -ENODATA;
}

static ssize_t measure_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct scp_k10a *s = dev_get_drvdata(dev);
	int ret;

	if (!capable(CAP_SYS_ADMIN) || !sysfs_streq(buf, "accelerometer"))
		return -EPERM;
	guard(mutex)(&s->lock);
	if (s->attempted)
		return -EALREADY;
	s->attempted = true;
	ret = hub_cold_start(s);
	if (!ret)
		ret = hub_measure(s);
	if (s->logger_sent) {
		s->logger_bytes = readl(s->logger + 28);
		writel(0, s->logger + 8);
	}
	if (s->awake) {
		s->unlock_result = hub_awake(s, false);
		if (s->unlock_result && !ret)
			ret = s->unlock_result;
	}
	s->last_result = ret;
	return ret ? ret : (ssize_t)count;
}
static DEVICE_ATTR_WO(measure);

static ssize_t result_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct scp_k10a *s = dev_get_drvdata(dev);
	int n, i;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	guard(mutex)(&s->lock);
	n = sysfs_emit(buf, "attempted=%u owned=%u result=%d ready=%u ready_size=%x init=%u config=%u info=%u\n",
		       s->attempted, s->owned, s->last_result, s->ready, s->ready_size,
		       s->initialized, s->configured, s->accel_info);
	n += sysfs_emit_at(buf, n, "mbox3=%x mbox4=%x ready1_size=%x\n",
			   s->seen3, s->seen4, s->ready_size1);
	n += sysfs_emit_at(buf, n, "spm=%u lock=%d unlock=%d held=%u logger=%u reply=%u position=%u\n",
			   s->spm_acked, s->lock_result, s->unlock_result, s->awake,
			   s->logger_init, s->logger_sent, s->logger_bytes);
	n += sysfs_emit_at(buf, n, "mbox1=%x mbox2=%x ids=%x actions=%x rx=%u tx=%u notify=%u ack=%u crc_ok=%u invalid=%u busy=%u\n",
			   s->seen1, s->seen2, s->id_mask, s->action_mask, s->packets,
			   s->tx, s->notify, s->ack, s->messages, s->malformed, s->busy);
	n += sysfs_emit_at(buf, n, "seen=%u accel=%u bad_fifo=%u backwards=%u min_us=%u max_us=%u stop_tx=%u\n",
			   s->seen, s->samples, s->bad_fifo, s->backwards, s->min_delta_us,
			   s->max_delta_us, s->off_sent);
	if (s->samples)
		for (i = 0; i < 3; i++)
			n += sysfs_emit_at(buf, n, "mean_%c=%lld\n", 'x' + i,
					   div_s64(s->xyz[i], s->samples));
	return n;
}
static DEVICE_ATTR_ADMIN_RO(result);

#ifdef CHOPIN_HF
#include "chopin-hf.inc"
#endif

/* The atomic callback may only consume/copy the transient frame. All
 * exported I/O is process-context only, serialized with the HF owner.
 */
int chopin_scp_audio_register(struct notifier_block *nb)
{
	return atomic_notifier_chain_register(&elliptic_chain, nb);
}
EXPORT_SYMBOL_GPL(chopin_scp_audio_register);

int chopin_scp_audio_unregister(struct notifier_block *nb)
{
	return atomic_notifier_chain_unregister(&elliptic_chain, nb);
}
EXPORT_SYMBOL_GPL(chopin_scp_audio_unregister);

int chopin_scp_elliptic_fusion_enable(bool enable);
int chopin_scp_elliptic_fusion_enable(bool enable)
{
#ifdef CHOPIN_HF
	struct scp_k10a *s;
	int pos, ret = 0;

	guard(mutex)(&audio_bind_lock);
	s = audio_scp;
	if (!s || !s->hf)
		return -ENODEV;
	guard(mutex)(&s->lock);
	if (s->hf->stopped || !s->hf->started)
		return -EAGAIN;
	pos = hf_index(89);
	if (pos < 0 || !(s->hf->present & BIT(pos)))
		return -ENODEV;
	if (enable) {
		s->hf->elliptic_refs++;
		ret = hf_apply(s, pos);
		if (ret)
			s->hf->elliptic_refs--;
	} else if (s->hf->elliptic_refs) {
		s->hf->elliptic_refs--;
		ret = hf_apply(s, pos);
		if (ret)
			s->hf->elliptic_refs++;
	}
	return ret;
#else
	return -ENODEV;
#endif
}
EXPORT_SYMBOL_GPL(chopin_scp_elliptic_fusion_enable);

int chopin_scp_audio_region(bool debug, phys_addr_t *base, size_t *size)
{
	guard(mutex)(&audio_bind_lock);
	if (!audio_scp || !audio_scp->share_reserved)
		return -ENODEV;
	if (!base || !size)
		return -EINVAL;
	*base = debug ? ELLIPTIC_BASE : ULTRA_BASE;
	*size = debug ? ELLIPTIC_SIZE : ULTRA_SIZE;
	return 0;
}
EXPORT_SYMBOL_GPL(chopin_scp_audio_region);

static bool audio_core_ready(struct scp_k10a *s)
{
#ifdef CHOPIN_HF
	if (s->hf && (!s->hf->started || s->hf->stopped))
		return false;
#endif
	return s->owned && s->ready_size == SCP_TCM_BYTES && s->configured &&
		!s->last_result && s->share_reserved;
}

int chopin_scp_audio_send(unsigned int id, const void *data, size_t len)
{
	struct scp_k10a *s;
	u32 pending;
	int ret, i, unlock;

	if (!data || !((id == 26 && len == 36) ||
		       (id == IPI_ELLIPTIC && len == ELLIPTIC_BYTES)))
		return -EINVAL;
	guard(mutex)(&audio_bind_lock);
	s = audio_scp;
	if (!s)
		return -ENODEV;
	guard(mutex)(&s->lock);
	if (!audio_core_ready(s))
		return -EAGAIN;
	ret = hub_awake(s, true);
	if (ret)
		return ret;
	if (id == IPI_ELLIPTIC) {
		ret = hub_tx(s, id, data, len);
	} else if (!s->m1_tx) {
		ret = -ENODEV;
	} else if (readl_poll_timeout(s->m1_tx, pending, !(pending & ULTRA_TX),
				      100, 20000)) {
		ret = -EBUSY;
	} else {
		for (i = 0; i < 9; ++i)
			writel_relaxed(get_unaligned_le32(data + 4 * i),
				       s->m1 + 4 * 8 + 4 * i);
		wmb();
		writel(ULTRA_TX, s->m1_tx);
	}
	if (!ret)
		ret = readl_poll_timeout(id == 26 ? s->m1_tx : s->m2_tx, pending,
					 !(pending & (id == 26 ? ULTRA_TX : MPOOL_OUT)),
					 50, 20000);
	unlock = hub_awake(s, false);
	return ret ?: unlock;
}
EXPORT_SYMBOL_GPL(chopin_scp_audio_send);

/* Only acknowledge the pin whose payload was copied. HF keeps sole
 * ownership of its level IRQs and all of its FIFO and batching state.
 */
int chopin_scp_audio_receive(unsigned int id, u32 *words, size_t count)
{
	struct scp_k10a *s;
	u32 mask = id == 27 ? ULTRA_ACK : ULTRA_RX;
	int i;

	if (!words || !((id == 27 && count == 2) || (id == 28 && count == 5)))
		return -EINVAL;
	guard(mutex)(&audio_bind_lock);
	s = audio_scp;
	if (!s)
		return -ENODEV;
	guard(mutex)(&s->lock);
	if (!audio_core_ready(s) || !(readl(s->m1_rx) & mask))
		return -EAGAIN;
	for (i = 0; i < count; ++i)
		words[i] = readl(s->m1 + __ffs(mask) * 8 + 4 * i);
	writel(mask, s->m1_rx);
	writel(0x1, s->cfg + 0x94); /* MT6885 SCP_TO_SPM_REG bit 0 clear */
	return 0;
}
EXPORT_SYMBOL_GPL(chopin_scp_audio_receive);

static void audio_unbind(void *data)
{
	guard(mutex)(&audio_bind_lock);
	if (audio_scp == data)
		audio_scp = NULL;
}

static int audio_bind(struct scp_k10a *s)
{
	struct device_node *node __free(device_node) =
		of_parse_phandle(s->dev->of_node, "xiaomi,lk-scp", 0);
	struct resource res;
	int index, ret;

	/* Reuse the verified LK resource list without extending the HF DT ABI. */
	if (!node || !s->share_reserved)
		return 0;
	index = of_property_match_string(node, "reg-names", "mbox1_set");
	if (index >= 0 && !of_address_to_resource(node, index, &res) &&
	    res.start == 0x107fc100 && resource_size(&res) == 4) {
		s->m1_tx = devm_ioremap_resource(s->dev, &res);
		if (IS_ERR(s->m1_tx))
			s->m1_tx = NULL;
	}
	ret = devm_add_action_or_reset(s->dev, audio_unbind, s);
	if (ret)
		return ret;
	guard(mutex)(&audio_bind_lock);
	audio_scp = s;
	return 0;
}

static struct attribute *scp_k10a_attrs[] = {
	&dev_attr_handoff.attr, &dev_attr_measure.attr, &dev_attr_result.attr, NULL,
};
static const struct attribute_group scp_k10a_group = { .attrs = scp_k10a_attrs };

static void scp_disable_wakeup(void *data)
{
	device_init_wakeup(data, false);
}

static int scp_k10a_probe(struct platform_device *pdev)
{
	struct scp_k10a *s;
	struct device *dev = &pdev->dev;
	int ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	mutex_init(&s->lock);
	s->image_reserved = scp_reserved("mediatek,SCP-reserved", SCP_DRAM);
	s->share_reserved = scp_reserved("mediatek,reserve-memory-scp_share", SCP_SHARED);
	s->clk = scp_window(pdev, "scp_clkreg", 0x10721000, SZ_4K);
	if (IS_ERR(s->clk))
		return dev_err_probe(dev, PTR_ERR(s->clk), "SCP clocks\n");
	s->core[0] = scp_window(pdev, "scp_cfgreg_core0", 0x10730000, SZ_4K);
	if (IS_ERR(s->core[0]))
		return dev_err_probe(dev, PTR_ERR(s->core[0]), "SCP core0\n");
	s->core[1] = scp_window(pdev, "scp_cfgreg_core1", 0x10740000, SZ_4K);
	if (IS_ERR(s->core[1]))
		return dev_err_probe(dev, PTR_ERR(s->core[1]), "SCP core1\n");
	s->tcm = scp_window(pdev, "scp_sram_base", 0x10500000, SCP_TCM_BYTES);
	if (IS_ERR(s->tcm))
		return dev_err_probe(dev, PTR_ERR(s->tcm), "SCP TCM\n");
	s->m1 = scp_window(pdev, "mbox1_base", 0x107fc000, 256);
	s->m1_rx = scp_window(pdev, "mbox1_clr", 0x107fc10c, 4);
	s->m2 = scp_window(pdev, "mbox2_base", 0x107fd000, 256);
	s->m2_tx = scp_window(pdev, "mbox2_set", 0x107fd100, 4);
	s->m2_rx = scp_window(pdev, "mbox2_clr", 0x107fd10c, 4);
	s->m3 = scp_window(pdev, "mbox3_base", 0x107fe000, 256);
	s->m3_rx = scp_window(pdev, "mbox3_clr", 0x107fe10c, 4);
	s->m4 = scp_window(pdev, "mbox4_base", 0x107ff000, 256);
	s->m4_rx = scp_window(pdev, "mbox4_clr", 0x107ff10c, 4);
	s->cfg = scp_window(pdev, "scp_cfgreg", 0x10724000, SZ_4K);
	s->m3_tx = scp_window(pdev, "mbox3_set", 0x107fe100, 4);
	s->infra = syscon_regmap_lookup_by_phandle(dev->of_node, "xiaomi,infra");
	if (IS_ERR(s->infra))
		return dev_err_probe(dev, PTR_ERR(s->infra), "SCP wake regmap\n");
	if (IS_ERR(s->m1) || IS_ERR(s->m1_rx) || IS_ERR(s->m2) ||
	    IS_ERR(s->m2_tx) || IS_ERR(s->m2_rx) || IS_ERR(s->m3) ||
	    IS_ERR(s->m3_rx) || IS_ERR(s->m4) || IS_ERR(s->m4_rx) ||
	    IS_ERR(s->cfg) || IS_ERR(s->m3_tx))
		return dev_err_probe(dev, -ENODEV, "SCP mailbox mapping\n");
	platform_set_drvdata(pdev, s);
	device_init_wakeup(dev, true);
	ret = devm_add_action_or_reset(dev, scp_disable_wakeup, dev);
	if (ret)
		return ret;
#ifdef CHOPIN_HF
	if (of_property_read_bool(dev->of_node, "xiaomi,android-sensors"))
		ret = hf_bind(pdev, s);
	else
#endif
		ret = devm_device_add_group(dev, &scp_k10a_group);
	if (ret)
		return ret;
	/* Publish only after HF is fully bound. Unpublish before its teardown. */
	if (audio_bind(s))
		dev_warn(dev, "SCP audio bridge unavailable\n");
	return 0;
}

static const struct of_device_id scp_k10a_of[] = {
	{ .compatible = "xiaomi,chopin-scp" },
	{}
};
MODULE_DEVICE_TABLE(of, scp_k10a_of);

static int scp_k10a_suspend_noirq(struct device *dev)
{
	struct scp_k10a *s = dev_get_drvdata(dev);

	if (s && s->cfg) {
		/* Abort suspend if SCP posted an unconsumed mailbox wake payload */
		if ((s->m1_rx && readl(s->m1_rx)) || (s->m2_rx && readl(s->m2_rx)) ||
		    (s->m3_rx && readl(s->m3_rx)) || (s->m4_rx && readl(s->m4_rx)))
			return -EBUSY;
		writel(0x1, s->cfg + 0x94); /* Match stock MT6885 scp_clr_spm_reg bit 0 */
	}
	return 0;
}

static const struct dev_pm_ops scp_k10a_pm_ops = {
	NOIRQ_SYSTEM_SLEEP_PM_OPS(scp_k10a_suspend_noirq, NULL)
};

static struct platform_driver scp_k10a_driver = {
	.probe = scp_k10a_probe,
	.driver = {
		.name = "chopin-scp",
		.of_match_table = scp_k10a_of,
		.pm = pm_sleep_ptr(&scp_k10a_pm_ops),
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(scp_k10a_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("K10A SCP cold handoff and bounded accelerometer check");
