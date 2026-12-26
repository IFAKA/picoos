#!/usr/bin/env python3
"""The sound ring (tests/sound.c, one case each) and its SBC frames, decoded by ffmpeg and held against what went in."""
import array, math, random, shutil, subprocess, sys, tempfile, pathlib

BIN = sys.argv[1]
CASES = "room odd_sizes packet small_mtu big_mtu irregular stall late_data pause drop end wrap bitpool loudest".split()
N = 128 * 200


def through(samples, volume=100):
    """samples: left right left right -> what a headphone's decoder makes of them"""
    with tempfile.TemporaryDirectory() as d:
        pcm, sbc = pathlib.Path(d, "in"), pathlib.Path(d, "out.sbc")
        pcm.write_bytes(array.array("h", samples).tobytes())
        subprocess.run([BIN, "sbc", str(pcm), str(sbc), str(volume)], check=True)
        out = subprocess.run(["ffmpeg", "-v", "error", "-f", "sbc", "-i", str(sbc), "-f", "s16le", "-"],
                             check=True, capture_output=True).stdout
    return array.array("h", out)


def snr(a, b):
    """dB, at the delay that fits best (the two filter banks hold the sound back a little)"""
    best = -99.0
    for d in range(0, 200):
        x, y = a[:4000], b[2 * d:2 * d + 4000]
        noise = sum((p - q) ** 2 for p, q in zip(x, y)) or 1
        best = max(best, 10 * math.log10(sum(p * p for p in x) / noise))
    return best


def test_sine():
    s = [int(12000 * math.sin(2 * math.pi * (1000 if c == 0 else 440) * i / 44100)) for i in range(N) for c in (0, 1)]
    out = through(s)
    assert len(out) == len(s), (len(out), len(s))  # every frame came, none twice
    assert snr(s, out) > 20, snr(s, out)


def test_noise():
    r = random.Random(1)
    # white noise up to 11 kHz: what is above takes bits and nobody hears it
    low = [r.uniform(-8000, 8000) for _ in range(N // 2 + 1)]
    s = [int(low[i // 2] if i % 2 == 0 else (low[i // 2] + low[i // 2 + 1]) / 2) for i in range(N) for c in (0, 1)]
    out = through(s)
    assert len(out) == len(s), (len(out), len(s))
    assert snr(s, out) > 20, snr(s, out)


def test_volume():
    s = [int(12000 * math.sin(2 * math.pi * 500 * i / 44100)) for i in range(N) for c in (0, 1)]
    assert abs(max(through(s, 50)) - 3000) < 200  # 50% is a quarter
    assert max(through(s, 0)) == 0


tests = [(c, lambda c=c: subprocess.run([BIN, c], check=True)) for c in CASES]
if shutil.which("ffmpeg"):
    tests += [(k[5:], v) for k, v in list(globals().items()) if k.startswith("test_")]
else:
    print("sound: no ffmpeg, the SBC bytes are not decoded")
bad = 0
for name, f in tests:
    try:
        f()
    except Exception as e:
        bad += 1
        print("FAIL sound", name, e)
print(f"sound: {len(tests) - bad}/{len(tests)} ok")
sys.exit(bad != 0)
