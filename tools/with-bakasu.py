"""Run Kleaf with a pinned in-tree BakaSU, without changing the upstream checkout."""
import io
import os
from pathlib import Path
import subprocess
import sys
import tarfile
from contextlib import nullcontext
from board import stage_board
from wlan import stage_wlan
from guest_modules import stage_guests
import shutil

sha = "ee6f4c6d95aceb355856382e933b796e32df47d1"
src = Path(sys.argv[1]).absolute()
if not src.exists():
    subprocess.run(["git","clone","https://github.com/Baka-SU/BakaSU.git",src],check=True)
def git(*args):
    return subprocess.check_output(["git","-C",src,*args])

if git("rev-parse", sha).decode().strip() != sha or int(git("rev-list","--count",sha)) != 4608:
    sys.exit("Expected the complete pinned BakaSU history")

common=Path("common").resolve()
drivers=common/"drivers"
config=drivers/"Kconfig"
make=drivers/"Makefile"
saved={p:p.read_bytes() for p in (config,make)}
# Treat the archive as source. Kleaf sandbox doesn't have the git object store.
base=drivers/"chopin_ksu"
base.mkdir()
try:
    with tarfile.open(fileobj=io.BytesIO(git("archive",sha,"kernel","uapi"))) as arc:
        arc.extractall(base,filter="data")
    sub=base.relative_to(common)/"kernel"
    kbuild=base/"kernel/Kbuild"
    s=kbuild.read_text()
    s=s[:s.index("LOCAL_GIT_EXISTS :=")]+f"""KSU_LOCAL_VERSION := 4608
KSU_VERSION := 35308
KSU_TAG_NAME := v4.2.0-rc3
KSU_COMMIT_SHA := {sha[:8]}
KSU_BRANCH_NAME := pinned

"""+s[s.index("# call subst to process placeholders"):]
    kbuild.write_text(s)
    try:
        with config.open("a") as out: print(f'\nsource "{sub}/Kconfig"', file=out)
        with make.open("a") as out: print(f'\nobj-$(CONFIG_KSU) += {sub.relative_to("drivers")}/',file=out)
        with stage_board(common) if os.getenv("VARIANT") in ("board", "trial", "chopin") else nullcontext():
            with stage_wlan(common), stage_guests(common):
                rc=subprocess.run(sys.argv[2:]).returncode
    finally:
        for path,content in saved.items(): path.write_bytes(content)
    sys.exit(rc)
finally:
    shutil.rmtree(base)
