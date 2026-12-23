/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CHOPIN_MDP_GCE_H
#define CHOPIN_MDP_GCE_H

/* Internal adapter to the paired MT6893 mailbox implementation. The
 * upstream 6.18 CMDQ types are not ABI compatible with the vendor ones.
 */
struct cmdq_client;
struct cmdq_pkt;
struct chopin_mdp_gce_ops {
	struct cmdq_client *(*create)(struct device *dev, int index);
	void (*destroy)(struct cmdq_client *cl);
	void (*enable)(struct cmdq_client *cl);
	void (*disable)(struct cmdq_client *cl);
	struct cmdq_pkt *(*alloc)(struct cmdq_client *cl);
	void (*free)(struct cmdq_pkt *pkt);
	int (*write)(struct cmdq_pkt *pkt, u32 addr, u32 value, u32 mask);
	int (*poll)(struct cmdq_pkt *pkt, u32 addr, u32 value, u32 mask);
	int (*wait)(struct cmdq_pkt *pkt, u16 event);
	int (*wait_no_clear)(struct cmdq_pkt *pkt, u16 event);
	int (*clear)(struct cmdq_pkt *pkt, u16 event);
	int (*flush)(struct cmdq_pkt *pkt);
};

extern const struct chopin_mdp_gce_ops chopin_mdp_gce;
#endif
