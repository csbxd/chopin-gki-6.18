"""Offline integration checks for pinned projects, required config and module CRCs."""
from argparse import ArgumentParser
from pathlib import Path
import json
import xml.etree.ElementTree as ET

base = Path(__file__).resolve().parents[1]
parser = ArgumentParser()
parser.add_argument("candidate", type=Path, help="board dist directory")
parser.add_argument("reference", type=Path, help="base dist directory")
opt = parser.parse_args()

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
for config in ["chopin_defconfig", "board.config"]:
    required.update(x for x in (base / "chopin" / config).read_text().splitlines()
                    if x.startswith("CONFIG_") or x.startswith("# CONFIG_"))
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
print(json.dumps(report,indent=2))
