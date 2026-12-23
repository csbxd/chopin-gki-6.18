"""Assemble only the modified ARM64 instruction ranges, never a vendor library."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

# File offset == virtual address for .text in this exact MT6893 build.
RANGES = ((0x33300, 0x33304), (0x33970, 0x33984), (0x339A4, 0x339D0),
          (0x33D64, 0x33D80), (0x33F68, 0x33F6C), (0x33FD0, 0x34018))
PAYLOAD = "814961a6a0d4ead3be56d078c2b1f8a7aee3e241e9fc995750b22aa664e0d8bd"


def assemble():
    with tempfile.TemporaryDirectory() as tmp:
        obj, raw = Path(tmp) / "pool.o", Path(tmp) / "text"
        subprocess.run(["llvm-mc", "-triple=aarch64-linux-android", "-filetype=obj",
                        Path(__file__).with_name("pool.S"), "-o", obj], check=True)
        subprocess.run(["llvm-objcopy", "--dump-section=.text=" + str(raw), obj], check=True)
        contents = raw.read_bytes()
    sections = {start: contents[start:end] for start, end in RANGES}
    if hashlib.sha256(b"".join(sections.values())).hexdigest() != PAYLOAD:
        raise ValueError("unexpected pool update instructions")
    return sections


if __name__ == "__main__":
    sections = assemble()
    dest = Path(sys.argv[1])
    dest.mkdir()
    for address, data in sections.items():
        (dest / str(address)).write_bytes(data)
