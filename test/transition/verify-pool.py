"""Check the MT6893 pool overlay against an unmodified local vendor library."""
import hashlib
from pathlib import Path
import runpy
import sys

root = Path(__file__).resolve().parents[2]
build = runpy.run_path(str(root / "chopin/ccodec/build-pool.py"))
original = Path(sys.argv[1]).read_bytes()
digest = lambda b: hashlib.sha256(b).hexdigest()
if digest(original) != "985a2986c30024aedec39f7674f71dbfd6022040e3cb9fb95b599bdf4b4290af":
    raise SystemExit("Need the matching original MT6893 VDEC library")

parts = build["assemble"]()
patched = bytearray(original)
for addr, code in parts.items():
    assert addr % 4 == len(code) % 4 == 0
    assert 0x332E0 <= addr < addr + len(code) <= 0x340B4
    patched[addr:addr + len(code)] = code

# No changes to the fetch workers, checks, return codes, message strings
# or logging sites. Verify both existing call instructions in the edit area.
assert patched[:0x332E0] == original[:0x332E0]
assert patched[0x340B4:] == original[0x340B4:]
for pc in range(0x332E0, 0x340B4, 4):
    insn = int.from_bytes(original[pc:pc + 4], "little")
    if insn >> 26 == 0b100101 and pc + (insn & 0x03ffffff) * 4 == 0xfe870:
        assert patched[pc:pc + 4] == original[pc:pc + 4]
assert digest(patched) == "ce6c31c9f960bbb4df375485c5fedb7418f32fa75b3d5d5d65364fa041786ed7"
print("Verified the stock input, six ARM64 ranges, preserved logging and full output hash.")
