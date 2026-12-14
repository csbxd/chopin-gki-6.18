"""Verify the two MT6893 reservation references and connectivity power rails."""
import subprocess

def verify_wifi(tree, live, get, require):
    con = '/consys@18000000'
    wifi = '/wifi@18000000'
    pmic = '/pwrap@10026000/mt6359-pmic'
    def names(node):
        return subprocess.check_output(['fdtget','-p',tree,node],text=True).split()
    def handle(owner, prop, target):
        value = get(tree,target,'phandle','x')
        require(value not in ('0','ffffffff') and get(tree,owner,prop,'x')==value,
                'invalid link to '+target)
    require('xiaomi,chopin-wlan' in names(con) and
            'xiaomi,chopin-wlan-rails-only' in names(pmic), 'Wi-Fi opt-in missing')
    require(get(tree,con,'compatible')=='mediatek,mt6893-consys' and
            get(tree,wifi,'compatible')=='mediatek,wifi' and
            get(tree,wifi,'flavor_bin')=='a','unexpected radio')
    require(get(tree,con,'reg','x')==get(live,con,'reg','x') and
            len(get(tree,con,'reg','x').split())==64 and
            get(tree,wifi,'reg','x')=='0 18000000 0 700000' and
            get(tree,wifi,'interrupts','x')=='0 177 4 0 17a 4','radio resources')
    require('clocks' not in names(con) and 'clock-names' not in names(con),
            'unexpected downstream clock provider')
    for node,region,size in [(wifi,'wifi','0 f20000'), (con,'consys','0 450000')]:
        pool = '/reserved-memory/'+region+'-reserve-memory'
        handle(node,'memory-region',pool)
        require('no-map' in names(pool) and get(tree,pool,'size','x')==size,
                'unexpected memory for '+region)
        for prop in ('alignment','alloc-ranges'):
            require(get(tree,pool,prop,'x')==get(live,pool,prop,'x'), 'changed '+prop)
    handle(con,'pmic',pmic)
    for rail in ('vcn13','vcn18','vcn33_1_bt','vcn33_1_wifi','vcn33_2_wifi'):
        target=pmic+'/regulators/ldo_'+rail
        handle(con,rail+'-supply',target)
        for prop in ('regulator-min-microvolt','regulator-max-microvolt'):
            require(get(tree,target,prop,'u')==get(live,pmic+'/mt6359regulator/ldo_'+rail,prop,'u'),
                    'unexpected voltage constraint '+rail)
