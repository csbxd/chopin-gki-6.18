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
