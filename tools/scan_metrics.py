"""Read-only RDMA status. Latched flags are historical, not event counts."""
import re

PIPE = re.compile(r'chopin pipe=([01]) in=(\d+) raw=(\d+) bad=(\d+) zero=(\d+) end=(\d+) '
                  r'range=(\d+)-(\d+) err=(\d+)/(\d+)')

def read_pipes(data):
    result = []
    for item in PIPE.finditer(data):
        i, src, dst, invalid, zero, end, low, high, rdma, ovl = map(int, item.groups())
        if max(src, dst, invalid, zero, end) > 100 or low > high or rdma > 3 or ovl > 1:
            raise ValueError('Malformed display counters')
        result.append(dict(pipe=i, input_changes=src, output_changes=dst, invalid=invalid,
                           zeros=zero, ends=end, minimum=low, maximum=high,
                           rdma_eof_abnormal=bool(rdma & 1), rdma_underflow=bool(rdma & 2),
                           ovl_underflow=bool(ovl)))
    return result


def read_bus(data):
    """Pair the two ports in driver order. Never combine partial samples."""
    record = re.compile(
        r'chopin fetch pipe=([01]) weight=(\d+) limit=(\d+) busy=(\d+) req=(\d+) '
        r'valid=(\d+) ready=(\d+) fsm=([0-9a-f]+) fault=([0-9a-f]+)|'
        r'chopin bus initial=([01]) mode=([123]) emi=([0-9a-f]+) sodi=([0-9a-f]+) '
        r'dsi_fault=([0-9a-f]+)')
    result, ports = [], []
    for m in record.finditer(data):
        if m[1] is not None:
            i, w, n, busy, req, valid, ready = map(int, m.groups()[:7])
            flow, fault = int(m[8], 16), int(m[9], 16)
            if (max(busy, req, valid, ready) > 100 or flow > 1023 or
                    fault & ~0x2224):
                raise ValueError('Malformed OVL status')
            if i == 0:
                ports = []
            ports.append(dict(pipe=i, larb=1-i, weight=w, limit=n, smi_busy=busy,
                              smi_request=req, valid=valid, ready=ready, state_mask=flow,
                              ovl_flags=fault))
            continue
        initial, mode = int(m[10]), int(m[11])
        emi, sodi, dsi = (int(x, 16) for x in m.groups()[11:])
        if emi & ~0xc0005 or sodi & ~0xff00 or dsi & ~0x5000:
            raise ValueError('Unexpected display control bits')
        if [p['pipe'] for p in ports] == [0, 1]:
            result.append(dict(initial=bool(initial), mode=mode, ports=ports,
                               emi_mask=emi, sodi_mask=sodi, dsi_buffer_underrun=bool(dsi & 0x1000),
                               dsi_input_unfinished=bool(dsi & 0x4000)))
        ports = []
    return result
