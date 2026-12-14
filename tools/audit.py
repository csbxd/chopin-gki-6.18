"""Offline integration checks for pinned projects, required config and module CRCs."""
from argparse import ArgumentParser
from pathlib import Path
import hashlib
import json
import xml.etree.ElementTree as ET

base = Path(__file__).resolve().parents[1]
parser = ArgumentParser()
parser.add_argument("candidate", type=Path, help="board dist directory")
parser.add_argument("reference", type=Path, help="base dist directory")
parser.add_argument("--previous", type=Path, help="also compare the previous board build")
parser.add_argument("--check-hashes", action="store_true", help="verify against Kleaf core.sha256")
profile=parser.add_mutually_exclusive_group()
profile.add_argument("--guests", action="store_true", help="also require the expanded guest profile")
profile.add_argument("--layout", action="store_true", help="require the GKI layout guest profile")
parser.add_argument("--wlan", action="store_true", help="also require the MT6893 driver profile")
parser.add_argument("--rom", action="store_true", help="verify the ROM modules")
parser.add_argument("--btif", action="store_true", help="verify Android BTIF transport")
parser.add_argument("--direct", action="store_true", help="verify retained simplefb display")
parser.add_argument("--audio", action="store_true", help="verify the MT6893 ASoC profile")
parser.add_argument("--st21", action="store_true", help="require the IIC7 NFC transport")
parser.add_argument("--haptic", action="store_true", help="require the IIC9 and AW8697 modules")
parser.add_argument("--mic", action="store_true", help="require the K10A PMIC codec")
parser.add_argument("--scp", action="store_true", help="require the K10A SCP module")
parser.add_argument("--ccf", action="store_true", help="require modular MediaTek clock support")
parser.add_argument("--pmu", action="store_true", help="require the read-only IIC5 PMU observer")
parser.add_argument("--hf", action="store_true", help="require the K10A sensor HAL transport")
opt = parser.parse_args()

def verify_dist(directory):
    sums = {name: digest for digest, name in
            (line.split() for line in (directory / 'core.sha256').read_text().splitlines())}
    for name in ('Image', 'Image.gz', 'kernel_aarch64_dot_config', 'kernel_aarch64_Module.symvers'):
        if hashlib.sha256((directory / name).read_bytes()).hexdigest() != sums.get(name):
            raise SystemExit(f'Invalid checksum for {name}')
    return sums['Image']

def symbols(directory):
    syms = {}
    for line in (directory / "kernel_aarch64_Module.symvers").read_text().splitlines():
        crc, name, *_ = line.split()
        if name in syms:
            raise SystemExit(f"duplicate symbol {name}")
        syms[name] = crc
    return syms

lock = {p: rev for _, _, rev, p in (line.split() for line in
        (base / "upstream/superproject.lock").read_text().splitlines())}
manifest = ET.parse(base / "upstream/manifest/default.xml")
trees = {item.get("path", item.get("name")): item.get("revision")
         for item in manifest.findall("project")}
if len(lock) != 58 or lock != trees:
    raise SystemExit("pinned manifest mismatch")
if manifest.find("project[@path='common']").get("upstream") != "refs/heads/android17-6.18-lts":
    raise SystemExit("wrong ACK branch")

required = set()
if opt.hf and (not opt.scp or b'xiaomi,android-sensors' not in (opt.candidate/'chopin-scp.ko').read_bytes()):
    raise SystemExit('missing Android sensor interface')
if opt.pmu and (not opt.st21 or not (opt.candidate/'chopin-pmu.ko').is_file()):
    raise SystemExit('MT6360 observer or controller missing')
if opt.ccf:
    required.add('CONFIG_COMMON_CLK_MEDIATEK=m')
    if not opt.layout or not (opt.candidate/'chopin-ccf.ko').is_file():
        raise SystemExit('expected modular MediaTek clock support')
if opt.scp:
    if not opt.rom or not (opt.candidate/'chopin-scp.ko').is_file():
        raise SystemExit('SCP needs the signed ROM module')
if opt.mic:
    required.add("CONFIG_SND_SOC_MT6359=m")
    if not opt.audio or not (opt.candidate/'snd-soc-mt6359.ko').is_file():
        raise SystemExit('MT6359 codec or AFE missing')
if opt.haptic:
    from guest_modules import MOTOR_MODULES
    if not opt.st21 or not all((opt.candidate/Path(k).name).is_file() for k in MOTOR_MODULES):
        raise SystemExit("haptic candidate missing its modules or IIC7 profile")
if opt.st21:
    from guest_modules import ST21_MODULES
    required.add("CONFIG_I2C_MT65XX=m")
    if not opt.audio or not all((opt.candidate/Path(k).name).is_file() for k in ST21_MODULES):
        raise SystemExit("ST21 candidate missing its modules or audio profile")
if opt.btif:
    required.update(('CONFIG_MTK_BTIF=m','CONFIG_UHID=y','CONFIG_BT=m'))
if opt.audio:
    required.update(('CONFIG_SND_SOC_MT8192=m','CONFIG_SND_SOC_CS35L41_I2C=m',
                     'CONFIG_SND_SOC_MEDIATEK=m','CONFIG_FW_CS_DSP=m','CONFIG_SND_SOC_WM_ADSP=m'))
configs=["chopin_defconfig", "board.config"]
if opt.rom:
    configs.append("rom.config")
if opt.guests:
    configs.append("guests.config")
if opt.layout:
    configs.append("guest-layout.config")
if opt.wlan:
    configs.append("wlan.config")
for config in configs:
    required.update(x for x in (base / "chopin" / config).read_text().splitlines()
                    if x.startswith("CONFIG_") or x.startswith("# CONFIG_"))
if opt.layout:
    required.difference_update(("CONFIG_CGROUP_DEVICE=y","CONFIG_BRIDGE_NETFILTER=y"))
    if opt.wlan:
        required.difference_update(("CONFIG_RFKILL=y","CONFIG_CFG80211=y"))
        required.update(("CONFIG_RFKILL=m","CONFIG_CFG80211=m"))
if opt.direct:
    required.difference_update(('CONFIG_DRM_SIMPLEDRM=y','CONFIG_DRM_FBDEV_EMULATION=y',
                                'CONFIG_DRM_CLIENT_DEFAULT_FBDEV=y'))
    required.update(('# CONFIG_DRM_SIMPLEDRM is not set','CONFIG_FB=y','CONFIG_FB_SIMPLE=y'))
required.update({"CONFIG_KSU=y","CONFIG_KSU_TRACEPOINT_HOOK=y",
                 "# CONFIG_KSU_DEBUG is not set","CONFIG_ARM64_4K_PAGES=y",
                 "CONFIG_ANDROID_BINDER_IPC=y","CONFIG_ANDROID_BINDERFS=y",
                 "CONFIG_TRIM_UNUSED_KSYMS=y","CONFIG_CFI=y"})
actual = set((opt.candidate / "kernel_aarch64_dot_config").read_text().splitlines())
if required - actual:
    raise SystemExit("missing config: " + str(sorted(required - actual)))
ref, board = symbols(opt.reference), symbols(opt.candidate)
changes = sum(ref[s] != board[s] for s in ref.keys() & board.keys())
report = dict(ack_commit=lock["common"], pinned_projects=len(trees),
              checked_config=len(required), reference_symbols=len(ref),
              board_symbols=len(board), crc_changes=changes,
              added=len(board.keys()-ref.keys()), dropped=len(ref.keys()-board.keys()))
if opt.check_hashes:
    report.update(image_sha256=verify_dist(opt.candidate), base_sha256=verify_dist(opt.reference))
if opt.previous:
    prior = symbols(opt.previous)
    report['previous_board'] = dict(
        symbols=len(prior), added=len(board.keys()-prior.keys()),
        dropped=len(prior.keys()-board.keys()),
        crc_changes=sum(prior[s] != board[s] for s in prior.keys() & board.keys()))
    if opt.check_hashes:
        report['previous_board']['image_sha256'] = verify_dist(opt.previous)
print(json.dumps(report,indent=2))
