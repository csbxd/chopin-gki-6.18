"""Compare three locally generated boot images. No device access."""
import hashlib
from pathlib import Path
import struct
import subprocess as sp
import sys
import tempfile

def run(*args):
    return sp.check_output(args)

def check(condition, message):
    if not condition:
        raise SystemExit(message)

images = Path(sys.argv[1])
table = Path(sys.argv[2]).read_bytes()
size, offset = struct.unpack_from(">2I", table, 32)
check(offset + size <= len(table), "Invalid DTBO")
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    overlay = tmp / "vendor.dtbo"
    overlay.write_bytes(table[offset:offset+size])
    for mode in ("control", "tee", "watchdog"):
        image = images / mode / "boot.img"
        out = tmp / mode
        header = run(sys.executable, "local/host/system/tools/mkbootimg/unpack_bootimg.py",
                     "--boot_img", image, "--out", out)
        header = [line for line in header.splitlines() if not line.startswith(b"dtb size:")]
        payload = (header, *(hashlib.sha256((out / part).read_bytes()).digest()
                             for part in ["kernel", "ramdisk"]))
        if mode == "control":
            reference = payload
            trees = {}
        else:
            check(payload == reference, "Header or payload mismatch")
        # Compare the template and the simulated vendor-merged trees. Removing
        # just the expected edits must recover the exact sorted reference DTS.
        run("fdtoverlay", "-i", out/"dtb", "-o", out/"combined", overlay)
        for name in ("dtb", "combined"):
            tree = out/name
            if mode == "tee":
                check(set(run("fdtget","-l",tree,"/firmware").split()) == {b"optee"},
                      "Unexpected firmware subnode")
                check(not run("fdtget","-p",tree,"/firmware").strip(), "Firmware properties")
                check(set(run("fdtget","-p",tree,"/firmware/optee").split()) ==
                      {b"method", b"compatible"}, "Unexpected OP-TEE properties")
                check(not run("fdtget","-l",tree,"/firmware/optee").strip(), "OP-TEE children")
                run("fdtput","-r",tree,"/firmware")
            elif mode == "watchdog":
                path = "/toprgu@10007000"
                run("fdtput","-t","s",tree,path,"compatible","mediatek,toprgu")
                run("fdtput","-d",tree,path,"status")
            text = run("dtc","-s","-q","-I","dtb","-O","dts",tree)
            if mode == "control":
                trees[name] = text
            else:
                check(text == trees[name], "Unexpected " + mode + " tree diff in " + name)
        print(mode, "PASS")
