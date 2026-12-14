"""Verify patched Gen4m & Connfem flexible arrays and cfg80211 disconnect guards."""
from pathlib import Path
import hashlib
import os
import subprocess
import sys
import tarfile
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools'))
from wlan import DIGEST

archive = Path(os.environ['CHOPIN_WLAN_TAR'])
if hashlib.sha256(archive.read_bytes()).hexdigest() != DIGEST:
    raise RuntimeError('wrong driver source')

conn = 'drivers/misc/mediatek/connectivity/'
files = [
    conn + 'connfem/include/connfem_container.h',
    conn + 'wlan_drv_gen4m/include/mgmt/p2p_dev.h',
    conn + 'wlan_drv_gen4m/include/mgmt/p2p_role.h',
    conn + 'wlan_drv_gen4m/include/mgmt/rlm_domain.h',
    conn + 'wlan_drv_gen4m/include/nic/p2p_mac.h',
    conn + 'wlan_drv_gen4m/include/nic/mac.h',
    conn + 'wlan_drv_gen4m/include/nic_cmd_event.h',
    conn + 'wlan_drv_gen4m/include/mgmt/he_ie.h',
    conn + 'wlan_drv_gen4m/include/mgmt/eht_ie.h',
    conn + 'wlan_drv_gen4m/os/linux/gl_vendor.c',
    conn + 'wlan_drv_gen4m/os/linux/gl_p2p_kal.c',
    conn + 'wlan_drv_gen4m/os/linux/gl_kal.c',
    conn + 'wlan_drv_gen4m/os/linux/gl_init.c',
    conn + 'wlan_drv_gen4m/mgmt/p2p_role_fsm.c',
    conn + 'wlan_drv_gen4m/mgmt/rlm_domain.c',
]

with tempfile.TemporaryDirectory() as td:
    work = Path(td)
    with tarfile.open(archive) as tar:
        for name in files:
            tar.extract(name, work, filter='data')
    for name in files:
        subprocess.run(
            ['git', 'apply', '--include=' + name, root / 'patches/chopin-wlan.patch'],
            cwd=work,
            check=True,
        )

    def text(rel):
        return (work / conn / rel).read_text()

    # Check true C99 flexible arrays (no [0] or [1] fake flex arrays on fixed targets)
    assert 'char buffer[];' in text('connfem/include/connfem_container.h')
    assert text('wlan_drv_gen4m/include/mgmt/p2p_dev.h').count('struct RF_CHANNEL_INFO arChannelListInfo[];') == 2
    assert 'uint8_t aucBuffer[];\t/* Header & Body & Extra IEs are put here. */' in text('wlan_drv_gen4m/include/mgmt/p2p_role.h')
    assert 'uint8_t aucIEBuf[];' in text('wlan_drv_gen4m/include/mgmt/p2p_role.h')
    assert 'uint8_t aucNoADesc[];' in text('wlan_drv_gen4m/include/nic/p2p_mac.h')
    assert 'uint8_t aucChannelList[];' in text('wlan_drv_gen4m/include/nic/p2p_mac.h')
    assert 'uint8_t aucChannelList[];' in text('wlan_drv_gen4m/include/nic/mac.h')
    assert 'uint8_t aucChnlList[];' in text('wlan_drv_gen4m/include/nic/mac.h')
    assert 'uint8_t      aucTbttInfoSet[];' in text('wlan_drv_gen4m/include/nic/mac.h')
    assert 'uint8_t aucCap[];' in text('wlan_drv_gen4m/include/nic/mac.h')
    assert 'uint32_t au4Buffer[];' in text('wlan_drv_gen4m/include/nic_cmd_event.h')
    assert 'struct TX_PWR_CTRL_CHANNEL_SETTING rChlSettingList[];' in text('wlan_drv_gen4m/include/mgmt/rlm_domain.h')

    # Check gl_vendor ACS count validation and clean free size
    vendor = text('wlan_drv_gen4m/os/linux/gl_vendor.c')
    assert 'if (freq_count > MAX_CHN_NUM)' in vendor
    assert 'kalMemFree(ch_list, VIR_MEM_TYPE,\n\t\t\t\tsizeof(uint32_t) * ch_list_count);' in vendor

    # Check cfg80211_disconnected interface-type guards
    for rel in ('wlan_drv_gen4m/os/linux/gl_p2p_kal.c', 'wlan_drv_gen4m/os/linux/gl_kal.c', 'wlan_drv_gen4m/os/linux/gl_init.c'):
        src = text(rel)
        assert 'NL80211_IFTYPE_STATION' in src and 'NL80211_IFTYPE_P2P_CLIENT' in src, rel

    # Compile and execute ASan+UBSan exercise of flexible-array ACS & container indexing
    c_test = work / 'flex_check.c'
    c_test.write_text(r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct cfm_container {
    unsigned int cnt;
    unsigned int entry_sz;
    char buffer[];
};

struct rf_ch {
    uint32_t band;
    uint8_t ch;
    uint8_t pad[3];
};

struct acs_req {
    uint32_t count;
    struct rf_ch channels[];
};

int main(void) {
    struct cfm_container *c = calloc(1, sizeof(*c) + 8 * 16);
    assert(c);
    c->cnt = 8;
    c->entry_sz = 16;
    for (unsigned i = 0; i < c->cnt; i++) {
        c->buffer[i * c->entry_sz] = (char)(i + 1);
        assert(c->buffer[i * c->entry_sz] == (char)(i + 1));
    }
    free(c);

    struct acs_req *req = calloc(1, sizeof(*req) + 13 * sizeof(struct rf_ch));
    assert(req);
    req->count = 13;
    for (unsigned i = 0; i < req->count; i++) {
        req->channels[i].band = (i < 5) ? 1 : 2;
        req->channels[i].ch = (uint8_t)(i + 1);
    }
    assert(req->channels[12].ch == 13);
    free(req);
    return 0;
}
""")
    subprocess.run([os.getenv('CC', 'cc'), '-O2', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(c_test), '-o', str(work / 'flex_check')], check=True)
    subprocess.run([str(work / 'flex_check')], check=True)

print('Gen4m/Connfem flexible arrays and cfg80211 iftype guards OK')
