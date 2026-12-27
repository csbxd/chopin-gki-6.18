// SPDX-License-Identifier: GPL-2.0-only
/* Include production vote functions extracted by test_p0.py. */
#include <stdbool.h>
#include <assert.h>
#include <stddef.h>
#include "../drivers/vendor/drm/mediatek/chopin_idle.h"

struct mtk_drm_private { int top_clk_num; bool power_state; };
struct drm_device { struct mtk_drm_private *dev_private; };
struct work_struct { int dummy; };
static int top_clk_ref, top_isr_ref, top_vote_lock, top_clk_lock;
static int votes, scheduled;
static struct chopin_votes top_votes;
static struct mtk_drm_private *top_owner;
#define atomic_inc(p) (++*(p))
#define atomic_read(p) (*(p))
#define atomic_dec_and_test(p) (--*(p) == 0)
#define mutex_lock(p) assert(!(*(p))++)
#define mutex_unlock(p) assert((*(p))-- == 1)
#define spin_lock_irqsave(p, flags) do { (flags) = 0; mutex_lock(p); } while (0)
#define spin_unlock_irqrestore(p, flags) do { (void)(flags); mutex_unlock(p); } while (0)
#define schedule_work(w) (scheduled = 1)
#define wake_up_all(w) ((void)0)
#define wait_event_timeout(w, cond, t) assert(!top_clk_lock && !top_clk_ref)
#define WARN_ON_ONCE(x) (x)
#define DDPPR_ERR(...) ((void)0)
#define set_swpm_disp_active(x) ((void)0)
static int mtk_top_clocks_enable(struct mtk_drm_private *p)
{
	assert(p == top_owner && top_vote_lock && !votes++);
	return 0;
}
static void mtk_top_clocks_disable(struct mtk_drm_private *p)
{
	assert(p == top_owner && top_vote_lock && !top_isr_ref && !top_clk_ref);
	assert(votes-- == 1);
}
#include "top_functions.h"
int main(void)
{
	struct mtk_drm_private priv = { .top_clk_num = 1 };
	struct drm_device drm = { &priv };
	top_owner = &priv;
	for (int race = 0; race < 3; race++) {
		assert(!top_acquire(&priv, false));
		assert(!top_acquire(&priv, false));
		assert(mtk_drm_top_clk_isr_get(NULL));
		assert(mtk_drm_top_clk_isr_get(NULL));
		mtk_drm_top_clk_disable_unprepare(&drm);
		mtk_drm_top_clk_disable_unprepare(&drm);
		assert(votes && priv.power_state && !mtk_drm_top_clk_isr_get(NULL));
		mtk_drm_top_clk_isr_put(NULL);
		assert(!scheduled && votes);
		if (race == 1)
			assert(!top_acquire(&priv, false));
		mtk_drm_top_clk_isr_put(NULL);
		assert(scheduled == (race != 1));
		if (race == 2)
			assert(!top_acquire(&priv, false));
		if (scheduled)
			top_finish_put(NULL);
		scheduled = 0;
		assert(votes == !!race);
		if (race)
			mtk_drm_top_clk_disable_unprepare(&drm);
		assert(!votes && !priv.power_state);
	}
	assert(!top_acquire(&priv, true));
	assert(!top_acquire(&priv, false));
	mtk_drm_top_clk_disable_unprepare(&drm);
	assert(votes);
	top_votes.temporary--;
	top_finish_put(NULL);
	assert(!votes);
}
