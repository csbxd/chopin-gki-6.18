"""Check the K10A board wiring against the original, merged and target DT."""


def verify_st21(tree, live, get, require):
    bus = '/i2c7@11D03000'
    node = bus+'/i2c-bus/nfc@8'
    orig = bus+'/st21nfc@08'
    pio = get(tree, '/pinctrl', 'phandle', 'u')
    infra = get(tree, get(tree, '/__symbols__', 'infracfg_ao'), 'phandle', 'u')
    wrap = get(tree, '/imp_iic_wrap_s@11d05000', 'phandle', 'u')
    require(get(tree, bus, 'reg', 'x') == get(live, bus, 'reg', 'x') ==
            '0 11d03000 0 1000 0 11000600 0 180' and
            get(tree, bus, 'interrupts', 'u') == get(live, bus, 'interrupts', 'u') == '0 119 4'
            and get(tree, bus, 'compatible') == 'mediatek,mt8192-i2c'
            and get(tree, bus, 'clock-div', 'u') == '1'
            and get(tree, bus, 'clock-frequency', 'u') == get(live, bus, 'clock-frequency', 'u') == '400000'
            and get(tree, bus, 'clocks', 'u') == f'{wrap} 0 {infra} 10', 'unexpected IIC7 or DMA')
    require(get(tree, node, 'reg', 'u') == get(live, orig, 'reg', 'u') == '8'
            and get(tree, node, 'interrupt-parent', 'u') == pio
            and get(tree, node, 'interrupts', 'u') == get(live, orig, 'interrupts', 'u') == '11 4 11 0'
            and get(tree, node, 'irq-gpios', 'u') == pio+' 11 0'
            and get(tree, node, 'reset-gpios', 'u') == pio+' 10 0'
            and get(live, orig, 'gpio-irq', 'u') == '11'
            and get(live, orig, 'gpio-rst', 'u') == '10', 'unexpected ST21 pins')
    for line, pin in [('scl', 124), ('sda', 125)]:
        require(get(live, bus, line+'-gpio-id', 'u') == str(pin), 'unexpected IIC7 GPIO')
    require(get(tree, '/pinctrl/chopin-iic7/pins', 'pinmux', 'x') == '7c01 7d01',
            'unexpected IIC7 pinmux')
    pins = '/pinctrl/chopin-st21'
    require(get(tree, pins+'/pins-irq', 'bias-pull-up', 'u') == '101'
            and get(tree, pins+'/pins-reset', 'bias-pull-up', 'u') ==
            get(live, '/pinctrl/nfc_enable_active/pins_cmd_dat', 'bias-pull-up', 'u') == '103',
            'ST21 GPIOs require the MT6893 R1:R0 pull encoding')


def verify_haptics(tree, live, get, require):
    bus = '/i2c9@11CB1000'
    chip = bus+'/i2c-bus/haptic@5a'
    orig = bus+'/aw8697_haptic@5a'
    pio = get(tree, '/pinctrl', 'phandle', 'u')
    wrap = get(tree, '/imp_iic_wrap_e@11cb2000', 'phandle', 'u')
    require(get(tree, bus, 'reg', 'x') == get(live, bus, 'reg', 'x') ==
            '0 11cb1000 0 1000 0 11000900 0 180'
            and get(tree, bus, 'ch_offset_default', 'x') == get(live, bus, 'ch_offset_default', 'x') == '100'
            and get(tree, bus, 'ch_offset_ccu', 'x') == get(live, bus, 'ch_offset_ccu', 'x') == '200'
            and get(tree, bus, 'compatible') == 'xiaomi,chopin-iic9-ap'
            and get(tree, bus, 'clocks', 'u') == f'{wrap} 0', 'IIC9 AP/CCU layout mismatch')
    require(get(tree, chip, 'reg', 'x') == get(live, orig, 'reg', 'x') == '5a'
            and get(tree, chip, 'reset-gpios', 'u') == pio+' 129 1'
            and get(live, orig, 'reset-gpio', 'u').split()[1:] == ['129', '0']
            and get(live, orig, 'vib_f0_pre', 'u') == '1700'
            and get(tree, '/pinctrl/chopin-iic9/pins', 'pinmux', 'x') == '7801 7901',
            'AW8697 wiring mismatch')


def verify_scp(tree, live, get, require):
    cp='/scp@10700000'
    share='/reserved-memory/reserve-memory-scp_share'
    driver='/chopin-scp@10500000'
    require(get(live,cp,'compatible')==get(tree,cp,'compatible')=='mediatek,scp'
            and get(tree,driver,'compatible')=='xiaomi,chopin-scp'
            and get(tree,driver,'xiaomi,lk-scp','u')==get(tree,cp,'phandle','u')
            and get(tree,driver,'status')=='okay' and get(tree,cp,'core_0')=='enable',
            'unexpected SCP node')
    names=get(live,cp,'reg-names').split()
    regs=get(live,cp,'reg','x').split()
    wanted=get(tree,driver,'reg-names').split()
    require(wanted==['scp_sram_base','scp_clkreg','scp_cfgreg_core0','scp_cfgreg_core1',
                     'mbox1_base','mbox1_clr','mbox2_base','mbox2_set','mbox2_clr',
                     'mbox3_base','mbox3_clr','mbox4_base','mbox4_clr',
                     'scp_cfgreg','mbox3_set']
            and get(tree,driver,'reg','x').split()==
            [word for n in wanted for word in regs[4*names.index(n):4*names.index(n)+4]],
            'SCP monitor resource mismatch')
    infra=get(tree,'/__symbols__','infracfg_ao')
    require(get(tree,driver,'xiaomi,infra','u')==get(tree,infra,'phandle','u') and
            get(tree,infra,'reg','x')==get(live,infra,'reg','x')=='0 10001000 0 1000',
            'SCP wakeup registration')
    for prop,fmt in [('reg','x'),('reg-names','s'),('interrupts','u'),('interrupt-names','s')]:
        require(get(tree,cp,prop,fmt)==get(live,cp,prop,fmt), 'changed SCP '+prop)
    require(get(tree,cp,'reg','x').startswith('0 10500000 0 180000 0 10724000 0 1000 ')
            and get(tree,cp,'interrupt-names')=='ipc0 ipc1 mbox0 mbox1 mbox2 mbox3 mbox4'
            and get(live,'/reserved-memory/mblock-20-SCP-reserved','reg','x')=='0 9fa00000 0 500000',
            'unknown sensor co-processor layout')
    for prop,expected in [('size','0 500000'), ('alignment','0 1000000'),
                          ('alloc-ranges','0 50000000 0 40000000')]:
        require(get(tree,share,prop,'x')==get(live,share,prop,'x')==expected, 'SCP share '+prop)


def verify_pmu(tree, live, get, require):
    orig='/i2c5@11F00000'
    bus='/chopin-iic5@11f00000'
    infra=get(tree,get(tree,'/__symbols__','infracfg_ao'),'phandle','u')
    gate=get(tree,get(tree,'/__symbols__','imp_iic_wrap_n'),'phandle','u')
    require(get(tree,orig,'status')=='reserved' and get(tree,bus,'status')=='okay'
            and get(tree,bus,'reg','x')==get(live,orig,'reg','x')=='0 11f00000 0 1000 0 11000500 0 80'
            and get(tree,bus,'interrupts','u')==get(live,orig,'interrupts','u')=='0 117 4'
            and get(tree,bus,'clocks','u')==f'{gate} 1 {infra} 10'
            and get(tree,bus,'clock-frequency','u')=='400000'
            and get(tree,'/pinctrl/chopin-iic5/pins','pinmux','x')=='ca01 cb01'
            and get(tree,bus+'/pmu@34','reg','x')==get(live,orig+'/subpmic@34','reg','x')=='34',
            'unexpected MT6360 bus')


def verify_goodix(tree, live, get, require):
    """Do not infer VFP from the unmerged base DT, which routes it differently."""
    spi='/spi1@11010000'
    fp=spi+'/fingerprint@0'
    vfp='/mt6360_ldo_dts/ldo1'
    ctl='/chopin-iic5@11f00000/vfp@64'
    for t in (live,tree):
        require(get(t,spi,'reg','x')=='0 11010000 0 100' and
                get(t,spi,'mediatek,pad-select','u')=='0' and
                get(t,fp,'compatible')=='goodix,goodix-fp' and
                get(t,fp,'status')=='okay' and get(t,fp,'spi-max-frequency','u')=='8000000' and
                get(t,fp,'vfp-supply','x')==get(t,vfp,'phandle','x') and
                get(t,vfp,'regulator-name')=='VFP' and
                get(t,vfp,'regulator-compatible')=='LDO1' and
                int(get(t,vfp,'regulator-min-microvolt','u'))<=3300000<=
                int(get(t,vfp,'regulator-max-microvolt','u')) and
                get(t,'/fingerprint','interrupts','u')=='15 1 15 0' and
                get(t,'/pinctrl/state_eint_init/pins_cmd_dat','pinmux','x')=='f00' and
                get(t,'/pinctrl/state_eint_init/pins_cmd_dat','bias-pull-up','u')=='102' and
                get(t,'/pinctrl/state_reset_high/pins_cmd_dat','pinmux','x')=='e00' and
                get(t,'/pinctrl/state_reset_low/pins_cmd_dat','pinmux','x')=='e00' and
                get(t,'/pinctrl/state_spi_cs/pins_cmd_dat','pinmux','x')=='9d01',
                'unsupported Goodix wiring or VFP regulator')
    infra=get(tree,get(tree,'/__symbols__','infracfg_ao'),'phandle','u')
    gpio=get(tree,'/pinctrl','phandle','u')
    require(get(tree,spi,'status')=='reserved' and
            get(tree,ctl,'compatible')=='xiaomi,chopin-goodix-controls' and
            get(tree,ctl,'reg','x')=='64' and
            get(tree,ctl,'xiaomi,pmu','u')==get(tree,'/chopin-iic5@11f00000/pmu@34','phandle','u') and
            get(tree,ctl,'clocks','u')==f'{infra} 13' and
            get(tree,ctl,'interrupt-parent','u')==gpio and
            get(tree,ctl,'interrupts','u')=='15 1 15 0' and
            get(tree,ctl,'reset-gpios','u')==f'{gpio} 14 1' and
            get(tree,'/pinctrl/chopin-fp-pins/interrupt-pin','pinmux','x')=='f00' and
            get(tree,'/pinctrl/chopin-fp-pins/interrupt-pin','bias-pull-up','u')=='102' and
            get(tree,'/pinctrl/chopin-fp-pins/pins','pinmux','x')=='9c01 9d01 9e01 9f01',
            'unexpected side fingerprint controls')
