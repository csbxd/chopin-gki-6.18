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
