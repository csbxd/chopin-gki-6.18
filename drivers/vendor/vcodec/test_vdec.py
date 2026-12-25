#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the production vb2 PM, IRQ and ownership callbacks with host fakes."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parent / "mtk-vcodec"
dec = (root / "mtk_vcodec_dec.c").read_text()
probe = (root / "mtk_vcodec_dec_drv.c").read_text()
enc = (root / "mtk_vcodec_enc.c").read_text()
enc_probe = (root / "mtk_vcodec_enc_drv.c").read_text()
enc_drv = (root / "venc_drv_if.c").read_text()
vcu = (root.parent / "mtk-vcu/mtk_vcu.c").read_text()
pm = (root.parent / "chopin_vcodec_pwr.c").read_text()
irq = (root / "mt6885/mtk_vcodec_intr.c").read_text()
drv = (root / "vdec_drv_if.c").read_text()


def function(src, signature):
    start = src.index(signature)
    return src[start:src.index("\n}", start) + 2] + "\n"


def test_lifecycle():
    for source, driver, name in [(dec, probe, "vdec"), (enc, enc_probe, "venc")]:
        opened = function(driver, "static int fops_vcodec_open(")
        assert "vcu_load_firmware(" in opened
        assert "chopin_codec_" not in opened and "pm_runtime_" not in opened
        secondary = 5 if name == "vdec" else 8
        assert f"chopin_codec_link_larb(&pdev->dev, {secondary})" in driver
        assert driver.index("devm_pm_runtime_enable(") < driver.index("video_register_device(")
        for hook in ("prepare_streaming", "unprepare_streaming"):
            assert f".{hook} = chopin_codec_{hook}," in source
        assert source.count(f"= &mtk_{name}_vb2_ops;") == 2
    code = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
struct gce_submission { int arrived, work; };
static int atomic_xchg(int *p, int v) { int old=*p; *p=v; return old; }
#define schedule_work(w) (++*(w))
struct device { int refs, error; };
struct platform_device { struct device dev; };
struct clk { int refs; };
static struct clk dis, *codec_dis;
static unsigned dma_users;
static int gate_error, clk_error, stuck, no_domain;
#define iommu_get_domain_for_dev(d) (!no_domain)
#define guard(kind)(void)
#define chopin_bus_codec_transition_mutex() 0
#define IS_ERR(c) 0
#define PTR_ERR(c) (-ENODEV)
static struct clk *codec_dis_get(void) { return &dis; }
static int clk_prepare_enable(struct clk *c) {
    if (clk_error) return clk_error;
    assert(!c->refs++);
    return 0;
}
static void clk_disable_unprepare(struct clk *c) { assert(c->refs-- == 1); }
#define clk_put(c) ((void)0)
static int chopin_codec_prepare_mm(void) {
    if (gate_error) return gate_error;
    return dis.refs && !stuck ? 0 : -EHOSTDOWN;
}
struct vb2_queue { struct device *dev; };
static int pm_runtime_resume_and_get(struct device *d) {
    assert(dis.refs);
    if (d->error) return d->error;
    ++d->refs;
    return 0;
}
static void pm_runtime_put_sync(struct device *d) { assert(d->refs-- > 0); }
#define MTK_INST_DECODER 0
#define MTK_VDEC_HW_NUM 2
#define ERESTARTSYS 512
typedef int wait_queue_head_t;
struct mtk_vcodec_ctx {
    int type, id, hw_locked[2], int_cond[2], int_type, queue[2];
    struct hw *dev;
};
struct hw {
    struct mtk_vcodec_ctx *owner[2], *curr_enc_ctx[2];
    struct platform_device *plat_dev;
    struct {int count;} enc_sem[2];
};
#define MTK_VENC_HW_NUM 2
#define spin_lock_irqsave(x,f)
#define spin_unlock_irqrestore(x,f)
#define mtk_venc_pmqos_prelock(c,i)
#define mtk_venc_pmqos_begin_frame(c,i)
#define mtk_venc_pmqos_end_frame(c,i)
#define mtk_vcodec_enc_clock_on(c,i) clock_error
#define mtk_vcodec_enc_clock_off(c,i)
static int clock_error, sleeps, enabled, wakeups;
static char logline[200];
#define mtk_v4l2_err(...) snprintf(logline,sizeof(logline),__VA_ARGS__)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define mutex_lock(x)
#define mutex_unlock(x)
#define mtk_vdec_pmqos_prelock(c,i)
#define mtk_vdec_pmqos_begin_frame(c,i)
#define mtk_vdec_pmqos_end_frame(c,i)
#define mtk_vdec_lock(c,i) (assert(!(c)->hw_locked[i]), (c)->hw_locked[i]=1, 0)
#define mtk_vdec_unlock(c,i) (assert((c)->hw_locked[i]), (c)->hw_locked[i]=0)
#define mtk_vcodec_set_curr_ctx(d,c,i) ((d)->owner[i]=(c))
#define mtk_vcodec_get_curr_ctx(d,i) ((d)->owner[i])
#define mtk_vcodec_dec_clock_on(pm,i) clock_error
#define mtk_vcodec_dec_clock_off(pm,i)
#define enable_irq(x) (++enabled)
#define disable_irq(x) assert(enabled-- > 0)
#define wake_up_interruptible(q) (++wakeups)
#define msecs_to_jiffies(ms) (ms)
static void (*during_wait)(void);
#define wait_event_interruptible_timeout(q,cond,t) \
    ((cond) ? (t) : (++sleeps, during_wait(), (cond) ? 1 : 0))
""" + function(vcu, "static void vcu_gce_arrive(") + function(pm, "int chopin_codec_dma_get(") + function(
        pm, "void chopin_codec_dma_put("
    ) + function(pm, "int chopin_codec_prepare_streaming(") + function(
        pm, "void chopin_codec_unprepare_streaming("
    ) + function(enc_drv, "int venc_encode_prepare(") + function(
        enc_drv, "void venc_encode_unprepare("
    ) + function(drv, "int vdec_decode_prepare(") + function(
        drv, "void vdec_decode_unprepare("
    ) + function(irq, "int mtk_vcodec_wait_for_done_ctx(") + function(
        irq, "void wake_up_dec_ctx("
    ) + r"""
static struct platform_device pdev;
static struct hw hw = {.plat_dev=&pdev};
static struct mtk_vcodec_ctx ctx = {.dev=&hw}, other = {.dev=&hw};
static void release(void) { vdec_decode_unprepare(&ctx,0); }
static void nothing(void) {}
static int wait_core(void) {return mtk_vcodec_wait_for_done_ctx(&ctx,0,1,500);}
int main(void)
{
    struct device dev = {0};
    struct vb2_queue q[] = {{&dev}, {&dev}};
    struct gce_submission job={0};
    /* Inline callback alone must not queue work on submission failure. */
    vcu_gce_arrive(&job);
    assert(!job.work);
    vcu_gce_arrive(&job);
    assert(job.work==1);
    unsigned long flags=0;
    no_domain=1;
    assert(chopin_codec_prepare_streaming(q)==-ENODEV && !dma_users);
    no_domain=0;
    clk_error=-ETIMEDOUT;
    assert(chopin_codec_prepare_streaming(q)==-ETIMEDOUT && !dma_users);
    clk_error=0;
    stuck=1;
    assert(chopin_codec_prepare_streaming(q)==-EHOSTDOWN && !dis.refs);
    stuck=0;
    for (int i=0; i<2; ++i) {
        gate_error=i?-EIO:-EAGAIN;
        assert(chopin_codec_prepare_streaming(q)==gate_error);
        assert(vdec_decode_prepare(&ctx,0)==gate_error && !ctx.hw_locked[0]);
        assert(venc_encode_prepare(&ctx,0,&flags)==gate_error && !hw.curr_enc_ctx[0]);
        assert(!dis.refs && !dma_users && !pdev.dev.refs);
    }
    gate_error=0;
    clock_error=-ETIMEDOUT;
    assert(venc_encode_prepare(&ctx,0,&flags)==-ETIMEDOUT && !dma_users);
    clock_error=0;
    assert(!chopin_codec_prepare_streaming(q));
    assert(!venc_encode_prepare(&ctx,0,&flags) && hw.curr_enc_ctx[0]==&ctx);
    chopin_codec_unprepare_streaming(q);
    assert(dma_users==1 && dis.refs && pdev.dev.refs==1);
    venc_encode_unprepare(&ctx,0,&flags);
    assert(!hw.curr_enc_ctx[0] && !dis.refs && !dma_users);
    for (int first=0; first<2; ++first) {
        dev.error=-EIO;
        assert(chopin_codec_prepare_streaming(&q[first])==-EIO && !dev.refs);
        dev.error=0;
        assert(!chopin_codec_prepare_streaming(&q[first]) && dev.refs==1);
        for (int cycle=0; cycle<32; ++cycle) {
            assert(!chopin_codec_prepare_streaming(&q[!first]) && dev.refs==2);
            chopin_codec_unprepare_streaming(&q[!first]);
            assert(dev.refs==1);
        }
        chopin_codec_unprepare_streaming(&q[first]);
        assert(!dev.refs);
    }

    during_wait=nothing;
    clock_error=-EIO;
    assert(vdec_decode_prepare(&ctx,0)==-EIO && !enabled && !hw.owner[0]);
    for (int retry=0; retry<3; ++retry)
        assert(wait_core()==-ECANCELED && !sleeps);
    clock_error=0;
    ctx.int_cond[0]=1;
    assert(!vdec_decode_prepare(&ctx,0) && !ctx.int_cond[0]);
    wake_up_dec_ctx(&ctx,0);
    assert(!wait_core() && !ctx.int_cond[0] && !sleeps);
    assert(wait_core()==-1 && sleeps==1);
    assert(strstr(logline,"cmd=1, ctx->type=0, core_id 0 timeout time=500ms"));
    during_wait=release;
    int n=wakeups;
    assert(wait_core()==-ECANCELED && wakeups==n+1 && !enabled);
    assert(!vdec_decode_prepare(&other,0));
    release();
    assert(wait_core()==-ECANCELED && sleeps==2 && enabled && hw.owner[0]==&other);
    vdec_decode_unprepare(&other,0);
    assert(!vdec_decode_prepare(&ctx,1));
    wake_up_dec_ctx(&ctx,1);
    assert(!mtk_vcodec_wait_for_done_ctx(&ctx,1,1,500));
    vdec_decode_unprepare(&ctx,1);
    assert(!enabled && !dis.refs && !dma_users && !pdev.dev.refs);
    ctx.type=1;
    ctx.int_cond[0]=1;
    assert(!wait_core());
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        binary = Path(tmp) / "vdec"
        subprocess.run(["cc", "-std=gnu11", "-Werror=implicit-function-declaration",
                        "-x", "c", "-", "-o", binary], input=code, text=True, check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    test_lifecycle()
    print("PASS display-off discovery, DIS vote, suspend/fault, VENC rollback, PM failure, 64 queue cycles, IRQ ownership, reset, timeout, LAT and encoder")
