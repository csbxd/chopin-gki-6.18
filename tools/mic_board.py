"""Reuse the pinned ACK MTKAIF calibration and UL1 frontend on the K10A."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CODEC = 'sound/soc/codecs/snd-soc-mt6359.ko'
REFERENCE = 'sound/soc/mediatek/mt8192/mt8192-mt6359-rt1015-rt5682.c'


def insert_before(text, marker, code):
    if text.count(marker) != 1:
        raise ValueError('unexpected machine driver: '+marker)
    return text.replace(marker, code+marker)


def with_capture(text, ref):
    """Keep DL1 as PCM 0. UL1 is PCM 1, using the actual PMIC MFD child."""
    a = ref.index('static int mt8192_mt6359_mtkaif_calibration(')
    b = ref.index('static int mt8192_rt5682_init(', a)
    calibration = ref[a:b]
    if ('mtkaif_calibration_num_phase = 42;' not in calibration
            or 'MT6359_MTKAIF_PROTOCOL_2_CLK_P2' not in calibration):
        raise ValueError('unexpected MTKAIF procedure')
    calibration = calibration.replace('dev_dbg(afe->dev, "%s(), mtkaif_chosen_phase',
                                      'dev_info(afe->dev, "%s(), mtkaif_chosen_phase')
    a = ref.index('\t{\n\t\t.name = "Capture_1",')
    b = ref.index('\t},', ref.index('SND_SOC_DAILINK_REG(capture1),', a))+4
    capture = ref[a:b]
    text = insert_before(text, '#include "../../codecs/cs35l41.h"',
                         '#include "../../codecs/mt6359.h"\n')
    code = '''/* MTKAIF calibration and capture FE from the adjacent ACK
 * mt8192-mt6359-rt1015-rt5682.c, Copyright (c) 2020 MediaTek Inc.
 */
'''+calibration+'''
SND_SOC_DAILINK_DEFS(capture1,
		     DAILINK_COMP_ARRAY(COMP_CPU("UL1")),
		     DAILINK_COMP_ARRAY(COMP_DUMMY()),
		     DAILINK_COMP_ARRAY(COMP_EMPTY()));
SND_SOC_DAILINK_DEFS(chopin_adda,
		     DAILINK_COMP_ARRAY(COMP_CPU("ADDA")),
		     DAILINK_COMP_ARRAY(COMP_CODEC("mt6359-sound", "mt6359-snd-codec-aif1")),
		     DAILINK_COMP_ARRAY(COMP_EMPTY()));

'''
    text = insert_before(text, 'static struct snd_soc_dai_link mt6893_mt6359_dai_links[]', code)
    text = insert_before(text, '\t/* Back end: AFE I2S3', capture+'''
	{
		.name = "Primary Codec",
		.no_pcm = 1,
		.capture_only = 1,
		.init = mt8192_mt6359_init,
		SND_SOC_DAILINK_REG(chopin_adda),
	},
''')
    text = insert_before(text, 'static const struct mtk_pcm_constraints_data mt6893_pcm_constraints',
                         'static const unsigned int chopin_capture_rates[] = { 48000 };\n')
    text = insert_before(text, '\t[MTK_CONSTRAINT_PLAYBACK] = {', '''
	[MTK_CONSTRAINT_CAPTURE] = {
		.channels = &(const struct snd_pcm_hw_constraint_list) {
			.list = mt6893_pcm_playback_channels,
			.count = ARRAY_SIZE(mt6893_pcm_playback_channels),
		},
		.rates = &(const struct snd_pcm_hw_constraint_list) {
			.list = chopin_capture_rates,
			.count = ARRAY_SIZE(chopin_capture_rates),
		},
	},
''')
    return text


def verify_mic(tree, live, get, require):
    pmic = '/pwrap@10026000/mt6359-pmic/audio-codec'
    require([get(tree, pmic, 'mediatek,mic-type-'+str(i), 'u') for i in range(3)] ==
            ['3', '3', '3'] and get(tree, pmic, 'mediatek,dmic-mode', 'u') == '0',
            'MT6359 codec must match stock DCC setup')
    names = get(tree, '/sound', 'pinctrl-names').split()
    for suffix, pin in [('mosi', 196), ('miso', 199)]:
        for state in ['off','on']:
            name = f'aud_dat_{suffix}_ch34_{state}'
            sub = '/pinctrl/'+name
            require(get(tree, '/sound', 'pinctrl-'+str(names.index(name)), 'u')
                    == get(tree, sub, 'phandle', 'u'), 'invalid MTKAIF pin state')
            if state == 'on':
                require(get(tree, sub+'/pins_cmd1_dat', 'pinmux', 'u') ==
                        get(live, sub+'/pins_cmd1_dat', 'pinmux', 'u') == str((pin << 8) | 1),
                        'unexpected MTKAIF pinmux')
