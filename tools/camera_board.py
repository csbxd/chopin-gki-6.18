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
    af_node='/i2c2@11D01000/i2c-bus/vcm@c'
    require(get(tree,af_node,'compatible')=='xiaomi,k10a-dw9800vaf' and
            get(tree,af_node,'reg','x')=='c','wrong main AF VCM device')
    require(get(tree,key,'xiaomi,sensors','u')==' '.join(links) and
            get(tree,key,'xiaomi,main-af','u')==ph(tree,af_node) and
            get(tree,key,'xiaomi,calibration','u')==' '.join(cal_links) and
            get(tree,key,'xiaomi,regulators','u')==' '.join(ldos) and
            get(tree,key,'reset-gpios','u')==' '.join(resets) and
            get(tree,key,'macro-enable-gpios','u')==f'{pio} 147 0','camera device order')


def verify_memory(tree, live, get, require, native_drm=False):
    """Check both camera DMA paths and protect the live display clients."""
    camera='/chopin-camera-id'
    old='/m4u@1f027000'
    disp='/m4u@1411a000'
    m4u='/camera-mmu@1f027000'
    common='/mdp_smi_common@1f002000'
    larb='/smi_larb13@1a001000'
    raw_a='/smi_larb16@1a00f000'
    raw_c='/smi_larb18@1a011000'
    dip_a='/smi_larb9@1502e000'
    dip_b='/smi_larb11@1582e000'
    even='/smi_larb2@1f003000'
    odd='/smi_larb3@1f004000'
    mdp_larbs=[larb,raw_a,raw_c,dip_a,even,odd]+(['/smi_larb4@1602e000','/smi_larb8@17810000'] if native_drm else [])
    mmu0='/camera-mmu@1411a000'
    smi0='/smi_common@1411f000'
    larb14='/smi_larb14@1a002000'
    raw_b='/smi_larb17@1a010000'
    ipe_larb='/smi_larb20@1b00f000'
    display_side=(['/smi_larb0@14118000','/smi_larb1@14119000','/smi_larb5@1600d000','/smi_larb7@17010000'] if native_drm else [])+[larb14,raw_b,dip_b,ipe_larb]
    def ph(t,node):
        return get(t,node,'phandle','u')
    for t in (live,tree):
        for path,addr in [(old,'1f027000'),(disp,'1411a000'),(common,'1f002000'),
                          ('/dispsys_config@14116000','14116000'),('/smi_common@1411f000','1411f000'),
                          (larb,'1a001000'),('/mdpsys_config@1f000000','1f000000')]:
            require(get(t,path,'reg','x')=='0 '+addr+' 0 1000','memory resource '+path)
        require(get(t,old,'compatible')=='mediatek,iommu_v0' and
                get(t,old,'interrupts','u')=='0 498 4' and
                get(t,old,'cell-index','u')=='1' and
                get(t,old,'clock-names')=='mdp-smi2-ck power' and
                get(t,larb,'mediatek,larb-id','u')=='13' and
                get(t,old,'mediatek,larbs','u').split().count(ph(t,larb))==1 and
                get(t,common,'mediatek,smi-id','u')=='22','stock MDP bus mismatch')
        require(get(t,disp,'compatible')=='mediatek,iommu_v0' and
                get(t,disp,'interrupts','u')=='0 300 4' and
                ph(t,larb) not in get(t,disp,'mediatek,larbs','u').split(),
                'display uses selected camera port')
        for route,num,base in [(raw_a,16,'1a00f000'),(raw_c,18,'1a011000'),
                               (even,2,'1f003000'),(odd,3,'1f004000'),
                               (larb14,14,'1a002000'),(raw_b,17,'1a010000'),
                               (dip_a,9,'1502e000'),(dip_b,11,'1582e000'),
                               (ipe_larb,20,'1b00f000')]:
            owner,other=(disp,old) if route in display_side else (old,disp)
            require(get(t,route,'reg','x')==f'0 {base} 0 1000' and
                    get(t,route,'mediatek,larb-id','u')==str(num) and
                    get(t,route,'mediatek,smi-id','u')==str(num) and
                    get(t,owner,'mediatek,larbs','u').split().count(ph(t,route))==1 and
                    ph(t,route) not in get(t,other,'mediatek,larbs','u').split(),
                    'RAW camera memory route')
        for i,base in enumerate((0x15020000,0x15820000)):
            name='imgsys2' if i else 'imgsys'
            cg=f'/{name}_config@{base:x}'
            dip=f'/dip_{"ab"[i]}0@{base+0x1000:x}'
            require(get(t,cg,'reg','x')==f'0 {base:x} 0 1000' and
                    get(t,cg,'compatible')==f'mediatek,{name} syscon' and
                    get(t,dip,'reg','x')==f'0 {base+0x1000:x} 0 c000' and
                    get(t,dip,'compatible')==f'mediatek,dip{i+1}' and
                    get(t,dip,'interrupts','u')==f'0 {344+7*i} 4','DIP register resources')
        require(get(t,'/ipesys_config@1b000000','reg','x')=='0 1b000000 0 1000' and
                get(t,'/ipesys_config@1b000000','compatible')=='mediatek,ipesys_config syscon' and
                get(t,'/rsc@1b003000','reg','x')=='0 1b003000 0 1000' and
                get(t,'/rsc@1b003000','compatible')=='mediatek,rsc' and
                get(t,'/rsc@1b003000','interrupts','u')=='0 358 4','IPE RSC register resources')
        require(get(t,'/mss@15012000','reg','x')=='0 15012000 0 1000' and
                get(t,'/mss@15012000','compatible')=='mediatek,mss' and
                get(t,'/mss@15012000','interrupts','u')=='0 349 4' and
                get(t,'/msf@15010000','reg','x')=='0 15010000 0 1000' and
                get(t,'/msf@15010000','compatible')=='mediatek,msf' and
                get(t,'/msf@15010000','interrupts','u')=='0 346 4' and
                get(t,'/msf@15010000','clock-names')=='MFB_CG_IMG1_LARB9 MFB_CG_IMG1_MSS MFB_CG_IMG1_MFB',
                'IMGSYS1 MFB MSS/MSF register resources')
        if not native_drm or t is live:
            for i in range(2):
                addr=f'1411{8+i}000'
                scan=f'/smi_larb{i}@{addr}'
                require(get(t,scan,'reg','x')==f'0 {addr} 0 1000' and
                        get(t,scan,'compatible')==f'mediatek,smi_larb{i} mediatek,smi_larb' and
                        get(t,scan,'mediatek,larb-id','u')==str(i) and
                        get(t,scan,'clock-names')=='scp-dis' and
                        get(t,disp,'mediatek,larbs','u').split().count(ph(t,scan))==1,
                        'scanout client modified')
        for index,unit in enumerate('abc'):
            base=0x1a030000+index*0x20000
            n=index+1
            outer=f'/cam{n}@{base:x}'
            inner=f'/cam{n}_inner@{base+0x8000:x}'
            gate=f'/camsys_raw{unit}@{base+0x1f000:x}'
            require(get(t,outer,'reg','x')==f'0 {base:x} 0 8000' and
                    get(t,outer,'compatible')==f'mediatek,cam{n}' and
                    get(t,outer,'interrupts','u')==f'0 {318+index} 4' and
                    get(t,inner,'reg','x')==f'0 {base+0x8000:x} 0 8000' and
                    get(t,inner,'compatible')==f'mediatek,cam{n}_inner' and
                    get(t,gate,'reg','x')==f'0 {base+0x1f000:x} 0 1000' and
                    get(t,gate,'compatible')==f'mediatek,camsys_raw{unit} syscon',
                    'unrecognized RAW ISP island '+unit)
        for i,irq in enumerate([323,324,325,326,327,328,332,333]):
            addr=0x1a090000+i*0x1000
            node=f'/camsv{i+1}@{addr:x}'
            require(get(t,node,'compatible')==f'mediatek,camsv{i+1}' and
                    get(t,node,'reg','x')==f'0 {addr:x} 0 1000' and
                    get(t,node,'interrupts','u')==f'0 {irq} 4','camera video node mismatch')
    for key in ('mediatek,larbs','clocks','clock-names','cell-index'):
        fmt='s' if key=='clock-names' else 'u'
        require(get(tree,disp,key,fmt)==get(live,disp,key,fmt),'display resource modified')
    require(get(live,common,'clock-names')=='scp-mdp mdp-smi1 mdp-smi2' and
            get(live,dip_a,'clock-names')=='scp-isp img1-larb9' and
            get(live,dip_b,'clock-names')=='scp-isp2 img2-larb11' and
            get(live,ipe_larb,'clock-names')=='scp-ipe ipe-subcom ipe-larb20' and
            get(live,smi0,'clock-names')=='scp-dis mm-comm mm-gals mm-infra mm-iommu' and
            get(live,larb14,'clock-names')=='scp-cam cam-larb14' and
            get(live,raw_b,'clock-names')=='scp-cam-rawb cam-rawb-larb' and
            get(live,larb,'clock-names')=='scp-cam cam-larb13','stock clock topology')
    require(get(tree,disp,'status')=='disabled' and
            get(tree,mmu0,'reg','x')=='0 1411a000 0 1000' and
            get(tree,mmu0,'interrupts','u')=='0 300 4' and
            get(tree,mmu0,'interrupt-parent','u')==ph(tree,'/interrupt-controller') and
            get(tree,mmu0,'#iommu-cells','u')=='1' and
            get(tree,mmu0,'mediatek,larbs','u')==' '.join(ph(tree,k) for k in display_side) and
            all(get(tree,k,'mediatek,smi','u')==ph(tree,smi0) for k in display_side),
            'camera M4U0 topology')
    require(get(tree,old,'status')=='disabled' and
            get(tree,m4u,'reg','x')=='0 1f027000 0 1000' and
            get(tree,m4u,'interrupts','u')=='0 498 4' and
            get(tree,m4u,'interrupt-parent','u')==ph(tree,'/interrupt-controller') and
            get(tree,m4u,'#iommu-cells','u')=='1' and
            get(tree,m4u,'mediatek,larbs','u')==' '.join(ph(tree,k) for k in mdp_larbs) and
            all(get(tree,k,'mediatek,smi','u')==ph(tree,common) for k in mdp_larbs),'M4U topology')
    require(get(tree,camera,'#clock-cells','u')=='1','camera clock identifier width')
    ccu='/ccu@1a101000'
    for t in (live,tree):
        require(get(t,ccu,'reg','x')=='0 1a101000 0 1000' and
                get(t,ccu,'compatible')=='mediatek,ccu' and
                get(t,ccu,'interrupts','u')=='0 329 4' and
                get(t,ccu,'clock-names')=='CCU_CLK_CAM_CCU CCU_CLK_TOP_MUX CAM_PWR MDP_PWR',
                'wrong camera controller hardware')
    for name,controller,ports in (('ddr',m4u,[425,426]),('ctrl',mmu0,[452,453])):
        path=camera+'/ccu-'+name+'-dma'
        require(get(tree,path,'compatible')=='xiaomi,k10a-ccu-'+name and
                get(tree,path,'iommus','u')==' '.join(ph(tree,controller)+' '+str(p) for p in ports),
                'CCU dedicated DMA region '+name)
    irqs=[318,319,320,323,324,325,326,327,328,332,333,329,358]
    names=['cam1','cam2','cam3']+[f'camsv{i}' for i in range(1,9)]+['ccu','rsc']
    require(get(tree,camera,'interrupts','u')==' '.join(f'0 {i} 4' for i in irqs)
            and get(tree,camera,'interrupt-parent','u')==ph(tree,'/interrupt-controller')
            and get(tree,camera,'interrupt-names')==' '.join(names),'ISP interrupt topology')
    for child,suffix,ports in [
            ('mdp-even-dma','mdp-even',[64,65,66,67]),
            ('mdp-odd-dma','mdp-odd',[96,97,98,99]),
            ('dip-a-dma','dip-a',list(range(288,303))+list(range(306,314))),('dip-b-dma','dip-b',range(352,367)),
            ('ipe-rsc-dma','ipe-rsc',[644,645]),
            ('camera-dma','port416',range(416,425)),
            ('camsv-dma','camsv',range(448,452)),('raw-b-dma','raw-b',range(544,561)),
            ('raw-a-dma','raw-a',range(512,529)),('raw-c-dma','raw-c',range(576,593))]:
        path=camera+'/'+child
        controller=mmu0 if suffix in ('camsv','raw-b','dip-b','ipe-rsc') else m4u
        require(get(tree,path,'compatible')=='xiaomi,k10a-camera-'+suffix and
                get(tree,path,'iommus','u')==' '.join(ph(tree,controller)+' '+str(p) for p in ports),
                'camera IOMMU assignment '+suffix)
    h=ph(tree,camera)
    for node,compat,ids,names in [
            (m4u,'iommu-mm',[2],'bclk'), (common,'smi-common',[0,1,3,2],'apb smi gals0 gals1'),
            (even,'smi-larb',[0,1],'apb smi'),
            (odd,'smi-larb',[0,1],'apb smi'),
            (larb,'smi-larb',[4,5],'apb smi'),(raw_a,'smi-larb',[6,7],'apb smi'),
            (raw_c,'smi-larb',[8,9],'apb smi'),(raw_b,'smi-larb',[10,11],'apb smi'),
            (larb14,'smi-larb',[12,13],'apb smi'),(mmu0,'iommu-mm',[17],'bclk'),
            (dip_a,'smi-larb',[18,19],'apb smi'),(dip_b,'smi-larb',[20,21],'apb smi'),
            (ipe_larb,'smi-larb',[22,23],'apb smi'),
            (smi0,'smi-common',[14,15,16,17],'apb smi gals0 gals1')]:
        prefix='xiaomi,k10a-display-smi-common ' if node==smi0 else ''
        require(get(tree,node,'compatible')==prefix+'mediatek,mt6893-'+compat and
                get(tree,node,'clock-names')==names and
                get(tree,node,'clocks','u')==' '.join(f'{h} {idx}' for idx in ids),
                'camera clock provider for '+node)
