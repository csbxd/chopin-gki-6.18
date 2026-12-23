// SPDX-License-Identifier: GPL-2.0-only
/* Host fixture for chopin-charging.py. No hardware I/O. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define min3(a, b, c) min(min(a, b), c)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))

struct contract {
	int max_ma;
};
struct power_supply {
	int cycles;
};
static struct power_supply bms = {.cycles = 1109};
union power_supply_propval {
	int intval;
};
#define POWER_SUPPLY_PROP_CYCLE_COUNT 0
static struct power_supply *power_supply_get_by_name(const char *name) { return &bms; }
static void power_supply_put(struct power_supply *psy) {}
static int power_supply_get_property(struct power_supply *psy, int prop,
				     union power_supply_propval *v)
{
	assert(prop == POWER_SUPPLY_PROP_CYCLE_COUNT);
	v->intval = psy->cycles;
	return v->intval < 0 ? -EIO : 0;
}
struct thermal_cooling_device;
static int chopin_chg_limit, updates, charge_policy = 1;
static int chopin_battery_charge_limit(void) { return chopin_chg_limit; }
#define mod_delayed_work(q, w, delay) (++updates)
#define guard(x) (void)
static int suspend_lock;
static int atomic_xchg(int *p, int v)
{
	int old = *p;
	*p = v;
	return old;
}

#include "charging-functions.h"

static void cooling(void)
{
	struct k10a_torch t = {0};
	unsigned long state = 0;
	int input = 3000, cv;
	// /charger/qcom,thermal-mitigation-pd-base on K10A, mA.
	static const int pd_ma[] = {12400, 11000, 10000, 8000, 7000, 6000, 5500, 5000, 4200,
				    3000,  2500,  1500,	 1000, 800,  500,  100,	 0};
	assert(!charge_get_max_state(NULL, &state) && state == 16);
	for (unsigned int i = 0; i < ARRAY_SIZE(pd_ma); i++) {
		assert(!charge_set_cur_state(NULL, i));
		assert(!charge_get_cur_state(NULL, &state) && state == i);
		assert(chopin_charge_budget(&t, 3900, 300, state, true, false, &input, &cv) ==
		       pd_ma[i]);
		assert(input == 3000);
	}
	assert(charge_set_cur_state(NULL, 17) == -EINVAL && updates == 16);
	assert(!charge_set_cur_state(NULL, 16) && updates == 16);
	charge_policy = 0;
	assert(!charge_set_cur_state(NULL, 9) && updates == 16);
	assert(chopin_charge_budget(&t, 3900, 300, 9, false, true, &input, &cv) == 12400 &&
	       input == 1100);
	input = 3000;
	assert(chopin_charge_budget(&t, 3900, 300, 15, false, false, &input, &cv) == 12400 &&
	       input == 1000);
}

static void policy(void)
{
	struct k10a_torch t = {0};
	int cv;
	assert(pps_eligible(&t, 4000, 79, 479, 0, 12400));
	assert(!pps_eligible(&t, 4000, 79, 480, 0, 12400));
	assert(!pps_eligible(&t, 4000, 79, 461, 0, 12400));
	assert(pps_eligible(&t, 4000, 79, 460, 0, 12400));
	assert(!pps_eligible(&t, 4000, 79, 50, 0, 12400));
	assert(!pps_eligible(&t, 4000, 79, 69, 0, 12400));
	assert(pps_eligible(&t, 4000, 79, 70, 0, 12400));
	assert(!pps_eligible(&t, 4000, 95, 300, 0, 12400));
	assert(pps_eligible(&t, 4420, 94, 300, 10, 2500));
	assert(!pps_eligible(&t, 4421, 94, 300, 10, 2500));
	assert(!pps_eligible(&t, 3900, 79, 300, 14, 2500));
	assert(!pps_eligible(&t, 3900, 79, 300, 0, 1999));
	assert(chopin_jeita(&t, 4000, 600, &cv) == 0);
	assert(chopin_jeita(&t, 4000, 580, &cv) == 0);
	assert(chopin_jeita(&t, 4000, 570, &cv) == 2500 && cv == 4100);
	assert(chopin_jeita(&t, 4000, 470, &cv) == 2500);
	assert(chopin_jeita(&t, 4000, 460, &cv) == 12400 && cv == 4450);
	assert(chopin_jeita(&t, 4000, 140, &cv) == 5958);
	assert(chopin_jeita(&t, 4000, 170, &cv) == 5958);
	assert(chopin_jeita(&t, 4000, 180, &cv) == 12400);
	assert(chopin_step_current(&t, 4150, 200, 12400) == 12400);
	assert(chopin_step_current(&t, 4150, 201, 12400) == 12200);
	for (int i = 0; i < 40; i++)
		chopin_step_current(&t, 4150, 201, 12400);
	assert(t.taper_ma == 8937 && chopin_step_current(&t, 3999, 201, 12400) == 12400);
}

static void pumps(void)
{
	struct k10a_torch t = {0};
	struct contract mi = {.max_ma = 6100};
	assert(pps_current_limit(&mi, VERIFIED_FCC_MA) == 6100);
	assert(pps_current_limit(&mi, UNVERIFIED_FCC_MA) == 2400);
	assert(pps_current_limit(&mi, SINGLE_PUMP_FCC_MA) == 3000);
	for (int a = 0; a <= 7000; a += 5)
		for (int f = 0; f <= 12500; f += 25) {
			struct contract c = {.max_ma = a};
			int ma = pps_current_limit(&c, f);
			assert(ma <= 6200 && ma <= a && 2 * ma <= f && ma % 50 == 0);
		}
	assert(pps_dual_allowed(&t, 79, 8));
	assert(!pps_dual_allowed(&t, 80, 8));
	assert(!pps_dual_allowed(&t, 79, 9));
	t.dual = true;
	for (int i = 0; i < 39; i++)
		assert(!pps_change_pumps(&t, 4000, 2500, 1200, 2500));
	assert(pps_change_pumps(&t, 4000, 2500, 1200, 2500));
	t.dual = false;
	assert(!pps_change_pumps(&t, 4000, 2700, 2700, 2500));
	assert(pps_change_pumps(&t, 4000, 2701, 2701, 2500));
	t.dual = true;
	assert(pps_change_pumps(&t, 4391, 3100, 449, 2500));
}

int main(void)
{
	cooling();
	policy();
	pumps();
	puts("PASS K10A battery cooling, JEITA, aging, PPS current and pump transitions");
}
