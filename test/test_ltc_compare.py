"""Checks tools/ltc_compare.py, and with it the firmware's encoder, on simulated boxes."""
import array
import os
import subprocess
import sys
import wave

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import ltc_compare as lc  # noqa: E402

generator, folder = sys.argv[1], sys.argv[2]
RATE = 48000


def write_wav(edges, path, seconds):
    """Averages the square wave over every sample, like a recorder's input filter does."""
    data = array.array("h", bytes(4 * RATE * seconds))
    for ch in (0, 1):
        level, i = -1, 0
        for s in range(RATE * seconds):
            t, end, area = s / RATE, (s + 1) / RATE, 0.0
            while i < len(edges[ch]) and edges[ch][i] < end:
                area += level * (edges[ch][i] - t)
                t, level = edges[ch][i], -level
                i += 1
            data[2 * s + ch] = int(12000 * (area + level * (end - t)) * RATE)
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(data.tobytes())


ok = True
for fps, offset in ((0, 0), (1, 350), (2, -1200), (3, 40), (4, 5000), (5, -90)):
    path = os.path.join(folder, "ltc.csv")
    with open(path, "w") as f:
        subprocess.run([generator, str(fps), str(offset), "4"], stdout=f, check=True)
    edges = lc.csv_edges(path)
    write_wav(edges, path + ".wav", 4)
    for name, source, limit in (("csv", edges, 3), ("wav", lc.wav_edges(path + ".wav"), 12)):
        a, b = (lc.decode(e) for e in source)
        off = sorted(v for _, v in lc.compare(a, b)[2:-1])
        labels = [label for _, label in a]
        good = (len(off) > 85 and abs(off[len(off) // 2] - offset) <= limit
                and off[-1] - off[0] <= 4 * limit and len(set(labels)) == len(labels)
                and labels[-1][:3] == (10, 0, 3 if fps not in (0, 3, 4) else labels[-1][2]))
        if not good:
            ok = False
            print(f"FAIL fps mode {fps}, offset {offset}, {name}: {off[:2]} .. {off[-2:]} n={len(off)} last={labels[-1:]}")
print("LTC decoding tests passed" if ok else "LTC decoding tests FAILED")
sys.exit(not ok)
