"""Check actual offsets, not only exported CRCs, in two arm64 vmlinux BTF sections."""
import json
import mmap
import struct
import sys

# Unnamed union/struct members are flattened. Existing named members of these
# types must not move, including the two reserves used by the IPC implementation.
STRUCTS = {
    "task_struct", "net", "mm_struct", "netns_ipv4", "netns_nf", "net_device",
    "sk_buff", "nf_conn", "cgroup", "css_set", "user_namespace", "ipc_namespace",
    "nsproxy", "pid_namespace", "usb_gadget", "vm_area_struct", "cred",
}


def require(cond, msg):
    if not cond:
        raise ValueError(msg)


def btf_section(path):
    with open(path, 'rb') as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as elf:
        require(elf[:6] == b'\x7fELF\x02\x01' and elf[18:20] == b'\xb7\x00', 'expected ELF64 arm64')
        table = struct.unpack_from('<Q', elf, 40)[0]
        stride, count, index = struct.unpack_from('<HHH', elf, 58)

        def section(i):
            return struct.unpack_from('<IIQQQQ', elf, table+i*stride)

        names = section(index)[4]
        for i in range(count):
            name, _, _, _, off, size = section(i)
            if elf[names+name:names+name+5] == b'.BTF\0':
                return elf[off:off+size]
    raise ValueError('BTF section missing')


def layouts(path):
    blob = btf_section(path)
    magic, version, _, hdr, start, size, strings, length = struct.unpack_from('<HBBIIIII', blob)
    require(magic == 0xeb9f and version == 1, 'expected BTF version 1')
    text = blob[hdr+strings:hdr+strings+length]

    def name(i):
        return text[i:text.index(b'\0',i)].decode()

    # Types without members still consume a variable amount of space.
    types = [(0, 'void', 0, ())]
    pos = hdr+start
    while pos < hdr+start+size:
        index, desc, value = struct.unpack_from('<III', blob, pos)
        pos += 12
        kind, count = (desc >> 24) & 31, desc & 0xffff
        require(1 <= kind <= 19, 'unsupported BTF kind')
        rows = ()
        if kind in (4, 5):
            member_data = struct.iter_unpack('<III', blob[pos:pos+12*count])
            flags = desc >> 31
            rows = [(name(i), t, off & 0xffffff if flags else off, off >> 24 if flags else 0)
                    for i, t, off in member_data]
            pos += 12*count
        else:
            pos += {1:4, 3:12, 6:8*count, 13:8*count, 14:4, 15:12*count,
                    17:4, 19:12*count}.get(kind, 0)
        types.append((kind, name(index), value, rows))
    require(pos == hdr+start+size, 'BTF length mismatch')

    def fields(t, base=0):
        for label, child, offset, bits in types[t][3]:
            if not label and types[child][0] in (4,5):
                yield from fields(child, base+offset)
            elif label:
                yield label, base+offset, bits

    result = {}
    for i,(kind, label, sz, _) in enumerate(types):
        if kind != 4 or label not in STRUCTS:
            continue
        rows = list(fields(i))
        names = {k:(off,width) for k,off,width in rows}
        require(len(names) == len(rows), 'ambiguous members in '+label)
        require(label not in result or result[label] == (sz,names), 'ambiguous type '+label)
        result[label] = sz, names
    require(set(result) == STRUCTS, 'incomplete BTF '+str(STRUCTS-set(result)))
    return result


def compare(ref, candidate):
    report = {}
    for label in sorted(STRUCTS):
        size, old = ref[label]
        actual, new = candidate[label]
        require(actual == size, 'size changed for '+label)
        for name, position in old.items():
            require(new.get(name) == position, f'{label}.{name} moved or disappeared')
        added = {k: v[0] for k,v in new.items() if k not in old}
        report[label] = dict(size_bytes=size, preserved_offsets=len(old), added_at_bit=added)
    task = report['task_struct']['added_at_bit']
    net = report['net']['added_at_bit']
    require(task == {'sysvsem':3488*8, 'sysvshm':3496*8}, 'unexpected SysV task offsets')
    require(net == {'nft':792*8, '__kabi_ignored1':792*8}, 'unexpected nft placement')
    return report


if __name__ == '__main__':
    print(json.dumps(compare(layouts(sys.argv[1]), layouts(sys.argv[2])), indent=2))
