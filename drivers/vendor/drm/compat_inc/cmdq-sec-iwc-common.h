#ifndef _CHOPIN_CMDQ_SEC_IWC_H_
#define _CHOPIN_CMDQ_SEC_IWC_H_
enum cmdq_iwc_addr_metadata_type {
	CMDQ_IWC_H_2_PA = 0,
	CMDQ_IWC_H_2_MVA = 1,
	CMDQ_IWC_NMVA_2_MVA = 2,
	CMDQ_IWC_PH_2_MVA = 3,
};
enum cmdq_sec_meta_type {
	CMDQ_METAEX_NONE = 0,
	CMDQ_METAEX_FD = 1,
	CMDQ_METAEX_TZMP = 2,
};
#endif
