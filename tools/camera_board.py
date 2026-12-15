"""Cross-check K10A camera resources in both the device and the final DTBO."""

SENSORS=(
    ('ov64b40sunny','main',2,'camera_main',0x10,145,149,1,1,2),
    ('ov16a1qofilm','front',4,'camera_sub',0x10,131,137,1,0,3),
    ('gc02m1sunny','macro',8,'camera_main_two',0x37,130,136,2,None,2),
    ('imx355sunny','wide',8,'camera_sub_two',0x1a,144,151,2,0,2),
)
BUSES={2:('11D01000',141,1),4:('11D02000',139,2),8:('11D04000',122,3)}
RAILS={1:'/i2c7@11D03000',2:'/i2c9@11CB1000'}
CALIBRATION=(0x51,0x51,0x52,0x50)


def verify_camera(tree,live,get,require):
    key='/chopin-camera-id'
    stock='/kd_camera_hw1@1a004000'
    rail=lambda bank,line: f'{RAILS[bank]}/willsemi,ldo@28/on,wl2866d{bank}@{line}'
    def ph(t,node):
        return get(t,node,'phandle','u')
    reg='/pwrap@10026000/mt6359-pmic'
    for t in (live,tree):
        for node,expected in [
            ('/scpsys@10001000','0 10001000 0 1000 0 10006000 0 1000 0 10000000 0 1000'),
            ('/infracfg_ao@10001000','0 10001000 0 1000'),
            ('/camsys@1a000000','0 1a000000 0 10000'),
            ('/apmixed@1000c000','0 1000c000 0 e00')]:
            require(get(t,node,'reg','x')==expected,'unexpected camera resource '+node)
        for idx in range(1,9):
            addr=0x1a003000+idx*4096
            node=f'/seninf{idx}@{addr:x}'
            require(get(t,node,'reg','x')==f'0 {addr:x} 0 1000' and
                    get(t,node,'compatible')==f'mediatek,seninf{idx}',
                    'sensor interface bank mismatch')
        display=ph(t,rail(2,1))
        for panel in ('panel1@0','panel2@1'):
            require(get(t,'/dsi@1400e000/'+panel,'dvdd-supply','u')==display,
                    'unverified display DVDD path')
        for idx,(addr,gpio,_) in BUSES.items():
            p=f'/i2c{idx}@{addr}'
            require(get(t,p,'reg','x').split()[:4]==['0',addr.lower(),'0','1000'] and
                    get(t,p,'ch_offset_default','u')=='256' and
                    get(t,p,'ch_offset_ccu','u')=='512' and
                    get(t,p,'clock-frequency','u')=='400000' and
                    get(t,p,'scl-gpio-id','u')==str(gpio) and
                    get(t,p,'sda-gpio-id','u')==str(gpio+1),'unexpected camera bus '+p)
        for bank,bus in RAILS.items():
            ldo=bus+'/willsemi,ldo@28'
            require(get(t,ldo,'reg','x')=='28' and
                    get(t,ldo,'compatible')=='willsemi,wl2866d'+str(bank) and
                    get(t,ldo,'index','u')==str(bank-1),'unexpected camera power device')
        for i,(sensor,_,bus,client,addr,rst,mck,bank,dig,ana) in enumerate(SENSORS):
            p=f'/i2c{bus}@{BUSES[bus][0]}/{client}@{addr:x}'
            addr_cal=CALIBRATION[i]
            cal=f'/i2c{bus}@{BUSES[bus][0]}/camera_eeprom{i}@{addr_cal:x}'
            require(get(t,cal,'reg','x')==f'{addr_cal:x}' and
                    get(t,cal,'compatible')=='mediatek,camera_eeprom' and
                    get(t,cal,'status')=='okay','wrong stock calibration route')
            require(get(t,p,'reg','x')==f'{addr:x}' and
                    get(t,p,'compatible')=='mediatek,'+client and
                    get(t,stock,f'cam{i}_enable_sensor')==sensor+'_mipi_raw',
                    'unexpected sensor '+sensor)
            require(get(t,stock,f'cam{i}_vcamio-supply','u')==
                    ph(t,reg+'/mt6359regulator/ldo_vcamio'),'unexpected IO rail')
            for suffix,line in [('vcama',ana),('vcamd',dig)]:
                if line is None:
                    continue
                supply=get(t,stock,f'cam{i}_{suffix}-supply','u')
                require(supply==ph(t,rail(bank,line)) and supply!=display,
                        'invalid sensor supply '+sensor)
            for j in range(2):
                require(get(t,f'/pinctrl/cam{i}@{j}/pins_cmd_dat','pinmux','u')==str(rst<<8),
                        'reset pin mismatch')
            require(get(t,f'/pinctrl/camera_pins_cam{i}_mclk_4ma/pins_cmd_dat','pinmux','u')==
                    str((mck<<8)+1),'MCLK pin mismatch')
            if i<2:
                for ma in (4,8):
                    group=f'/pinctrl/camera_pins_cam{i}_mclk_{ma}ma/pins_cmd_dat'
                    require(get(t,group,'pinmux','u')==str((mck<<8)+1) and
                            get(t,group,'drive-strength','u')==str(ma//2-1),'stock MCLK drive')
        require(get(t,'/pinctrl/cam2@3/pins_cmd_dat','pinmux','x')=='9300',
                'unexpected macro power pin')
    wrap=ph(tree,'/imp_iic_wrap_s@11d05000')
    for idx,(addr,gpio,gate) in BUSES.items():
        p=f'/i2c{idx}@{addr}'
        require(get(tree,p,'compatible')=='xiaomi,chopin-camera-iic-ap' and
                get(tree,p,'clocks','u')==f'{wrap} {gate}' and
                get(tree,f'/pinctrl/chopin-iic{idx}/pins','pinmux','u')==
                f'{(gpio<<8)+1} {((gpio+1)<<8)+1}','AP camera adapter mismatch')
    vio=reg+'/regulators/ldo_vcamio'
    require(get(tree,key,'io-supply','u')==ph(tree,vio) and
            get(tree,vio,'regulator-name')=='vcamio' and
            get(tree,key,'xiaomi,top','u')==ph(tree,'/topckgen@10000000'),
            'camera controller supplies')
    ldos=[]
    for bank,bus in RAILS.items():
        node=bus+'/i2c-bus/regulator@28'
        require(get(tree,node,'reg','x')=='28' and
                get(tree,node,'compatible')=='xiaomi,k10a-wl2866d'+str(bank),
                'camera LDO client')
        ldos.append(ph(tree,node))
    pio=ph(tree,'/pinctrl')
    links=[]
    cal_links=[]
    resets=[]
    require(get(tree,key,'pinctrl-names').split()==['standby']+[s[1] for s in SENSORS]+['main8','front8'],
            'camera pin state names')
    for i,(_,state,bus,_,addr,rst,mck,*_) in enumerate(SENSORS):
        path=f'/i2c{bus}@{BUSES[bus][0]}/i2c-bus/sensor@{addr:x}'
        pins=f'/pinctrl/chopin-cam{i}-mck'
        require(get(tree,pins+'/pins','drive-strength','u')=='4','MCLK default drive')
        if i<2:
            require(get(tree,pins+'8/pins','pinmux','u')==str((mck<<8)+1) and
                    get(tree,pins+'8/pins','drive-strength','u')=='8' and
                    get(tree,key,f'pinctrl-{i+5}','u')==ph(tree,pins+'8'),'MCLK 8 mA drive')
        require(get(tree,path,'reg','x')==f'{addr:x}' and
                get(tree,pins+'/pins','pinmux','u')==str((mck<<8)+1) and
                get(tree,key,f'pinctrl-{i+1}','u')==ph(tree,pins) and
                get(tree,key,'pinctrl-names').split()[i+1]==state,'camera mux order')
        links.append(ph(tree,path))
        cal=path.rsplit('/',1)[0]+f'/eeprom@{CALIBRATION[i]:x}'
        require(get(tree,cal,'compatible')=='xiaomi,k10a-cal' and
                get(tree,cal,'reg','x')==f'{CALIBRATION[i]:x}','wrong calibration device')
        cal_links.append(ph(tree,cal))
        resets.append(f'{pio} {rst} 1')
    require(get(tree,key,'xiaomi,sensors','u')==' '.join(links) and
            get(tree,key,'xiaomi,calibration','u')==' '.join(cal_links) and
            get(tree,key,'xiaomi,regulators','u')==' '.join(ldos) and
            get(tree,key,'reset-gpios','u')==' '.join(resets) and
            get(tree,key,'macro-enable-gpios','u')==f'{pio} 147 0','camera device order')
