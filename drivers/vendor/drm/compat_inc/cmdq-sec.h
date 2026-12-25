#ifndef _CHOPIN_CMDQ_SEC_H_
#define _CHOPIN_CMDQ_SEC_H_
#include "cmdq-sec-iwc-common.h"
#include "mtk-cmdq-mailbox-414.h"
#include "mtk-cmdq-414.h"
enum CMDQ_SCENARIO_ENUM {
	CMDQ_SCENARIO_PRIMARY_DISP = 1,
	CMDQ_SCENARIO_SUB_DISP = 4,
	CMDQ_SCENARIO_DISP_ESD_CHECK = 10,
	CMDQ_SCENARIO_DISP_PRIMARY_DISABLE_SECURE_PATH = 18,
};
static inline int cmdq_sec_pkt_set_data(struct cmdq_pkt *pkt, const u64 dapc_engine,
	const u64 port_sec, const enum CMDQ_SCENARIO_ENUM scenario, const enum cmdq_sec_meta_type meta_type) { return 0; }
static inline int cmdq_sec_pkt_set_mtee(struct cmdq_pkt *pkt, const bool enable) { return 0; }
static inline int cmdq_sec_pkt_write_reg(struct cmdq_pkt *pkt, u32 addr, u64 base,
	enum cmdq_iwc_addr_metadata_type type, u32 offset, u32 size, u32 port) { return 0; }
#endif
