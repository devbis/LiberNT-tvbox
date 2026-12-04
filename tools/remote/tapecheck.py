#!/usr/bin/env python3
# Compare C:\tape.raw (what the DMAC fetched, 48 kHz stereo s16) with the 44.1 kHz source wav resampled like wavplay -r48.
# Prints, per 10 ms chunk, how many ring passes (0 = fresh, N = N*16384 frames old) the audio is stale.
import struct, wave, sys
tape, wav = sys.argv[1], sys.argv[2]
shift = int(sys.argv[3]) if len(sys.argv) > 3 else 2
RING = int(sys.argv[4]) if len(sys.argv) > 4 else 16384   # ring length in frames
d = open(tape, 'rb').read(); n = len(d) // 4
t = struct.unpack('<%dh' % (2 * n), d[:n * 4]); TL = t[0::2]
w = wave.open(wav); m = w.getnframes(); rate = w.getframerate()
s = struct.unpack('<%dh' % (2 * m), w.readframes(m))
OUT = m * 48000 // rate; SL = []
for i in range(OUT):
    p = i * rate * 256 // 48000; idx = p >> 8; fr = p & 255; nx = idx + 1 if idx + 1 < m else idx
    SL.append((s[idx * 2] * (256 - fr) + s[nx * 2] * fr) >> 8)
k0 = 30000; ref = [SL[k0 + 4 * j] >> shift for j in range(600)]; best = None
for off in range(-5000, n - k0 - 2400):
    e = 0
    for j in range(0, 600, 3):
        e += abs(TL[k0 + off + 4 * j] - ref[j])
        if best and e > best[0]: break
    else:
        if best is None or e < best[0]: best = (e, off)
off = best[1]; CH = 480; line = []
for c in range(0, OUT - CH, CH):
    lab = '?'
    for lag in range(0, 8):
        k = c - lag * RING
        if k < 0 or off + c + CH >= n: continue
        e = sum(abs(TL[off + c + j] - (SL[k + j] >> shift)) for j in range(0, CH, 8))
        if e <= CH // 8 * 2: lab = str(lag); break
    line.append(lab)
r = ''.join(line)
print('offset', off); print(r)
print('chunks', len(r), 'fresh', r.count('0'), 'stale', sum(r.count(x) for x in '1234567'), 'unknown', r.count('?'))
