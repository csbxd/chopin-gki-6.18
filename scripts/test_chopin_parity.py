#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual MT6893 Wi-Fi policy vote helper using mock kernel APIs."""
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
WLAN = ROOT / 'drivers/vendor/conn/connectivity/wlan_drv_gen4m/os/linux'
source = (WLAN / 'plat/mt6893/plat_priv.c').read_text()
votes = source[source.index('struct wlan_policy {'):source.index('void kalSetDramBoost')]
assert 'kalBoostCpu(prGlueInfo->prAdapter, 0, 1)' in (WLAN / 'gl_kal.c').read_text()
test = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <stddef.h>
#define KERNEL_VERSION(a,b,c) (((a)<<16)|((b)<<8)|(c))
#define CFG80211_VERSION_CODE KERNEL_VERSION(6,18,67)
#define MAX_CLUSTER_NUM 3
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define FREQ_QOS_MIN 1
#define for_each_possible_cpu(c) for ((c)=0; (c)<8; (c)++)
struct freq_qos_request { bool active; };
struct cpufreq_policy { int constraints; int refs; };
static struct cpufreq_policy policies[4];
static int ids[8] = {0,0,0,0,1,1,1,2};
static int adds, active, fail, offline;
static struct cpufreq_policy *cpufreq_cpu_get(int c) {
    if (offline & (1<<c)) return NULL;
    struct cpufreq_policy *p=&policies[ids[c]];
    p->refs++;
    return p;
}
static void cpufreq_cpu_put(struct cpufreq_policy *p) {
    assert(p->refs > 0);
    p->refs--;
}
static int freq_qos_add_request(int *p,struct freq_qos_request *r,int type,int freq) {
    assert(p && !r->active && type==FREQ_QOS_MIN && freq>0);
    if (++adds==fail) return -ENOMEM;
    active++;
    r->active=true;
    return 1;
}
static void freq_qos_remove_request(struct freq_qos_request *r) {
    assert(r->active);
    r->active=false;
    active--;
}
#if 1
''' + votes + r'''
static void clean(void) {
    assert(!active && !wlan_vote_count);
    for(int i=0;i<4;i++) assert(!policies[i].refs);
}
int main(void) {
    for (fail=1;fail<=3;fail++) {
        adds=0;
        assert(kalSetCpuFreq(3000000)==-ENOMEM);
        clean();
    }
    fail=0;
    ids[3]=3;
    assert(kalSetCpuFreq(3000000)==-E2BIG);
    clean();
    ids[3]=0;
    for(offline=0;offline<256;offline++) {
        int n=((offline&15)!=15)+((offline&112)!=112)+((offline&128)!=128);
        adds=0;
        for(int i=0;i<2;i++) assert(kalSetCpuFreq(3000000)==(n?0:-ENODEV));
        assert(adds==n && active==n);
        for(int i=0;i<2;i++) assert(!kalSetCpuFreq(-1));
        clean();
    }
}
'''
with TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'wlan_votes'
    run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-',
         '-o', binary], input=test, text=True, check=True)
    run([binary], check=True)
print('PASS Wi-Fi 256 CPU masks, 3 rollback positions, excess policies and repeated stop/start')

# Use the actual callback bodies. MT6893 pre-prepares the SPI clock at probe,
# so chip-select can take an atomic vote even outside a queued SPI message.
spi = (ROOT / "drivers/soc/mtk_spi/spi-mt65xx.c").read_text()
callbacks = spi[spi.index("static int mtk_spi_prepare_message("):
                spi.index("static void mtk_spi_prepare_transfer(")]
probe = spi[spi.index("static int mtk_spi_probe("):]
assert 'of_device_is_compatible(of_root, "mediatek,MT6893")' in probe
assert 'mdata->dev_comp == &mt6765_compat' in probe
assert probe.index("clk_prepare_enable(mdata->spi_clk)") < probe.rindex(
    "clk_set_parent(mdata->sel_clk, mdata->parent_clk)") < probe.index(
    "mdata->spi_clk_hz = clk_get_rate(mdata->spi_clk)")
spi_test = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
typedef uint32_t u32;
#define SPI_CS_HIGH 4
#define SPI_CMD_PAUSE_EN 2
#define SPI_CMD_REG 0
#define MTK_SPI_IDLE 0
#define PM_QOS_DEFAULT_VALUE -1
#define cpu_latency_qos_update_request(a,b) ((void)(a))
struct mtk_spi_compatible { int version; };
static const struct mtk_spi_compatible mt6893_compat = { 1 }, other = { 2 };
struct mtk_spi {
    const struct mtk_spi_compatible *dev_comp;
    int spi_clk, qos_request, state;
    u32 *base;
};
struct spi_controller { struct mtk_spi *priv; };
struct spi_device { struct spi_controller *controller; int mode; };
struct spi_message { struct spi_device *spi; };
#define spi_controller_get_devdata(h) ((h)->priv)
static int votes, fail, init_error, writes;
static int clk_enable(int c) { (void)c; if(fail) return -EIO; votes++; return 0; }
static void clk_disable(int c) { (void)c; assert(votes-- > 0); }
static int mtk_spi_hw_init(struct spi_controller *host,struct spi_device *dev) {
    assert(host==dev->controller);
    if(host->priv->dev_comp==&mt6893_compat) assert(votes>0);
    return init_error;
}
static unsigned readl(u32 *reg) { assert(votes>0); return *reg; }
static void writel(u32 v,u32 *reg) { assert(votes>0); writes++; *reg=v; }
static void mtk_spi_reset(struct mtk_spi *s) { (void)s; assert(votes>0); }
''' + callbacks + r'''
int main(void) {
    u32 reg=0;
    struct mtk_spi hw={.dev_comp=&mt6893_compat,.base=&reg};
    struct spi_controller host={&hw};
    struct spi_device dev={&host,0};
    struct spi_message msg={&dev};
    fail=1;
    mtk_spi_set_cs(&dev,true);
    assert(!writes && !votes && mtk_spi_prepare_message(&host,&msg)==-EIO);
    fail=0;
    init_error=-ETIMEDOUT;
    assert(mtk_spi_prepare_message(&host,&msg)==-ETIMEDOUT && !votes);
    init_error=0;
    for(int i=0;i<1000;i++) {
        dev.mode=(i&1)?SPI_CS_HIGH:0;
        mtk_spi_set_cs(&dev,false);
        assert(!votes);
        assert(!mtk_spi_prepare_message(&host,&msg) && votes==1);
        mtk_spi_set_cs(&dev,true);
        assert(votes==1);
        assert(!mtk_spi_unprepare_message(&host,&msg) && !votes);
    }
    assert(writes==2000);
    hw.dev_comp=&other;
    assert(!mtk_spi_prepare_message(&host,&msg) && !votes);
    assert(!mtk_spi_unprepare_message(&host,&msg) && !votes);
}
'''
with TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'spi_votes'
    run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', binary],
        input=spi_test, text=True, check=True)
    run([binary], check=True)
print('PASS SPI 1000 prepare/CS/unprepare sequences and clock/init failures')

# The generic device core invokes pm_runtime_resume(supplier) synchronously
# on managed links created during probe. Device binding alone is insufficient.
smi = (ROOT / 'drivers/soc/mtk_iommu/mtk-smi.c').read_text()
codec = (ROOT / 'drivers/vendor/vcodec/chopin_vcodec_pwr.c').read_text()


def body(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}', start) + 2] + '\n'


probe = body(smi, 'static int mtk_smi_larb_probe(')
assert 'pm_runtime_enable(dev)' not in probe
assert probe.index('platform_set_drvdata') < probe.index('component_add(')
test = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <stddef.h>
typedef uint32_t u32;
#define MTK_LARB_NR_MAX 32
#define EPROBE_DEFER 517
#define DL_FLAG_PM_RUNTIME 1
#define DL_FLAG_AUTOREMOVE_CONSUMER 2
struct device { bool bound, enabled; };
struct platform_device { struct device dev; };
struct device_node { int unused; };
struct device_link { int unused; };
struct mtk_smi_larb_iommu { struct device *dev; unsigned mmu; unsigned char bank[32]; };
struct mtk_smi_larb {unsigned larbid; unsigned *mmu; unsigned char *bank;};
static struct mtk_smi_larb larb_data;
static struct platform_device supplier;
static struct device_node node;
static struct device_link link;
static u32 index_id;
static unsigned resumes, refs;
#define dev_get_drvdata(dev) (&larb_data)
#define for_each_compatible_node(np,t,c) for ((np)=&node;np;np=NULL)
#define of_node_put(np) ((void)(np))
#define of_property_read_u32(np,n,x) (*(x)=index_id,0)
#define of_find_device_by_node(np) (refs++, &supplier)
#define put_device(dev) (--refs)
#define device_is_bound(d) ((d)->bound)
#define pm_runtime_enabled(d) ((d)->enabled)
static void pm_runtime_enable(struct device *d) {
    assert(!d->enabled && larb_data.mmu && larb_data.bank);
    d->enabled=true;
}
static void pm_runtime_disable(struct device *d) {
    assert(d->enabled && larb_data.mmu && larb_data.bank);
    d->enabled=false;
}
static struct device_link *device_link_add(struct device *consumer,struct device *d,int flags) {
    assert(consumer && d->enabled && d->bound && (flags & DL_FLAG_PM_RUNTIME));
    assert(larb_data.larbid==index_id && larb_data.mmu && larb_data.bank);
    resumes++;
    return &link;
}
''' + body(smi, 'static int\nmtk_smi_larb_bind(') + body(
    smi, 'static void\nmtk_smi_larb_unbind(') + body(codec, 'int chopin_codec_link_larb(') + r'''
int main(void) {
    struct mtk_smi_larb_iommu table[32]={0};
    struct device consumer={0};
    for(int i=0;i<1000;i++){
        index_id=i%2?5:8;
        supplier.dev.bound=false;
        assert(chopin_codec_link_larb(&consumer,index_id)==-EPROBE_DEFER);
        supplier.dev.bound=true;
        assert(chopin_codec_link_larb(&consumer,index_id)==-EPROBE_DEFER);
        assert(mtk_smi_larb_bind(&supplier.dev,NULL,table)==-ENODEV);
        table[index_id].dev=&supplier.dev;
        assert(!mtk_smi_larb_bind(&supplier.dev,NULL,table));
        assert(larb_data.mmu==&table[index_id].mmu && larb_data.bank==table[index_id].bank);
        assert(!chopin_codec_link_larb(&consumer,index_id));
        mtk_smi_larb_unbind(&supplier.dev,NULL,table);
        assert(chopin_codec_link_larb(&consumer,index_id)==-EPROBE_DEFER);
        assert(!larb_data.mmu && !larb_data.bank && refs==0);
        table[index_id].dev=NULL;
    }
    assert(resumes==1000);
}
'''
with TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'larb_probe'
    run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', binary],
        input=test, text=True, check=True)
    run([binary], check=True)
print('PASS 1000 LARB5/8 probe, bind, synchronous resume and unbind sequences')

# 4.14 set_task_util_min_pct() preserves the independent task ceiling.
# Compile the actual active 6.18 branch, including reference management.
start = source.index('void kalSetTaskUtilMinPct(')
start = source.index('void kalSetTaskUtilMinPct(', start + 1)
end = source.index('\n}', start) + 2
task = r'''
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#define KERNEL_VERSION(a,b,c) (((a)<<16)|((b)<<8)|(c))
#define CFG80211_VERSION_CODE KERNEL_VERSION(6,18,67)
#define SCHED_CAPACITY_SCALE 1024
#define SCHED_FLAG_KEEP_ALL 0x18
#define SCHED_FLAG_UTIL_CLAMP_MIN 0x20
#define IN
#define likely(x) (x)
#define pr_debug_ratelimited(...) ((void)0)
struct task_struct { int refs; };
struct sched_attr { int sched_policy, sched_flags; unsigned sched_util_min; };
static struct task_struct task;
static int locked, calls, fail;
static unsigned expected;
#define rcu_read_lock() (++locked)
#define rcu_read_unlock() (--locked)
static struct task_struct *find_task_by_vpid(int pid) {
    assert(locked==1 && pid>0);
    return pid==1?&task:0;
}
static void get_task_struct(struct task_struct *p) { assert(locked); p->refs++; }
static void put_task_struct(struct task_struct *p) { assert(!locked); p->refs--; }
static int sched_setattr(struct task_struct *p,struct sched_attr *a) {
    assert(!locked && p->refs==1 && a->sched_policy==-1);
    assert(a->sched_flags==(SCHED_FLAG_KEEP_ALL|SCHED_FLAG_UTIL_CLAMP_MIN));
    assert(a->sched_util_min==expected);
    calls++;
    return fail?-EINVAL:0;
}
''' + source[start:end] + r'''
int main(void) {
    for (fail=0;fail<2;fail++) for (int pct=0;pct<=100;pct++) {
        expected=1024*pct/100;
        kalSetTaskUtilMinPct(1,pct);
        assert(!task.refs && !locked);
    }
    kalSetTaskUtilMinPct(0,100);
    kalSetTaskUtilMinPct(2,100);
    kalSetTaskUtilMinPct(1,101);
    assert(calls==202 && !task.refs && !locked);
}
'''
with TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'wifi_util'
    run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', binary],
        input=task, text=True, check=True)
    run([binary], check=True)
print('PASS Wi-Fi task minimum only, 202 success/failure cases and absent tasks')

# Mock a shared wake IRQ with one independent, pre-existing wake reference.
# Probe failures must neither leak ours nor disable the other subscriber.
axi = (WLAN / 'hif/axi/axi.c').read_text()
irq_test = r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <errno.h>
#define CONFIG_OF 1
#define BIT(n) (1U<<(n))
#define AXI_WLAN_IRQ_NUMBER 11
#define IRQF_SHARED 1
#define ASSERT(v) assert(v)
#define DBGLOG(...) ((void)0)
struct GL_HIF_INFO { unsigned u4IrqId, u4IrqId_1, ucAxiIrqs, ucAxiWake; };
struct GLUE_INFO { struct GL_HIF_INFO rHifInfo; void *prAdapter; };
struct net_device { const char *name; };
struct device_node { int refs; };
static struct device_node wifi_node;
#define of_find_compatible_node(a,b,c) (wifi_node.refs++, &wifi_node)
#define irq_of_parse_and_map(n,i) (11+(i))
#define of_node_put(n) ((n)->refs--)
static int fail_wake, fail_request, wakes[2] = {1,1};
static void *handler[2];
static int request(int irq, void *cookie) {
    int i=irq-11;
    assert(!handler[i] && cookie);
    if(fail_request==irq) return -EBUSY;
    handler[i]=cookie;
    return 0;
}
#define request_irq(i,h,f,n,c) ((void)(n),request(i,c))
#define request_threaded_irq(i,t,h,f,n,c) ((void)(n),request(i,c))
static int enable_irq_wake(int irq) {
    assert(handler[irq-11]);
    if(fail_wake & BIT(irq-11)) return -EIO;
    wakes[irq-11]++;
    return 0;
}
static void disable_irq_wake(int irq) {
    assert(handler[irq-11] && wakes[irq-11]==2);
    wakes[irq-11]--;
}
static void free_irq(int irq,void *cookie) {
    assert(handler[irq-11]==cookie && wakes[irq-11]==1);
    handler[irq-11]=NULL;
}
''' + body(axi, 'static void axiReleaseIrqs(') + body(
    axi, 'int32_t glBusSetIrq(') + body(axi, 'void glBusFreeIrq(') + r'''
int main(void) {
    int adapter;
    struct GLUE_INFO glue={.prAdapter=&adapter};
    struct net_device net={"mock"};
    for(int cycle=0;cycle<100;cycle++)
    for(fail_request=10;fail_request<=12;fail_request++)
    for(fail_wake=0;fail_wake<4;fail_wake++) {
        int rc=glBusSetIrq(&net,NULL,&glue);
        int fail=fail_request==11 || (CFG_SUPPORT_CONNINFRA && fail_request==12);
        assert(rc==(fail?-EBUSY:0) && !wifi_node.refs);
        if(fail) assert(!handler[0] && !handler[1]);
        else {
            assert(glBusSetIrq(&net,NULL,&glue)==-EBUSY);
            assert(handler[0]==&glue && wakes[0]==(fail_wake&1?1:2));
            if(CFG_SUPPORT_CONNINFRA)
                assert(handler[1]==&adapter && wakes[1]==(fail_wake&2?1:2));
        }
        glBusFreeIrq(&net,&glue);
        glBusFreeIrq(&net,&glue);
        assert(!handler[0] && !handler[1] && wakes[0]==1 && wakes[1]==1);
        assert(!glue.rHifInfo.ucAxiIrqs && !glue.rHifInfo.ucAxiWake);
    }
}
'''
with TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'wifi_irq'
    for dual in (0, 1):
        run(['cc', '-std=c11', '-Wall', '-Werror', f'-DCFG_SUPPORT_CONNINFRA={dual}',
             '-x', 'c', '-', '-o', binary], input=irq_test, text=True, check=True)
        run([binary], check=True)
print('PASS Wi-Fi AXI 2400 IRQ/wake cycles, rollback and repeated release')
