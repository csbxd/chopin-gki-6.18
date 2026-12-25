#pragma once
#include "chopin_modem_compat.h"
struct pg_callbacks {
	struct list_head list;
	void (*before_off)(enum subsys_id sys);
	void (*after_on)(enum subsys_id sys);
	void (*debug_dump)(enum subsys_id sys);
};
#define STA_POWER_DOWN 0
#define STA_POWER_ON 1
