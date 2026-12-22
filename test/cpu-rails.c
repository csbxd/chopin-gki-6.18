// SPDX-License-Identifier: GPL-2.0-only
/* Run the exact selector planner against every possible intermediate pair. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../chopin/chopin-cpu-rails.h"

#ifdef TEST_A78
static void test_a78(void);
#endif

int main(void)
{
	int valid = 0, rejected = 0, longest = 0;

	for (int cpu = 86; cpu <= 146; cpu++) {
		for (int sram = 116; sram <= 184; sram++) {
			for (int target = 86; target <= 144; target++) {
				struct chopin_rails r = { cpu, sram };
				int n = 0;

				if (cpu < 88 || cpu > 142 || target < 88 || target > 142 ||
				    sram < 120 || sram < cpu + 16 || sram > cpu + 40) {
					assert(next_rail(&r, target) < 0);
					assert(cpu == r.cpu && sram == r.sram);
					rejected++;
					continue;
				}
				for (;;) {
					struct chopin_rails old = r;
					int rc = next_rail(&r, target);

					assert(rc >= 0);
					if (!rc)
						break;
					assert(++n <= RAIL_STEPS);
					assert((r.sram != old.sram) != (r.cpu != old.cpu));
					assert(abs(r.cpu - old.cpu) <= 8 && abs(r.sram - old.sram) <= 8);
					assert(r.cpu >= 88 && r.cpu <= 142 && r.sram >= 120);
					assert(r.sram <= 158 || r.sram <= old.sram);
					assert(r.sram - r.cpu >= 16 && r.sram - r.cpu <= 40);
					assert(abs(r.cpu - target) <= abs(old.cpu - target));
				}
				assert(r.cpu == target && r.sram == (target < 104 ? 120 : target + 16));
				if (longest < n)
					longest = n;
				valid++;
			}
		}
	}
	printf("valid=%d rejected=%d longest=%d\n", valid, rejected, longest);
#ifdef TEST_A78
	test_a78();
#endif
	return 0;
}

#ifdef TEST_A78
/* Also exercise the driver's actual A78 retune and idle sampling code.
 * From guests, pipe the following source ranges to the compiler.
 *
 * sed -n '
 * /^#define PLL_PCW/,/^};/p
 * /^static const struct cluster_clock cluster/,/^};/p
 * /^static u32 pll_rate_khz/,/^}/p
 * /^#define OPP(/p
 * /^static struct cpufreq_frequency_table \(boot\|big\|prime\)_table/,/^};/p
 * /^static u32 domain_rate/,/^}/p
 * /^static bool a78_park/,/^static int retune_a78/ p
 * /^static int retune_a78/,/^}/ { /^static int retune_a78/!p; }
 * /^#define A78_IDLE_MS/p
 * /^static bool a78_idle(/,/^}/p
 * ' chopin/chopin-cpu.c | cc -DTEST_A78 -o rails test/cpu-rails.c
 */
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#define __iomem
#define BIT(n) (1U << (n))
#define GENMASK(h, l) ((UINT32_MAX >> (31 - (h))) & (UINT32_MAX << (l)))
#define FIELD_GET(m, v) (((v) & (m)) >> __builtin_ctz(m))
#define FIELD_PREP(m, v) (((v) << __builtin_ctz(m)) & (m))
#define DIV_ROUND_CLOSEST(v, d) (((v) + (d) / 2) / (d))
#define div_u64(a, b) ((a) / (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define raw_spin_lock_irqsave(m, f) ((f) = 1)
#define raw_spin_unlock_irqrestore(m, f) assert(f)
#define udelay(t) ((void)0)
#define dev_err_ratelimited(...) assert(stuck)
#define readl(a) (*(u32 *)(a))
#define writel(v, a) do { if ((a) != stuck) readl(a) = (v); } while (0)
#define CPUFREQ_TABLE_END UINT32_MAX
#define cpufreq_for_each_entry(i, t) for (i = (t); i->frequency != CPUFREQ_TABLE_END; i++)
#define USEC_PER_MSEC 1000
struct cpufreq_frequency_table { u32 frequency, driver_data; };
struct cpu_view {
	void *mux, *pll;
	bool tracked, fault;
	unsigned int errors, transitions, retries, sel_big, sel_prime, cur_sel;
	u64 idle_us[4], wall_us[4];
};
static void *stuck;
static u64 now_us, busy_us;
static bool runnable;
static u64 get_cpu_idle_time(int cpu, u64 *wall, int io_busy)
{
	assert(cpu >= 4 && cpu <= 7 && io_busy);
	*wall = now_us;
	return now_us - busy_us;
}
#define available_idle_cpu(cpu) (!runnable)
static int track_rails(struct cpu_view *v, bool sp, int target);
#include "/dev/stdin"

static int track_rails(struct cpu_view *v, bool sp, int target)
{
	struct chopin_rails r = { v->cur_sel, target_sram(v->cur_sel) };
	int rc;

	assert(!sp);
	while ((rc = next_rail(&r, target)) > 0) {
		/* Check every write against the programmed PCW, even when
		 * firmware has powered the PLL off and could wake it up.
		 */
		for (int i = 1; i <= 4; i++) {
			struct cpufreq_frequency_table *opp;

			cpufreq_for_each_entry(opp, i == 4 ? prime_table : big_table)
				if (opp->frequency == domain_rate(v, i))
					break;
			assert(opp->frequency != CPUFREQ_TABLE_END && r.cpu >= (int)opp->driver_data);
		}
	}
	assert(!rc);
	v->cur_sel = r.cpu;
	return 0;
}

static void test_a78(void)
{
	u32 mux[512] = {}, pll[512] = {};
	struct cpu_view v = { .mux = mux, .pll = pll, .tracked = true,
		.sel_big = 142, .sel_prime = 142, .cur_sel = 142 };

	for (int i = 1; i <= 4; i++) {
		mux[cluster[i].div / 4] = FIELD_PREP(CLK_DIV, 8) | FIELD_PREP(CLK_SRC, 1);
		pll[cluster[i].pll / 4] = 100 << 14;
		pll[cluster[i].pll / 4 - 1] = i != 4;
	}
	now_us = 1000000;
	assert(!a78_idle(&v, 7));
	now_us += 199999;
	assert(!a78_idle(&v, 7));
	now_us += 200000;
	busy_us += 50;
	assert(!a78_idle(&v, 7));
	now_us += 200000;
	runnable = true;
	assert(!a78_idle(&v, 7));
	now_us += 200000;
	runnable = false;
	assert(a78_idle(&v, 7) && !a78_idle(&v, 4));

	assert(!retune_a78(&v, 1, 3, 437000) && v.cur_sel == 142);
	stuck = v.pll + cluster[4].pll;
	assert(retune_a78(&v, 4, 4, 659000) == -EIO);
	assert(v.cur_sel == 142 && v.sel_prime == 142 && domain_rate(&v, 4) == 2600000);
	stuck = NULL;
	assert(!retune_a78(&v, 4, 4, 659000) && v.cur_sel == 90);
	assert(!retune_a78(&v, 4, 4, 2600000) && v.cur_sel == 142);
	assert(!retune_a78(&v, 1, 3, 2200000) && v.cur_sel == 142);
	assert(!retune_a78(&v, 4, 4, 659000) && v.cur_sel == 128);
	assert(!retune_a78(&v, 1, 3, 437000) && v.cur_sel == 90);
	puts("A78 idle timing, gated PLL, failed retune and shared rail ordering passed");
}
#endif
