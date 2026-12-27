#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the arm64 Rust KMI layouts against live BTF and a reviewed snapshot.

Run scripts/verify_kmi_btf.py --vmlinux IMAGE --bindings bindings_generated.rs
from any directory. Use --update only after reviewing an ABI change. Requires
Python 3.10+, bpftool, llvm-objcopy and rustc with aarch64-unknown-linux-gnu.
The probe compiles trusted declarations only, without linking or running them.
The C/Rust callback kCFI oracle is a separate DDK check.
"""

import argparse
import json
import os
import re
import struct
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
FOCUS = "typec_operations cpufreq_driver em_data_callback cpumask thermal_zone_device_ops dev_pm_ops cpufreq_policy cpufreq_policy_data cpufreq_frequency_table em_perf_state em_perf_table em_perf_domain".split()
ALIASES = dict(
    ScsiExecArgs="scsi_exec_args",
    SupplyLayout="power_supply",
    # Retain legacy names to reject reintroduced bindgen duplicates.
    Vma="vm_area_struct",
    Device="device",
    DmaParameters="device_dma_parameters",
    Buf="dma_buf",
    Sg="scatterlist",
    Table="sg_table",
    Domain="iommu_domain",
    FfUnion="ff_effect.u",
    **{"Ff" + n: "ff_" + n.lower() for n in "Trigger Replay Envelope Constant Periodic".split()},
)
ALIASES.update(FfConstant="ff_constant_effect", FfPeriodic="ff_periodic_effect")
NAMES = dict(
    SupplyLayout=dict(tail="changed_work"),
    spi_transfer=dict(flags="dummy_data"),
    ff_device=dict(reserved="__kabi_reserved1"),
)
BLOBS = dict(
    ufs_hba="prefix tail",
    SupplyLayout="tail",
    FfUnion="bytes",
)
# Private driver objects and wire records have no matching kernel BTF tag.
LOCAL = set(
    "Params Frame Op DisplayEvent Gce Request chopin_cp_snapshot chopin_gauge_snapshot chopin_tcpm_pd_info Touch Thermal Cpu Camera Mdp Job Gate FixedClk CcuOps State Panel Bus FwPage FwBatch Scratch cmdq_base cmdq_pkt".split()
)
ENUM = (
    "power_supply_property i2c_alert_protocol led_brightness regulator_type power_supply_type".split()
)


def parse_btf():
    global data, idx
    data = {0: ("VOID", "void", 0, 0, [])}
    idx = defaultdict(list)
    raw = subprocess.check_output(
        ["bpftool", "btf", "dump", "file", str(a.vmlinux), "format", "raw"], text=True
    )
    top = re.compile(r"\[(\d+)\] (\w+) '([^']*)'(.*)")
    member = re.compile(r"\s*'([^']*)' type_id=(\d+)(?: bits_offset=(\d+)(?: bitfield_size=(\d+))?)?")
    for line in raw.splitlines():
        if line.startswith("["):
            match = top.match(line)
            if not match:
                raise ValueError(f"unrecognized BTF record: {line}")
            i, k, n, s = match.groups()
            attr = dict(re.findall(r"(\w+)=(\d+)", s))
            fields = []
            data[int(i)] = (
                k,
                n,
                int(attr.get("size", attr.get("nr_elems", 0))),
                int(attr.get("type_id", attr.get("ret_type_id", 0))),
                fields,
            )
            if n != "(anon)":
                idx[n].append(int(i))
        elif k in ("STRUCT", "UNION", "FUNC_PROTO"):
            m = member.match(line)
            if not m:
                raise ValueError(line)
            name, t, o, b = m.groups()
            fields.append((name, int(t), int(o or 0), int(b or 0)))
        elif k == "ENUM":
            fields.append(line.strip())


def lookup(n, kinds=("STRUCT", "UNION", "ENUM")):
    found = [i for i in idx[n] if data[i][0] in kinds]
    if len(found) > 1:
        raise ValueError(f"ambiguous BTF {n}: {found}")
    return found[0] if found else None


def base(t):
    while data[t][0] in ("CONST", "VOLATILE", "TYPEDEF", "RESTRICT", "TYPE_TAG"):
        t = data[t][3]
    return t


def size(t):
    k, n, s, r, _ = data[base(t)]
    if k == "PTR":
        return 8
    if k == "ARRAY":
        return s * size(r)
    return s


def decl(t, v="", expand=False):
    k, n, s, r, fs = data[t]
    if k == "PTR":
        return decl(r, "(*" + v + ")" if data[r][0] in ("FUNC_PROTO", "ARRAY") else "*" + v, expand)
    if k in ("FUNC", "FUNC_PROTO"):
        if k == "FUNC":
            return decl(r, n, expand)
        args = ", ".join(decl(j, "" if x == "(anon)" else x, expand) if j else "..." for x, j, *_ in fs)
        return decl(r, v + "(" + (args or "void") + ")", expand)
    if k == "ARRAY":
        return decl(r, v + "[" + str(s) + "]", expand)
    if k in ("CONST", "VOLATILE", "RESTRICT", "TYPE_TAG"):
        return k.lower() + " " + decl(r, v, expand)
    if k == "TYPEDEF" and expand:
        return decl(r, v, True)
    return ((k.lower() + " " if k in ("STRUCT", "UNION", "ENUM") else "") + n + " " + v).strip()


def members(t, off=0, pre="", nested=False):
    for j, (n, x, o, b) in enumerate(data[t][4], 1):
        anon = n == "(anon)"
        name = pre + (f"<anon{j}>" if anon else n)
        yield name, x, off + o, b
        if (anon or (nested and n == "geometry")) and data[base(x)][0] in ("STRUCT", "UNION"):
            yield from members(base(x), off + o, name + ".", nested)


def cname(key):
    return re.sub(r"<anon\d+>\.", "", key)


def pos(o):
    return str(o // 8) + (f".{o % 8}" if o % 8 else "")


def split_fields(body):
    depth = 0
    start = 0
    body = re.sub(r"//[^\n]*", "", body)
    for i, c in enumerate(body):
        if c in "([<":
            depth += 1
        if c in ")]" or (c == ">" and body[i - 1] != "-"):
            depth -= 1
        if c == "," and not depth:
            field = body[start:i].strip()
            start = i + 1
            m = re.fullmatch(r"(?:pub(?:\([^)]*\))?\s+)?(\w+)\s*:\s*(.*)", field, re.S)
            if not m:
                raise ValueError("Cannot parse field " + field)
            yield m[1], m[2]
    if body[start:].strip():
        raise ValueError("Trailing field " + body[start:])


def scan(files):
    checks = []
    ops = {}
    definitions = {}
    uses = set()

    for path, text in sorted(files.items()):
        clean = re.sub(r"//[^\n]*", "", text)
        for n in re.findall(r"\b(?:bindings|b)::(\w+)", clean):
            uses.add(n)

        def line(m):
            return path + ":" + str(clean.count("\n", 0, m.start()) + 1)

        for m in re.finditer(
            r"\b(layout|opaque)!\s*\(\s*(?:b::)?(\w+)\s*,\s*(\d+)\s*(.*?)\)\s*;", clean, re.S
        ):
            macro, n, s, body = m.groups()
            if macro == "opaque":
                ops[n] = int(s)
            if n in LOCAL:
                continue
            checks.append((n, "", int(s), line(m)))
            for part in body.split(","):
                if part.strip():
                    key, value = part.split(":")
                    checks.append((n, key.strip(), int(value), line(m)))
        for m in re.finditer(
            r"(?:size_of::<(?:MaybeUninit<)?(?:b::)?(\w+)>+\(\)|offset_of!\(\s*(?:b::)?(\w+),\s*([\w.]+)\s*\))\s*==\s*(\d+)",
            clean,
        ):
            n = m[1] or m[2]
            if n not in LOCAL:
                checks.append((n, m[3] or "", int(m[4]), line(m)))
        for m in re.finditer(
            r"#\[repr\(C(?:,\s*(?:align|packed)\(\d+\))?\)\]\s*(?:#\[[^\n]+\]\s*)*(?:pub(?:\(\w+\))?\s+)?(struct|union|enum) (\w+)(?:<[^>]+>)?\s*(\{[^{}]*\}|\([^\n]+\);)",
            clean,
            re.S,
        ):
            kind, n, body = m.groups()
            # Driver-private per-CPU container. Only its first work_struct
            # crosses the KMI, and that type is checked by kmi/work.rs.
            if n == "Check" and path.endswith("chopin_wdt/release.rs"):
                continue
            if n in LOCAL:
                continue
            if n in definitions and definitions[n][0] != m[0]:
                raise ValueError("multiple Rust definitions for " + n)
            definitions[n] = (m[0], kind, body, line(m))
    return checks, ops, definitions, uses


def probe():
    # Keep repr(C) and bindgen's own explicit alignment/padding. Discard
    # kernel-only derive/CFI annotations, which do not determine field offsets.
    clean = re.sub(
        r", ?MaybeZeroable|MaybeZeroable, ?|^#\[cfi_encoding.*$|^#\[derive\(MaybeZeroable\)\]$",
        "",
        bg,
        flags=re.M,
    )
    pre = """#![allow(warnings)]
mod b {
use core::ffi;
type __kernel_size_t=usize;
type __kernel_ssize_t=isize;
type __kernel_ptrdiff_t=isize;
"""
    code = [
        pre,
        clean,
        "}",
        "use core::{ffi::{c_char,c_void}, mem::{size_of,align_of,offset_of}};",
        "use b::i2c_device_id;",
    ]
    for n, s in ops.items():
        code.append(f"#[repr(C)] struct {n}([core::mem::MaybeUninit<u64>; {s}/8]);")
    for n in ("Upload", "Playback", "SetGain", "regulator_type", "power_supply_type"):
        typedef = re.search(r"\btype " + n + r"\s*=.*?;", alltext, re.S)
        if not typedef:
            raise ValueError(f"missing Rust type alias {n}")
        code.append(typedef[0])
    for n, (body, k, _, _) in defs.items():
        if n in ("FfConstant", "FfPeriodic", "FfEnvelope"):
            code.append("#[derive(Copy,Clone)]")
        code.append(body.replace("pub(super)", "pub(crate)"))
    # Type-check the exact generated function and callback signatures. These
    # declarations create no relocations or executable calls in the driver.
    code.append("""const _:unsafe extern "C" fn(*mut b::device,u32,*const b::em_data_callback,*const b::cpumask,bool)->i32=b::em_dev_register_perf_domain;
const _:unsafe extern "C" fn(u32)->*mut b::device=b::get_cpu_device;
const _:unsafe extern "C" fn(*mut b::device,*mut b::cpumask)->i32=b::dev_pm_opp_of_register_em;
fn verify_dr_set(ops:&typec_operations) {
    let _:Option<unsafe extern "C" fn(*mut typec_port,typec_data_role)->i32>=ops.dr_set;
}
fn verify_types(d:&b::cpufreq_driver,e:&b::em_data_callback) {
    let _:u16=d.flags;
    let _:Option<unsafe extern "C" fn(*mut b::cpufreq_policy)>=d.register_em;
    let _:Option<unsafe extern "C" fn(*mut b::device,*mut u64,*mut u64)->i32>=e.active_power;
    let _:Option<unsafe extern "C" fn(*mut b::device,u64,*mut u64)->i32>=e.get_cost;
}
""")
    keys = []
    vals = []

    def expr(n, field, val):
        keys.append((n, field))
        vals.append("(" + val + ") as u64")

    def layout(n, fs):
        expr(n, "", f"size_of::<{n}>()")
        expr(n, "@", f"align_of::<{n}>()")
        for f, ty in fs.items():
            expr(n, f, f"offset_of!({n},{f})")
            if not n.startswith("b::"):
                expr(n, ":" + f, "size_of::<" + re.sub(r"\bSelf\b", n, ty) + ">()")

    for n in [*defs, *ops, "regulator_type", "power_supply_type"]:
        if n == "OneCell":
            for count in (0, 24, 32):
                fields = {f: re.sub(r"\bN\b", str(count), ty) for f, ty in rfields[n].items()}
                layout(f"OneCell<{count}>", fields)
        else:
            layout(n, rfields.get(n, {}))
    for n in sorted(wanted):
        if n in bind:
            fields = bindfields(n)
            layout("b::" + n, fields)
    code.append(
        '#[used] #[link_section=".audit"] #[no_mangle] pub static AUDIT:[u64;'
        + str(len(vals))
        + "]=["
        + ",\n".join(vals)
        + "];"
    )
    obj = subprocess.check_output(
        ["rustc", "--edition=2021", "--crate-type=lib", "--target=aarch64-unknown-linux-gnu",
         "--emit=obj", "-Ccodegen-units=1", "-o", "-", "-"],
        input="\n".join(code).encode(),
    )
    section = subprocess.check_output(
        ["llvm-objcopy", "--dump-section", ".audit=-", "-", os.devnull], input=obj
    )
    values = struct.unpack("<" + "Q" * len(keys), section)
    ans = defaultdict(dict)
    for (n, f), v in zip(keys, values):
        ans[n][f] = v
    return ans


def bindfields(n, prefix=""):
    fs = {}
    for key, ty in re.findall(r"^    pub (\w+):\s*(\w*)", bind[n], re.M):
        if key.startswith("__bindgen_anon_") and ty in bind:
            fs.update(bindfields(ty, prefix + key + "."))
        else:
            fs[prefix + key] = ty
    return fs


def tag(n):
    return ALIASES.get(n, n)


def field(n, f):
    f = re.sub(r"__bindgen_anon_\d+\.", "", f)
    return NAMES.get(n, {}).get(f, {"type_": "type", "priv_": "priv"}.get(f, f))


def bindstatus(n):
    if n not in bind:
        return "absent"
    if "_bindgen_opaque_blob" in bind[n]:
        return "blob"
    if bind[n].endswith("{}"):
        return "empty"
    if (
        "_unused: [u8; 0]" in bind[n]
        or "pub _address: u8," in bind[n]
        or "__bindgen_opaque_blob" in bind[n]
    ):
        return "opaque"
    if "__bindgen_anon_" in bind[n] or "__BindgenBitfieldUnit" in bind[n]:
        return "fields¹"
    return "fields"


def fail(condition, message):
    if not condition:
        errors.append(message)


def compare():
    cm = defaultdict(dict)
    for n, t in types.items():
        if not t and n != "cmdq_client":
            errors.append("missing aggregate or enum " + n)
        if not t or data[t][0] == "ENUM":
            continue
        for f, x, o, b in members(t, nested=True):
            cm[n][cname(f)] = (o, b, x)
    for n, f, v, loc in checks:
        c = tag(n)
        if n == "cmdq_client":
            fail(
                f == "chan" and v == size(types["mbox_client"]) == layouts[n][f],
                loc + " mbox_client/chan",
            )
            continue
        if c not in types or not types[c]:
            errors.append(f"{loc} no BTF for {n}")
            continue
        actual = layouts.get(n, layouts.get("b::" + c, {})).get(f)
        fail(actual == v, f"{loc} rustc {n}.{f or 'size'} {actual} != asserted {v}")
        if n == "FfUnion" and f == "bytes":
            fail(v == 0 and layouts[n][":bytes"] == size(types[c]), "ff_effect.u raw union storage")
            continue
        target = cm[c].get(field(n, f), (-1,))[0] if f else size(types[c]) * 8
        fail(
            target == 8 * v,
            f"{loc} {n}.{f or 'size'} expects {v}, BTF {target / 8 if target >= 0 else 'unresolved'}",
        )
    for n in [*defs, *ops, "power_supply_type", "regulator_type"]:
        if n in ("cmdq_client", "OneCell"):
            continue
        c = tag(n)
        t = types.get(c)
        if not t:
            errors.append("no BTF " + n)
            continue
        rs = layouts[n]
        fail(rs[""] == size(t), f"{n} size {rs['']} vs {size(t)}")
        for f in rfields.get(n, {}):
            target = field(n, f)
            blob = f in BLOBS.get(n, "").split()
            if blob and f not in NAMES.get(n, {}):
                continue
            if target not in cm[c]:
                errors.append("unmapped " + n + "." + f)
                continue
            o, b, x = cm[c][target]
            fail(rs[f] * 8 == o, f"{n}.{f} rustc {rs[f]} vs {pos(o)}")
            if not blob and not b:
                fail(rs[":" + f] == size(x), f"{n}.{f} width {rs[':' + f]} vs {size(x)}")
    for n in FOCUS:
        fail(bool(types.get(n)), n + " missing focus type")
    fail(layouts["SupplyLayout"]["@"] == layouts["power_supply"]["@"], "SupplyLayout alignment")
    for count in (0, 24, 32):
        rs = layouts[f"OneCell<{count}>"]
        header = layouts["clk_hw_onecell_data"]
        fail(rs[""] == header[""] + count * 8, f"OneCell<{count}> extent")
        fail(rs["num"] == header["num"] and rs["hws"] == header["hws"] and
             rs["@"] == header["@"] and rs[":num"] == 8 and header[":num"] == 4, "OneCell header")
    fail(layouts["b::vm_area_struct"]["@"] == 64, "vm_area_struct alignment")
    fail(layouts["cmdq_client"][":client"] == size(types["mbox_client"]), "cmdq_client embedded client")
    fail(
        layouts["ScsiExecArgs"][":sshdr"] == 8
        and size(types["scsi_sense_hdr"]) == 8
        and cm["scsi_sense_hdr"]["sense_key"][0] == 8,
        "sense header",
    )
    for n, t in types.items():
        if not t or bindstatus(n) in ("absent", "opaque"):
            continue
        rs = layouts["b::" + n]
        fail(rs[""] == size(t), f"bindgen {n} size {rs['']} vs {size(t)}")
        for key in rs:
            if key in ("", "@"):
                continue
            f = key.split(".")[-1]
            name = field("", f)
            if name not in cm[n] and f.endswith("_"):
                name = f[:-1]
            if name not in cm[n]:
                if not f.startswith(
                    ("__bindgen_padding", "_bitfield", "__bindgen_align", "__bindgen_anon_")
                ):
                    fail(f in ("bindgen_union_field", "_bindgen_opaque_blob"),
                         f"unmapped bindgen field {n}.{key}")
            else:
                fail(
                    rs[key] * 8 == cm[n][name][0],
                    f"b::{n}.{key} offset {rs[key]} vs {pos(cm[n][name][0])}",
                )
    for n, f, width, off in [
        ("spi_device", "cs_index_mask", 4, 1029 * 8),
        ("regulator_desc", "continuous_voltage_range", 1, 60 * 8),
        ("typec_partner_desc", "usb_pd", 1, 0),
        ("typec_capability", "orientation_aware", 1, 32 * 8),
    ] + [
        ("spi_transfer", f, b, 576 + o)
        for f, b, o in zip(
            "dummy_data cs_off cs_change tx_nbits rx_nbits timestamped".split(),
            [1, 1, 1, 4, 4, 1],
            [0, 1, 2, 3, 7, 11],
        )
    ]:
        fail(cm[n].get(f, ())[:2] == (off, width), f"{n}.{f} bit range")


def fingerprint(t):
    if not t:
        return None
    k = data[t][0]
    if k == "ENUM":
        return [k, size(t), data[t][4]]
    return [
        k,
        size(t),
        [[f, o, b, size(x), decl(x), decl(x, expand=True)] for f, x, o, b in members(t)],
    ]


def snapshot():
    record = {
        "btf": {n: fingerprint(t) for n, t in types.items()},
        "bindings": {n: [bindstatus(n), layouts.get("b::" + n), bind.get(n)] for n in types},
        "rust": {n: [v, defs[n][0] if n in defs else ""] for n, v in layouts.items()
                 if not n.startswith("b::")},
        "guards": {n: sorted([f, v] for r, f, v, _ in checks if r == n)
                   for n in sorted({r for r, f, v, _ in checks})},
    }
    if a.update:
        if not errors:
            a.snapshot.write_text(json.dumps(record, sort_keys=True, indent=1) + "\n")
        return
    old = json.loads(a.snapshot.read_text())
    for group in sorted(set(record) | set(old)):
        x, y = old.get(group, {}), record.get(group, {})
        for n in sorted(set(x) | set(y)):
            if n not in x or n not in y or x[n] != y[n]:
                errors.append(f"baseline changed {group} / {n}")


def main():
    global a, errors, checks, ops, defs, alltext, bg, bind, rfields, wanted, types, layouts
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", type=Path, default=HERE.parent)
    ap.add_argument("--rust", type=Path, help="override the drivers/rust source directory")
    ap.add_argument("--inputs", type=Path, help="directory with vmlinux and bindings_generated.rs")
    ap.add_argument("--vmlinux", type=Path)
    ap.add_argument("--bindings", type=Path)
    ap.add_argument("--snapshot", "--baseline", type=Path)
    ap.add_argument("--update", action="store_true", help="write the snapshot on success")
    a = ap.parse_args()
    if a.inputs:
        a.vmlinux = a.vmlinux or a.inputs / "vmlinux"
        a.bindings = a.bindings or a.inputs / "bindings_generated.rs"
    if not a.vmlinux or not a.bindings:
        ap.error("provide --inputs or both --vmlinux and --bindings")
    a.rust = a.rust or a.repo / "drivers/rust"
    a.snapshot = a.snapshot or a.rust / "kmi/btf_snapshot.json"
    files = {str(p.relative_to(a.rust)): p.read_text() for p in a.rust.rglob("*.rs")}
    if "kmi/mod.rs" not in files:
        raise ValueError("missing drivers/rust/kmi/mod.rs")
    errors = []
    checks, ops, defs, uses = scan(files)
    alltext = "\n".join(files[path] for path in sorted(files))
    bg = a.bindings.read_text()
    bind = {m[1]: m[0] for m in re.finditer(r"^pub (?:struct|union) (\w+) \{[^}]*\}", bg, re.M | re.S)}
    rfields = {n: dict(split_fields(body[1:-1])) for n, (_, k, body, _) in defs.items() if k != "enum"}
    wanted = {tag(n) for n in [*ops, *defs, *(c[0] for c in checks)] if n != "OneCell"} | set(
        FOCUS
        + ENUM
        + ["mbox_client", "scsi_sense_hdr", "iommu_domain_geometry", "irqaction", "spi_device_id"]
    )
    wanted.update(uses & bind.keys())
    # Allow new named repr(C) mirrors to participate even without layout!().
    # Unknown local wrappers require explicit classification to avoid silent skips.
    parse_btf()
    types = {n: lookup(n) for n in sorted(wanted)}
    types["ff_effect.u"] = next(x for f, x, *_ in members(types["ff_effect"]) if f == "u")
    layouts = probe()
    compare()
    duplicates = [r for r in sorted(defs) if bindstatus(tag(r)).startswith("fields")]
    warnings = []
    for r in duplicates:
        n = tag(r)
        errors.append(f"handwritten {r} duplicates b::{n}")
        if layouts[r]["@"] != layouts["b::" + n]["@"]:
            warnings.append(f"alignment mismatch for {r} vs b::{n}")
    # CFI requires an enum tag even though bindgen uses an integer alias.
    # C can pass every intermediate LED level between OFF and FULL.
    levels = [v.strip() for v in defs["led_brightness"][2][1:-1].split(",") if v.strip()]
    fail(levels == [f"b{i:02x}" for i in range(256)], "led_brightness discriminants")
    for n in ["power_supply_property", "i2c_alert_protocol", "typec_data_role",
              "typec_role", "typec_port_type", "usb_mode"]:
        constants = dict(re.findall(r"(\w+)\s*=\s*(\d+)", defs[n][2]))
        btf_constants = dict(re.findall(r"'(\w+)' val=(\d+)", " ".join(data[types[n]][4])))
        fail(bool(constants) and constants == btf_constants, n + " enum discriminants")
    snapshot()
    print(
        f"{len(files)} files, {len(checks)} numeric checks, {len(errors)} failed checks, "
        f"{len(warnings)} alignment warning{'s' if len(warnings) != 1 else ''}, "
        f"{len(duplicates)} bindgen-duplicated handwritten mirror{'s' if len(duplicates) != 1 else ''}"
    )
    for msg in warnings + errors:
        print(msg)
    return int(bool(errors))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, KeyError, StopIteration, struct.error, subprocess.CalledProcessError) as e:
        print("Input or verification failure:", e, file=sys.stderr)
        sys.exit(2)
