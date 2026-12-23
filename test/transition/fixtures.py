"""Pack Annex B access units in decode order with independently derived presentation indices."""
import json
import struct
import subprocess
import sys
from pathlib import Path


def probe(path, fields, key):
    output = subprocess.check_output([
        'ffprobe', '-v', 'error', '-select_streams', 'v',
        '-show_entries', fields, '-of', 'json', str(path)])
    return json.loads(output)[key]


def segment(width, height, bframes, refs, output):
    path = Path(f"{width}x{height}.hevc")
    source = f"testsrc2=size={width}x{height}:rate=30:duration=2"
    with subprocess.Popen([
        'ffmpeg', '-nostdin', '-v', 'error', '-f', 'lavfi', '-i', source,
        '-pix_fmt', 'yuv420p', '-f', 'yuv4mpegpipe', '-'], stdout=subprocess.PIPE) as video:
        subprocess.run([
            'x265', '--y4m', '--input', '-', '--preset', 'veryfast', '--pools', '4',
            '--log-level', 'error', '--no-progress', '--ref', str(refs),
            '--bframes', str(bframes), '--b-adapt', '0', '--repeat-headers', '--aud',
            '--keyint', '60', '--no-scenecut', '-o', str(path)],
            stdin=video.stdout, check=True)
        if video.wait() != 0:
            raise RuntimeError('test pattern generation failed')
    data = path.read_bytes()
    packets = probe(path, 'packet=size,pos', 'packets')
    frames = probe(path, 'frame=pkt_pos', 'frames')
    pts = {int(frame['pkt_pos']): i for i, frame in enumerate(frames)}
    if len(packets) != 60 or len(pts) != 60:
        raise ValueError('expected exactly 60 frames')
    for packet in packets:
        offset, length = int(packet['pos']), int(packet['size'])
        output.write(struct.pack('>II', pts[offset], length))
        output.write(data[offset:offset + length])


if __name__ == '__main__':
    assets = Path(sys.argv[1])
    assets.mkdir()
    for name, bframes, refs in [('switch', 0, 6), ('b4', 4, 6), ('b8', 8, 5)]:
        with (assets / (name + '.hvc')).open('wb') as output:
            for w, h in [(960, 720), (1440, 1080)]:
                segment(w, h, bframes, refs, output)
