// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/mailbox_controller.h>
#include "mtk-cmdq-414.h"
#include "chopin-mdp-gce.h"

static void mdp_gce_enable(struct cmdq_client *cl)
{
	cmdq_mbox_enable(cl->chan);
}

static void mdp_gce_disable(struct cmdq_client *cl)
{
	cmdq_mbox_disable(cl->chan);
}

static int mdp_gce_write(struct cmdq_pkt *pkt, u32 addr, u32 value, u32 mask)
{
	return cmdq_pkt_write(pkt, NULL, addr, value, mask);
}

static int mdp_gce_poll(struct cmdq_pkt *pkt, u32 addr, u32 value, u32 mask)
{
	/* GCE-M is dedicated to this ordered queue. No display GPR is shared. */
	return cmdq_pkt_poll(pkt, NULL, value & mask, addr, mask, CMDQ_GPR_P4);
}

const struct chopin_mdp_gce_ops chopin_mdp_gce = {
	.create = cmdq_mbox_create,
	.destroy = cmdq_mbox_destroy,
	.enable = mdp_gce_enable,
	.disable = mdp_gce_disable,
	.alloc = cmdq_pkt_create,
	.free = cmdq_pkt_destroy,
	.write = mdp_gce_write,
	.poll = mdp_gce_poll,
	.wait = cmdq_pkt_wfe,
	.wait_no_clear = cmdq_pkt_wait_no_clear,
	.clear = cmdq_pkt_clear_event,
	.flush = cmdq_pkt_flush,
};
EXPORT_SYMBOL_GPL(chopin_mdp_gce);
