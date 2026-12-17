"""Run Kleaf with pinned upstream official KernelSU (tiann/KernelSU)."""
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
from contextlib import nullcontext
from board import stage_board
from wlan import stage_wlan
from guest_modules import stage_guests

SHA = "6f02d30148555d8bed2ac4a2da8e8063013bfa59"
KSU_VERSION = 33207
src = Path(sys.argv[1]).absolute()
if not src.exists():
    subprocess.run(["git", "clone", "--depth=200", "https://github.com/tiann/KernelSU.git", src], check=True)

def git(*args):
    return subprocess.check_output(["git", "-C", src, *args])

full_sha = git("rev-parse", "HEAD").decode().strip()
if not full_sha.startswith(SHA):
    full_sha = git("rev-parse", SHA).decode().strip()

common = Path("common").resolve()
drivers = common / "drivers"
config = drivers / "Kconfig"
make = drivers / "Makefile"
saved = {p: p.read_bytes() for p in (config, make)}

base = drivers / "chopin_ksu"
base.mkdir()
try:
    with tarfile.open(fileobj=io.BytesIO(git("archive", full_sha, "kernel", "uapi"))) as arc:
        arc.extractall(base, filter="data")
    sub = base.relative_to(common) / "kernel"
    kbuild = base / "kernel/Kbuild"
    s = kbuild.read_text()
    # Pin deterministic KSU_VERSION inside Kleaf sandbox (no .git dir inside sandbox)
    marker = "MDIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))"
    end_marker = "KSU_NEW_DCACHE_FLUSH :="
    assert marker in s and end_marker in s, "unexpected KernelSU Kbuild layout"
    version_block = f"""KSU_VERSION := {KSU_VERSION}
$(info -- KernelSU pinned version: $(KSU_VERSION) ({full_sha[:8]}))
ccflags-y += -DKSU_VERSION=$(KSU_VERSION)

"""
    s = s[:s.index(marker)] + version_block + s[s.index(end_marker):]
    kbuild.write_text(s)
    try:
        with config.open("a") as out:
            print(f'\nsource "{sub}/Kconfig"', file=out)
        with make.open("a") as out:
            print(f'\nobj-$(CONFIG_KSU) += {sub.relative_to("drivers")}/', file=out)
        with stage_board(common) if os.getenv("VARIANT") in ("board", "trial", "chopin") else nullcontext():
            with stage_wlan(common), stage_guests(common):
                rc = subprocess.run(sys.argv[2:]).returncode
    finally:
        for path, content in saved.items():
            path.write_bytes(content)
    sys.exit(rc)
finally:
    shutil.rmtree(base)
