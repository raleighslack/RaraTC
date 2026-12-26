#!/usr/bin/env python3
"""Measures how far apart the LTC outputs of two boxes are.

Record box A on the left and box B on the right channel of one recorder (WAV, 48 kHz or
more, no effects or automatic gain), or capture both outputs with a logic analyser and
export CSV with the columns time in seconds, A, B. Then:

    python3 tools/ltc_compare.py recording.wav
"""
import argparse
import array
import csv
import math
import sys
import wave

SYNC = "0011111111111101"


def wav_edges(path):
    with wave.open(path, "rb") as w:
        if w.getnchannels() != 2:
            sys.exit("The WAV file must be stereo: one box per channel")
        rate, width, raw = w.getframerate(), w.getsampwidth(), w.readframes(w.getnframes())
    if width == 3:      # keep the upper 16 bits of 24
        raw = b"".join(raw[i + 1:i + 3] for i in range(0, len(raw), 3))
    elif width == 4:
        raw = b"".join(raw[i + 2:i + 4] for i in range(0, len(raw), 4))
    elif width != 2:
        sys.exit("Only 16, 24 and 32 bit WAV files are supported")
    samples = array.array("h")
    samples.frombytes(raw)
    if sys.byteorder == "big":
        samples.byteswap()
    result = []
    for ch in (0, 1):
        data = samples[ch::2]
        mean = sum(data) / max(1, len(data))
        peak = max((abs(v - mean) for v in data), default=0)
        if peak < 300:
            sys.exit(f"Channel {'AB'[ch]} is silent")
        edges, high, prev = [], None, data[0] - mean
        for i, v in enumerate(data):
            v -= mean
            now = True if v > peak * 0.1 else False if v < -peak * 0.1 else high
            if high is not None and now != high:
                # Go back to where the signal crossed zero, between two samples
                j = i
                while j > 1 and (data[j - 1] - mean > 0) == now:
                    j -= 1
                a, b = data[j - 1] - mean, data[j] - mean
                edges.append((j - 1 + (a / (a - b) if a != b else 0)) / rate)
            high = now
        result.append(edges)
    return result


def csv_edges(path):
    result, last = [[], []], [None, None]
    with open(path, newline="") as f:
        for row in csv.reader(f):
            try:
                t, levels = float(row[0]), (int(row[1]), int(row[2]))
            except (ValueError, IndexError):
                continue        # header
            for ch in (0, 1):
                if last[ch] is not None and levels[ch] != last[ch]:
                    result[ch].append(t)
                last[ch] = levels[ch]
    return result


def decode(edges):
    """Returns [(start time, label)] for every complete frame."""
    if len(edges) < 200:
        return []
    gaps = sorted(b - a for a, b in zip(edges[:4000], edges[1:4001]))
    bit = gaps[int(len(gaps) * 0.95)]           # the longest common gap is a zero
    bits, starts, i = [], [], 0
    while i + 1 < len(edges):
        gap = edges[i + 1] - edges[i]
        if gap > 0.75 * bit:
            value, step = "0", 1
        elif i + 2 < len(edges) and edges[i + 2] - edges[i + 1] < 0.75 * bit:
            value, step = "1", 2
        else:                                   # half a bit out of step
            i += 1
            continue
        length = edges[i + step] - edges[i]
        if 0.8 * bit < length < 1.2 * bit:
            bit += 0.01 * (length - bit)
        bits.append(value)
        starts.append(edges[i])
        i += step
    text, frames, pos = "".join(bits), [], 0
    while True:
        end = text.find(SYNC, pos)
        if end < 0:
            return frames
        pos = end + 16
        if end < 64:
            continue
        f = text[end - 64:end]

        def number(at, n):
            return sum((f[at + k] == "1") << k for k in range(n))
        label = (number(48, 4) + 10 * number(56, 2), number(32, 4) + 10 * number(40, 3),
                 number(16, 4) + 10 * number(24, 3), number(0, 4) + 10 * number(8, 2))
        frames.append((starts[end - 64], label))


def show(label):
    return "%02d:%02d:%02d:%02d" % label


def compare(a, b):
    """Matches frames by label. Returns offsets of B in us (positive: B is late)."""
    by_label = {}
    for t, label in b:
        by_label.setdefault(label, []).append(t)
    offsets = []
    for t, label in a:
        if label in by_label:
            offsets.append((t, 1e6 * (min(by_label[label], key=lambda x: abs(x - t)) - t)))
    return offsets


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("file", help="stereo WAV, or CSV from a logic analyser")
    path = parser.parse_args().file
    a, b = (decode(e) for e in (csv_edges if path.lower().endswith(".csv") else wav_edges)(path))
    for name, frames in (("A", a), ("B", b)):
        if not frames:
            sys.exit(f"No timecode found on channel {name}")
        print(f"{name}: {len(frames)} frames, {show(frames[0][1])} to {show(frames[-1][1])}")
    offsets = compare(a, b)
    if not offsets:
        sys.exit("The boxes have no timecode in common: they are not synced")
    values = sorted(v for _, v in offsets)
    mean = sum(values) / len(values)
    spread = math.sqrt(sum((v - mean) ** 2 for v in values) / len(values))
    print(f"{len(values)} matching frames. B relative to A (positive: B is late):")
    print(f"  average {mean:+.0f} us, median {values[len(values) // 2]:+.0f} us, "
          f"min {values[0]:+.0f} us, max {values[-1]:+.0f} us, spread {spread:.0f} us rms")
    if len(offsets) > 100 and offsets[-1][0] - offsets[0][0] > 10:
        n = len(offsets) // 10
        early = sum(v for _, v in offsets[:n]) / n
        late = sum(v for _, v in offsets[-n:]) / n
        print(f"  drift from start to end {late - early:+.0f} us")


if __name__ == "__main__":
    main()
