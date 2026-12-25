#pragma once
#include "chopin_modem_compat.h"
enum devapc_type { DEVAPC_TYPE_INFRA = 0 };
struct devapc_vio_callbacks {
	struct list_head list;
	int id;
	void (*debug_dump)(void);
};
struct devapc_power_callbacks {
	struct list_head list;
	enum devapc_type type;
	bool (*query_power)(void);
};
#define INFRA_SUBSYS_MD 0
