#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the PMIC path and compile the SRAM and PCM callbacks with host fakes."""
from pathlib import Path
import subprocess
import tempfile

def test_mt6359():
    audio = Path(__file__).resolve().parent
    bazel = (audio / "BUILD.bazel").read_text().split("local_defines = [", 1)[1].split("]", 1)[0]
    assert '"CONFIG_MTK_PMIC_WRAP=1"' in bazel
    assert any(line.startswith("ccflags-y +=") and "-DCONFIG_MTK_PMIC_WRAP=1" in line.split()
               for line in (audio / "Makefile").read_text().splitlines())
    codec = (audio / "codecs/mt6359.c").read_text()
    assert "ana_get_reg" not in codec and "ana_set_reg" not in codec
    probe = codec.split("static int mt6359_platform_driver_probe(", 1)[1].split("\n}", 1)[0]
    assert "devm_regmap_init" not in probe
    checks = ["if (!pdev->dev.parent)", "chip = dev_get_drvdata(pdev->dev.parent)",
              "if (!chip || !chip->regmap)", "priv->regmap = chip->regmap",
              "pdev->dev.parent->of_node", "snd_soc_register_component"]
    positions = [probe.index(check) for check in checks]
    assert positions == sorted(positions) and probe.count("return -EPROBE_DEFER;") >= 2
    gpio = (audio / "mediatek/mt6885/mt6885-afe-gpio.c").read_text()
    assert gpio.index('"aud_clk_mosi_on"') < gpio.index("pinctrl_select_state(aud_pinctrl, clk)")
    print("PASS MT6359 build flags, parent regmap, probe deferral and MTKAIF clock mux")


test_mt6359()
common = Path(__file__).resolve().parent / "mediatek/common"
manager = (common / "mtk-sram-manager.c").read_text()
header = (common / "mtk-sram-manager.h").read_text()
pcm = (common / "mtk-afe-platform-driver.c").read_text()
mmap = pcm[pcm.index("int mtk_afe_pcm_mmap("):]
mmap = mmap[:mmap.index("\n}") + 2]
source = r"""
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
struct device;
typedef unsigned int __be32;
typedef uint64_t u64, dma_addr_t;
typedef int spinlock_t, snd_pcm_format_t;
#define __force
#define PAGE_SHIFT 12
#define PAGE_ALIGN(x) (((x) + 4095UL) & ~4095UL)
#define PAGE_ALIGNED(x) (!((x) & 4095))
#define OF_BAD_ADDR UINT64_MAX
#define PHYS_ADDR_MAX UINT64_MAX
#define SNDRV_PCM_FORMAT_S24 1
#define SNDRV_PCM_FORMAT_U24 2
#define spin_lock_init(x)
#define spin_lock(x)
#define spin_unlock(x)
#define dev_info(...)
#define dev_err(...)
#define dev_warn(...)
#define dev_dbg(...)
#define devm_kcalloc(d,n,z,g) calloc(n,z)
static unsigned char ram[0x18000];
static u64 base = 0x11212000, extent = sizeof(ram);
static unsigned block = 4096, maps, puts_node;
static struct device_node {int x;} node;
#define of_find_compatible_node(...) (&node)
#define of_node_put(n) (++puts_node)
#define of_get_address(n,i,s,f) (*(s) = extent, &block)
#define of_translate_address(n,p) (base)
#define of_property_read_u32(n,k,p) (*(p) = strcmp(k,"block_size") ? 0 : block, 0)
#define of_property_read_u32_array(n,k,p,l) ((p)[0]=0x12000,(p)[1]=0x18000,0)
#define devm_ioremap_wc(d,p,z) (assert((p)==base && (z)==extent), ++maps, ram)
""" + header[header.index("enum mtk_audio_sram_mode"):header.index("#endif")] + manager[
    manager.index("static void mtk_audio_sram_update_block_valid"):manager.index("MODULE_DESCRIPTION")
] + r"""
struct vm_area_struct {unsigned long vm_start,vm_end,vm_pgoff,vm_page_prot;};
struct snd_dma_buffer {void *area; size_t bytes;};
struct snd_pcm_runtime {void *dma_area; size_t dma_bytes; dma_addr_t dma_addr;};
struct snd_soc_pcm_runtime {struct snd_soc_dai *cpu;};
struct snd_pcm_substream {struct snd_pcm_runtime *runtime; void *private_data;};
struct snd_soc_dai {struct snd_soc_component *component; int id;};
struct snd_soc_component {struct mtk_base_afe *afe;};
struct mtk_base_afe_memif {bool using_sram,using_adsp_share_mem;};
struct mtk_base_afe {struct mtk_base_afe_memif *memif; int memif_size;};
#define snd_soc_rtd_to_cpu(r,i) ((r)->cpu)
#define snd_soc_component_get_drvdata(c) ((c)->afe)
#define snd_pcm_get_dma_buf(s) NULL
#define vm_flags_set(v,f)
#define pgprot_writecombine(p) ((p) | 0x40)
#define vm_iomap_memory(v,a,b) (assert((a)==base && (b)==0x9600), 0)
#define snd_dma_buffer_mmap(d,v) (-EIO)
#define is_vmalloc_or_module_addr(a) false
#define virt_addr_valid(a) false
#define snd_pcm_lib_default_mmap(s,v) (-EIO)
""" + mmap + r"""
static int mode(struct device *dev, enum mtk_audio_sram_mode m) {return 0;}
int main(void)
{
    struct mtk_audio_sram s = {0};
    struct mtk_audio_sram_ops ops = {mode};
    struct snd_pcm_runtime rt = {.dma_bytes=0x9600};
    struct mtk_base_afe_memif memif = {.using_sram=true};
    struct mtk_base_afe afe = {&memif, 1};
    struct snd_soc_component comp = {&afe};
    struct snd_soc_dai dai = {&comp, 0};
    struct snd_soc_pcm_runtime rtd = {&dai};
    struct snd_pcm_substream sub = {&rt, &rtd};
    struct vm_area_struct v = {.vm_end=0xa000, .vm_page_prot=1};
    unsigned char *first, *second;
    dma_addr_t addr;
    unsigned bad[] = {0, 512, 4095, 4097, 0x19000};
    for (unsigned i=0; i<sizeof(bad)/sizeof(*bad); ++i) {
        block=bad[i];
        assert(mtk_audio_sram_init(NULL,&s,&ops)<0);
    }
    block=4096;
    u64 sizes[] = {0, 4095, 0x100000000ULL};
    for (unsigned i=0; i<3; ++i) {
        extent=sizes[i];
        assert(mtk_audio_sram_init(NULL,&s,&ops)<0);
    }
    extent=sizeof(ram);
    u64 bases[] = {OF_BAD_ADDR, 0x11212001, UINT64_MAX-4095};
    for (unsigned i=0; i<3; ++i) {
        base=bases[i];
        assert(mtk_audio_sram_init(NULL,&s,&ops)<0);
    }
    base=0x11212000;
    assert(!maps && puts_node==11);
    assert(!mtk_audio_sram_init(NULL,&s,&ops) && maps==1 && puts_node==12);
    for (unsigned n=1; n<=0x12000; ++n) {
        assert(!mtk_audio_sram_allocate(&s,&addr,&first,n,&rt,0,false));
        assert(addr==base && first==ram);
        for (unsigned i=0; i<s.block_num; ++i)
            assert((s.blocks[i].user==&rt)==(i*4096 < PAGE_ALIGN(n)));
        mtk_audio_sram_free(&s,&rt);
    }
    assert(mtk_audio_sram_allocate(&s,&addr,&first,0,&rt,0,false)<0);
    assert(mtk_audio_sram_allocate(&s,&addr,&first,UINT_MAX,&rt,0,false)<0);
    assert(!mtk_audio_sram_allocate(&s,&rt.dma_addr,&first,rt.dma_bytes,&rt,0,false));
    assert(mtk_audio_sram_allocate(&s,&addr,&second,0x8001,&sub,0,false)<0);
    assert(!mtk_audio_sram_allocate(&s,&addr,&second,0x8000,&sub,0,false));
    assert(second==first+0xa000);
    *second=0x55;
    memset(first,0,PAGE_ALIGN(rt.dma_bytes));
    assert(*second==0x55);
    rt.dma_area=first;
    assert(!mtk_afe_pcm_mmap(&comp,&sub,&v) && v.vm_page_prot==0x41);
    v.vm_pgoff=1;
    assert(mtk_afe_pcm_mmap(&comp,&sub,&v)==-EINVAL);
    v.vm_end=0x9000;
    assert(!mtk_afe_pcm_mmap(&comp,&sub,&v));
    rt.dma_addr++;
    assert(mtk_afe_pcm_mmap(&comp,&sub,&v)==-ENXIO);
    free(s.blocks);
}
"""


def test_sram():
    with tempfile.TemporaryDirectory() as tmp:
        binary = Path(tmp) / "sram"
        subprocess.run(["cc", "-std=gnu11", "-Werror=implicit-function-declaration",
                        "-x", "c", "-", "-o", binary], input=source, text=True, check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    test_sram()
    print("PASS SRAM DT guards, 73728 allocation sizes, adjacent streams, WC mmap bounds")
