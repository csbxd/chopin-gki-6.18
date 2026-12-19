/* SPDX-License-Identifier: GPL-2.0-only */
/* Only load the paired private vendor firmware. Neither the firmware
 * nor its contents are published with this driver.
 */
#ifndef CHOPIN_CAM_CCU_H
#define CHOPIN_CAM_CCU_H
#include <crypto/sha2.h>
#include <linux/firmware.h>
#include <linux/unaligned.h>

#define K10A_CCU_FW "chopin-lib3a.ccu"
MODULE_FIRMWARE(K10A_CCU_FW);

struct ccu_segment {
	u32 offset, address, bytes, memory;
};
static const struct ccu_segment ccu_sections[] = {
	{0x0000b4, 0x00000000, 0x00290, 0x00290},
	{0x000344, 0x10100000, 0x136c4, 0x136c4},
	{0x013a08, 0x10200000, 0x8ea40, 0x8ea40},
	{0x0a2448, 0x80000000, 0x0d0d4, 0x0d0d8},
};

struct cam_control {
	struct receiver *r;
	struct control_core *core;
	const struct firmware *fw;
	struct platform_device *client[2];
	u32 stage, attached, refs, ports, checks, maps, bytes;
	int load_error, last;
	bool verified;
};

static int ccu_verify_blob(const struct firmware *fw)
{
	static const u8 expected[] = {
		0xf4, 0x8b, 0x4c, 0x3b, 0x5f, 0x53, 0x8f, 0x81,
		0x40, 0x29, 0x12, 0x4f, 0x63, 0xd5, 0xe8, 0x79,
		0x62, 0x8d, 0x78, 0x28, 0xe9, 0x60, 0xc6, 0xe9,
		0xca, 0xe0, 0xca, 0x17, 0x94, 0x80, 0xa0, 0x8e,
	};
	const u8 *p = fw->data;
	u8 hash[SHA256_DIGEST_SIZE];
	int i;

	if (fw->size != 2654760 || memcmp(p, "\177ELF\1\1\1", 7) ||
	    get_unaligned_le16(p + 16) != 2 || get_unaligned_le16(p + 18) != 195 ||
	    get_unaligned_le32(p + 24) != 0xc4 || get_unaligned_le32(p + 28) != 52 ||
	    get_unaligned_le16(p + 42) != 32 || get_unaligned_le16(p + 44) != 4)
		return -ENOEXEC;
	for (i = 0; i < ARRAY_SIZE(ccu_sections); ++i) {
		const struct ccu_segment *s = &ccu_sections[i];
		const u8 *ph = p + 52 + 32 * i;

		if (get_unaligned_le32(ph) != 1 || get_unaligned_le32(ph + 4) != s->offset ||
		    get_unaligned_le32(ph + 8) != s->address ||
		    get_unaligned_le32(ph + 12) != s->address ||
		    get_unaligned_le32(ph + 16) != s->bytes ||
		    get_unaligned_le32(ph + 20) != s->memory ||
		    s->bytes > s->memory || s->offset > fw->size - s->bytes)
			return -ENOEXEC;
	}
	sha256(fw->data, fw->size, hash);
	return memcmp(hash, expected, sizeof(hash)) ? -EBADMSG : 0;
}

static void ccu_free_fw(void *data)
{
	struct cam_control *c = data;

	release_firmware(c->fw);
	c->fw = NULL;
}

static int ccu_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct cam_control *c;
	int rc;

	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	r->ccu = c;
	c->r = r;
	rc = request_firmware_direct(&c->fw, K10A_CCU_FW, dev);
	if (!rc) {
		rc = ccu_verify_blob(c->fw);
		if (rc)
			ccu_free_fw(c);
	}
	c->load_error = rc;
	if (rc)
		return 0;
	c->bytes = c->fw->size;
	return devm_add_action_or_reset(dev, ccu_free_fw, c);
}

static u64 ccu_dma_base(int i)
{
	return i ? CCU_CTRL_START : CCU_DDR_START;
}

static int ccu_bind(struct cam_control *c, int i)
{
	struct device *parent = c->r->cam->dev;
	struct platform_device *pdev;
	struct device_node *node;
	int rc;

	c->stage = 10 + i * 10;
	if (!c->client[i]) {
		node = of_get_child_by_name(parent->of_node, i ? "ccu-ctrl-dma" : "ccu-ddr-dma");
		if (!node)
			return -ENODEV;
		pdev = of_platform_device_create(node, NULL, parent);
		of_node_put(node);
		if (!pdev)
			return -ENODEV;
		rc = devm_add_action_or_reset(parent, raw_drop_endpoint, pdev);
		if (rc)
			return rc;
		c->client[i] = pdev;
	}
	c->stage++;
	pdev = c->client[i];
	if (platform_get_drvdata(pdev) != c->r->mdp)
		return -ENXIO;
	if (!camera_domain(&pdev->dev, ccu_dma_base(i)))
		return -ERANGE;
	c->attached |= BIT(i);
	return 0;
}

static int ccu_detach(struct cam_control *c)
{
	int i, rc = 0;

	c->r->mdp->controller_clients = NULL;
	for (i = 1; i >= 0; --i) {
		if (c->refs & BIT(i)) {
			int ret = pm_runtime_put_sync_suspend(&c->client[i]->dev);

			c->refs &= ~BIT(i);
			if (ret < 0)
				rc = ret;
		}
	}
	if (rc)
		c->r->cam->fault = true;
	return rc;
}

/* Region 4 is LARB13 ports 9/10. Region 5 is LARB14 ports 4/5.
 * The ACK binds each independently, with the same shared leaf mappings
 * as the RAW domain but strictly separate IOVA allocators.
 */
static int ccu_attach(struct cam_control *c, bool probe)
{
	struct receiver *r = c->r;
	struct cam_mdp *m = r->mdp;
	int i, j, rc;

	if (c->attached != 3 || c->refs || (!c->verified && !probe) ||
	    r->raw->endpoints != 15 || raw_display_check(r->raw, true))
		return -EHOSTDOWN;
	c->ports = 0;
	for (i = 0; i < 2; i++) {
		void __iomem *reg = i ? r->raw->larb[3] : m->larb;
		struct device *dev = &c->client[i]->dev;
		int port = i ? 4 : 9;

		c->stage = 30 + i * 10;
		rc = pm_runtime_resume_and_get(dev);
		if (rc < 0)
			goto unwind;
		c->refs |= BIT(i);
		c->stage++;
		for (j = 0; j < 2; ++j) {
			if ((readl(reg + 0x380 + 4 * (port + j)) & 0xff01) != 0xaa01) {
				rc = -ENXIO;
				goto unwind;
			}
			c->ports++;
		}
		if (probe) {
			c->stage++;
			rc = camera_test_for(m, dev, ccu_dma_base(i));
			if (rc)
				goto unwind;
			c->checks++;
		}
	}
	if (raw_display_check(r->raw, true)) {
		rc = -EIO;
		goto unwind;
	}
	c->stage = 50;
	if (!probe)
		m->controller_clients = c->client;
	return 0;
unwind:
	return ccu_detach(c) ?: rc;
}

static int ccu_memory_trial(struct receiver *r)
{
	struct cam_control *c = r->ccu;
	int i, rc;

	if (!c || c->verified || r->armed || r->held || r->cam->fault ||
	    !r->raw->routes_ok || READ_ONCE(r->heap->map_count) ||
	    (!r->heap->online && atomic_read(&r->heap->clients)))
		return -EBUSY;
	/* Port masks take effect on LARB resume. Finish a separate
	 * attachment pass before the first mapping can be tested.
	 */
	rc = raw_session_start(r->raw, false);
	if (rc)
		return rc;
	for (i = 0; !rc && i < 2; i++)
		rc = ccu_bind(c, i);
	rc = raw_session_stop(r->raw) ?: rc;
	if (!rc)
		rc = raw_session_start(r->raw, false);
	if (!rc) {
		rc = ccu_attach(c, true);
		if (!rc)
			rc = ccu_detach(c);
		if (!r->cam->fault)
			rc = raw_session_stop(r->raw) ?: rc;
	}
	c->last = rc;
	if (!rc) {
		c->verified = true;
		c->stage = 0;
	}
	return rc;
}

static int ccu_stats(struct receiver *r, char *buf, int n)
{
	struct cam_control *c = r->ccu;

	if (!c)
		return 0;
	return sysfs_emit_at(buf, n, "ccu_memory=%u stage=%u last=%d firmware=%d bytes=%u attached=%u refs=%u ports=%u checks=%u maps=%u\n",
			     c->verified, c->stage, c->last, c->load_error, c->bytes,
			     c->attached, c->refs, c->ports, c->checks, c->maps);
}
#endif
