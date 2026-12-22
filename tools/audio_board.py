"""Stage only the chopin-specific MT6893 ASoC and audio clock providers."""
from contextlib import contextmanager
import hashlib
import io
import os
from pathlib import Path
import re
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]
DIGEST = '6623584e384413bf30f849c3387584d959add8a7ed7b6954702069c784891d09'
CLOCK = 'drivers/clk/mediatek/'
SOUND = 'sound/soc/mediatek/mt8192/'
AUDIO_SOURCES = (
    CLOCK+'clk-mt6893-afe.c', CLOCK+'clk-mt6893-apmixedsys.c', CLOCK+'clk-mt6893-topckgen.c',
    'include/dt-bindings/clock/mediatek,mt6893-clk.h', SOUND+'mt6893-mt6359.c',
)
AUDIO_MODULES = (
    CLOCK+'clk-mt6893-apmixedsys.ko', CLOCK+'clk-mt6893-topckgen.ko',
    CLOCK+'clk-mt6893-afe.ko', 'drivers/firmware/cirrus/cs_dsp.ko',
    'sound/soc/codecs/snd-soc-wm-adsp.ko','sound/soc/codecs/snd-soc-cs35l41-lib.ko',
    'sound/soc/codecs/snd-soc-cs35l41.ko','sound/soc/codecs/snd-soc-cs35l41-i2c.ko',
    'sound/soc/mediatek/common/snd-soc-mtk-common.ko',
    SOUND+'snd-soc-mt8192-afe.ko', SOUND+'mt6893-mt6359.ko',
)


def select_clocks(name,text):
    if name.endswith('apmixedsys.c'):
        # Retain the DT slot numbers but instantiate no CPU or GPU PLLs.
        a=text.index('static const struct mtk_pll_data plls[] = {')
        b=text.index('\tPLL(CLK_APMIXED_APLL1,',a)
        c=text.index('\tPLL(CLK_APMIXED_MPLL,',b)
        d=text.index('};',c)
        extra = ''
        if os.getenv('CHOPIN_AUDIO_V2_TAR'):
            start=text.index('\tPLL(CLK_APMIXED_ADSPPLL,',a)
            extra=text[start:text.index('\tPLL(CLK_APMIXED_MFGPLL,',start)]
        text=text[:a]+'static const struct mtk_pll_data plls[] = {\n'+extra+text[b:c]+text[d:]
        text=text.replace('mtk_devm_alloc_clk_data(&pdev->dev, ARRAY_SIZE(plls))',
                          'mtk_devm_alloc_clk_data(&pdev->dev, CLK_APMIXED_APLL2 + 1)')
        return text.replace('mediatek,mt6893-apmixedsys','xiaomi,chopin-audio-plls').replace(
            '\t{ .compatible = "mediatek,apmixed", },\n','')
    if not name.endswith('topckgen.c'):
        return text
    output=[text[:text.index('static const struct mtk_fixed_clk')],
            '#include <linux/module.h>\n#include <linux/of.h>\n#include <linux/of_clk.h>\n']
    def block(prefix):
        start=text.index('static const '+prefix)
        return text[start:text.index('\n};',start)+3]+'\n'
    factors=re.findall(r'^\s*FACTOR\(CLK_TOP_(?:APLL[12]_D[248]|MAINPLL_D4_D4),[^\n]*\),',
                       block('struct mtk_fixed_factor top_divs'),re.M)
    if len(factors)!=7:
        raise ValueError('expected seven audio factors')
    output+=['static const struct mtk_fixed_factor top_divs[] = {',*factors,'};\n']
    for group in ('audio','aud_intbus','aud_engen1','aud_engen2','aud_1','aud_2','audio_h','apll_mck'):
        output.append(block('char * const '+group+'_parents'))
    muxes=re.findall(r'\tMUX_GATE_CLR_SET_UPD\(CLK_TOP_AUD[^,]*,[^)]*\),',
                     block('struct mtk_mux top_mtk_muxes'))
    if len(muxes)!=7:
        raise ValueError('expected seven audio muxes')
    if os.getenv('CHOPIN_AUDIO_V2_TAR'):
        output.append(block('char * const adsp_parents'))
        source=block('struct mtk_mux top_mtk_muxes')
        start=source.index('\tMUX_GATE_CLR_SET_UPD(CLK_TOP_ADSP_SEL,')
        muxes.append(source[start:source.index('),',start)+2])
    output+=['static const struct mtk_mux top_mtk_muxes[] = {',*muxes,'};\n',
             block('struct mtk_clk_divider top_adj_divs'),
             block('struct mtk_composite top_composites'),
             (ROOT/'chopin/chopin-audio-top.inc').read_text()]
    return '\n'.join(output)


def collect(archive):
    blob=Path(archive).read_bytes()
    if hashlib.sha256(blob).hexdigest()!=DIGEST:
        raise ValueError('incorrect audio source archive')
    with tarfile.open(fileobj=io.BytesIO(blob),mode='r:') as arc:
        return {n:select_clocks(n,arc.extractfile(n).read().decode()) for n in AUDIO_SOURCES}


@contextmanager
def stage_audio(common):
    archive=os.getenv('CHOPIN_AUDIO_TAR')
    if not archive:
        yield
        return
    created=[]
    saved={}
    applied=False
    patch=ROOT/'patches/chopin-audio.patch'
    try:
        for name,text in collect(archive).items():
            if name == SOUND+'mt6893-mt6359.c':
                marker = '\t\t\t\t"could not enable AFE route %s: %d\\n",\n\t\t\t\tname, ret);\n\t}\n}'
                if marker not in text:
                    raise ValueError('missing mt6893_afe_route_work tail')
                amp_init = (
                    '\t\t\t\t"could not enable AFE route %s: %d\\n",\n\t\t\t\tname, ret);\n\t}\n'
                    '\t/* Match 4.14 /vendor/etc/audio_device.xml: configure CS35L41 gains, soft ramp,\n'
                    '\t * DSP RX routing, and load Cirrus Halo Core DSP1 Speaker Protection + DRE.\n'
                    '\t * Retry until /vendor/firmware is mounted by second-stage init.\n'
                    '\t */\n'
                    '\t{\n'
                    '\t\tstatic int dsp_tries;\n'
                    '\t\tstatic const struct { const char *name; int val; bool is_enum; } amp_cfg[] = {\n'
                    '\t\t\t{ "Right Analog PCM Volume", 17, false },\n'
                    '\t\t\t{ "Left Analog PCM Volume", 16, false },\n'
                    '\t\t\t{ "Right PCM Soft Ramp", 4, true },\n'
                    '\t\t\t{ "Left PCM Soft Ramp", 4, true },\n'
                    '\t\t\t{ "Right DSP RX1 Source", 2, true },\n'
                    '\t\t\t{ "Right DSP RX2 Source", 2, true },\n'
                    '\t\t\t{ "Left DSP RX1 Source", 1, true },\n'
                    '\t\t\t{ "Left DSP RX2 Source", 1, true },\n'
                    '\t\t\t{ "Right DSP1 Preload Switch", 1, false },\n'
                    '\t\t\t{ "Left DSP1 Preload Switch", 1, false },\n'
                    '\t\t\t{ "Right PCM Source", 1, true },\n'
                    '\t\t\t{ "Left PCM Source", 1, true },\n'
                    '\t\t\t{ "Right DRE Switch", 1, false },\n'
                    '\t\t\t{ "Left DRE Switch", 1, false },\n'
                    '\t\t};\n'
                    '\t\tbool pending_fw = false;\n'
                    '\t\tfor (i = 0; i < ARRAY_SIZE(amp_cfg); i++) {\n'
                    '\t\t\tkctl = snd_soc_card_get_kcontrol(mt6893_afe_route_card, amp_cfg[i].name);\n'
                    '\t\t\tif (!kctl)\n'
                    '\t\t\t\tcontinue;\n'
                    '\t\t\tmemset(&ucontrol, 0, sizeof(ucontrol));\n'
                    '\t\t\tif (amp_cfg[i].is_enum)\n'
                    '\t\t\t\tucontrol.value.enumerated.item[0] = amp_cfg[i].val;\n'
                    '\t\t\telse\n'
                    '\t\t\t\tucontrol.value.integer.value[0] = amp_cfg[i].val;\n'
                    '\t\t\tret = kctl->put(kctl, &ucontrol);\n'
                    '\t\t\tif (ret < 0 && strstr(amp_cfg[i].name, "DSP1 Preload")) {\n'
                    '\t\t\t\tpending_fw = true;\n'
                    '\t\t\t\tbreak;\n'
                    '\t\t\t}\n'
                    '\t\t}\n'
                    '\t\tif (pending_fw && dsp_tries++ < 25)\n'
                    '\t\t\tschedule_delayed_work(&mt6893_afe_route_dw, msecs_to_jiffies(2000));\n'
                    '\t\telse if (!pending_fw)\n'
                    '\t\t\tdev_info(mt6893_afe_route_card->dev,\n'
                    '\t\t\t\t "CS35L41 dual-amp DSP1 Speaker Protection + DRE active (tries=%d)\\n",\n'
                    '\t\t\t\t dsp_tries);\n'
                    '\t}\n}'
                )
                text = text.replace(marker, amp_init, 1)
                if os.getenv('CHOPIN_MIC') == '1':
                    from mic_board import REFERENCE, with_capture
                    text=with_capture(text, (common/REFERENCE).read_text())
            path=common/name
            with path.open('x') as out:
                created.append(path)
                out.write(text)
            if name.endswith('.c'):
                make=path.parent/'Makefile'
                saved.setdefault(make,make.read_bytes())
                with make.open('a') as out:
                    print(f'\nobj-m += {path.stem}.o',file=out)
        subprocess.run(['git','apply',patch],cwd=common,check=True)
        applied=True
        yield
    finally:
        if applied:
            subprocess.run(['git','apply','-R',patch],cwd=common,check=True)
        for path,data in saved.items():
            path.write_bytes(data)
        for path in created:
            path.unlink()


def verify_audio(tree,live,get,require):
    for path,region in (('/audio@11210000','0 11210000 0 2000'),
                        ('/topckgen@10000000','0 10000000 0 1000'),
                        ('/apmixed@1000c000','0 1000c000 0 e00')):
        require(get(tree,path,'reg','x')==get(live,path,'reg','x')==region,
                'wrong audio register block '+path)
    afe='/mt6885-afe-pcm@11210000'
    require(get(tree,afe,'interrupts','u')==get(live,'/mt6885-afe-pcm@11210000','interrupts','u')
            =='0 202 4' and len(get(tree,afe,'clock-names').split())==56 and
            get(tree,'/sound','mediatek,platform','u')==get(tree,afe,'phandle','u'),
            'wrong AFE IRQ or clocks')
    parent='/i2c6@11F01000'
    gpio=get(tree,'/pinctrl','phandle','u')
    codecs=[]
    for address,irq in [('40',31),('42',113)]:
        amp=parent+'/speaker-bus/amplifier@'+address
        vendor=parent+'/cs35l41@'+address
        require(get(tree,amp,'reg','x')==get(live,vendor,'reg','x')==address and
                get(tree,amp,'interrupts','u')==get(live,vendor,'interrupts','u')==f'{irq} 8 {irq} 0'
                and get(tree,amp,'interrupt-parent','u')==gpio,'amplifier wiring')
        for suffix in ['boost-peak-milliamp','boost-ind-nanohenry','boost-cap-microfarad','asp-sdout-hiz']:
            key='cirrus,'+suffix
            require(get(tree,amp,key,'u')==get(live,vendor,key,'u'),'passive mismatch '+key)
        require(get(live,vendor,'reset-gpio','u').split()[1:]==['30','0'] and
                get(tree,amp,'reset-gpios','u')==gpio+' 30 0','unexpected reset line')
        pin='/pinctrl/chopin-amp-irq'+str(irq)
        require(get(tree,amp,'pinctrl-0','u')==get(tree,pin,'phandle','u') and
                int(get(tree,pin+'/pins','pinmux','u'))==irq<<8,'wrong amplifier interrupt mux')
        codecs.append(get(tree,amp,'phandle','u'))
    require(get(tree,'/sound/speaker-codecs','sound-dai','u').split()==codecs and
            get(tree,parent+'/speaker-bus/amplifier@40','reset-gpios','u')==gpio+' 30 0','I2S order')
