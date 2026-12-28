#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Make the short videos of the console's video test, runtime/video/clips/*.clip: one packet
# after the other, each after its size. They are in the project; this needs a full FFmpeg.
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d)
source="testsrc2=size=1920x1080:rate=30:duration=2,format=yuv420p"
# With pictures out of order and a size that is no multiple of 16.
ffmpeg -v error -f lavfi -i "$source" -c:v libx264 -profile:v high -preset slow -crf 30 -g 40 \
	-bf 3 -x264-params aud=1:b-pyramid=normal:threads=1 -f h264 "$out/h264"
# With pictures that are never shown.
ffmpeg -v error -f lavfi -i "$source" -c:v libvpx-vp9 -b:v 0 -crf 42 -g 40 -auto-alt-ref 1 \
	-lag-in-frames 16 -cpu-used 4 -f ivf "$out/vp9"
python3 -I - "$out" runtime/video/clips <<'PYTHON'
import re, struct, sys
source, target = sys.argv[1:]
def write(name, packets):
    with open(f"{target}/{name}.clip", "wb") as clip:
        for packet in packets:
            clip.write(struct.pack("<I", len(packet)) + packet)
    print(name, len(packets), "packets,", sum(map(len, packets)), "bytes")
data = open(f"{source}/h264", "rb").read()
starts = [found.start() for found in re.finditer(b"\0\0\0\1\x09", data)] + [len(data)]
write("h264", [data[a:b] for a, b in zip(starts, starts[1:])])
data, packets = open(f"{source}/vp9", "rb").read(), []
at = 32
while at < len(data):
    size, = struct.unpack_from("<I", data, at)
    packets.append(data[at + 12:at + 12 + size])
    at += 12 + size
write("vp9", packets)
PYTHON
rm -rf "$out"
