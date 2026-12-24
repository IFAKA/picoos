#!/usr/bin/env python3
"""Tests of the Pico code on the Mac. Usage: sim.py SIM. Saves build/sim/screen.png."""
import os, re, struct, subprocess, sys, tempfile, zlib

SIM = os.path.abspath(sys.argv[1])
SCREEN = "build/sim/screen.png"
CTRL_S, CTRL_Q = "\x13", "\x11"


def run(flash, keys, cut=None, **env):
    """Boots the simulated Pico on this flash and types keys. Returns (status, output, ops, ppm)."""
    with tempfile.TemporaryDirectory() as tmp:
        ppm = os.path.join(tmp, "s.ppm")
        p = subprocess.run([SIM, flash, ppm] + (["--cut", str(cut)] if cut else []),
                           input=keys.encode(), capture_output=True, timeout=30,
                           env={**os.environ, **env})
        assert p.returncode in (0, 9) and (p.returncode == 9) == bool(cut), (p.returncode, p.stderr[-2000:])
        image = open(ppm, "rb").read() if p.returncode == 0 else b""
        ops = re.search(rb"ops (\d+)", p.stderr)
        return p.returncode, p.stdout.decode("latin1"), ops and int(ops.group(1)), image


def cat(flash, path):
    """The file's content after a fresh boot, or None."""
    out = run(flash, "cat %s\r" % path)[1]
    body = out.split("\r\x1b[%dC\n" % (7 + len(path)), 1)[1].rsplit("\r/$ ", 1)[0]
    return None if "no such file" in body else body


def png(ppm, path):
    head, size, _, raw = ppm.split(b"\n", 3)
    w, h = map(int, size.split())
    assert head == b"P6" and len(raw) == w * h * 3
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + raw[y * w * 3:(y + 1) * w * 3] for y in range(h))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def cells(ppm):
    """The screen as 30 lines of (ink mask, inverse-independent) cells, to compare screens."""
    return ppm.split(b"\n", 3)[3]


def test_persistence(flash):
    run(flash, "mkdir d\recho one > d/f\recho two >> d/f\rmkdir d/sub\rmv d e\r")
    assert cat(flash, "e/f") == "one\ntwo\n"
    out = run(flash, "ls e\rcp e/f g\rrm e/f\rrm e/sub\rrm e\rls\r")[1]
    assert "sub" in out and cat(flash, "g") == "one\ntwo\n" and cat(flash, "e/f") is None
    out = run(flash, "rm nothing\rmkdir g/x\rmv g g/y\recho z > no/f\r")[1]
    assert out.count("no such file") == 2 and "not a directory" in out, out


def test_apps(flash):
    out = run(flash, "apps\rhello big world\r", SIM_APP="1")[1]
    assert "hello: example app" in out and "[app 1: hello big world]" in out, out
    # the app inside picoos: gets words and keys, q comes back to a working prompt
    # (its memory is cleared on the Pico only, so here the count goes on)
    out = run(flash, "apps\rhello big world\rab\tqecho back\rhello\r\tq", SIM_GUEST="1")[1]
    assert "hello: example app" in out and "You typed: hello big world" in out and "back" in out, out
    assert re.findall(r"keys (\d+)", out) == ["0", "3", "3", "4"], out
    out = run(flash, "apps\rhello\r")[1]
    assert "no apps on the board" in out and "unknown command" in out, out


def test_screen(flash):
    """Redrawing only changed cells must end with the same pixels as drawing the end state."""
    keys = ("help\recho hello from the Pico\rmkdir notes\recho 'pack: screen, cable' > notes/list\r"
            "edit notes/todo\rfirst line\rsecond line" + CTRL_S + CTRL_Q + "ls notes\rmem\r")
    image = run(flash, keys)[3]
    png(image, SCREEN)
    assert 0 < sum(cells(image)) and set(cells(image)) <= {0, 255}
    ansi = "clear\recho abc\r"
    again = run(flash, "help\redit notes/todo\r" + CTRL_Q + ansi)[3]
    direct = run(flash, ansi)[3]
    # the second screen starts under the clear, the first boot's banner is gone in both
    assert cells(again) == cells(direct), "stale cells left on the screen"
    editor = run(flash, "edit notes/todo\r" + "\x1b[B" + "\x1b[F!")[3]  # still in the editor
    assert cells(editor) != cells(image)
    png(editor, SCREEN.replace("screen", "editor"))
    wide = run(flash, "clear\recho " + "".join(chr(c) for c in range(33, 127) if chr(c) not in "'\"\\>") + "\r")[3]
    png(wide, SCREEN.replace("screen", "font"))


def test_bt(flash):
    out = run(flash, "bt\rbt\rbt off\r", SIM_BT="1")[1]
    for text in ("hold its pairing key", "found Fake Keyboard", "001234", "connected", "keyboard forgotten"):
        assert text in out, (text, out)
    out = run(flash, "bt\r\x1bls\r")[1]
    assert "bt: stopped" in out, out


def corner(ppm):
    """How many characters the status in the top right corner has."""
    w = int(ppm.split(b"\n", 3)[1].split()[0])
    px, n = cells(ppm), 0
    while n < 53 and px[(7 * w + 1 + (52 - n) * 6 + 5) * 3]:  # the gap between letters is lit
        n += 1
    return n


def test_corner(flash):
    net = {"SIM_WIFI": "home:secret-1", "SIM_BT": "1"}
    assert corner(run(flash, "ls\r", **net)[3]) == 0  # nothing set up
    assert corner(run(flash, "wifi home\rsecret-1\r", **net)[3]) == len(" wifi ")
    assert corner(run(flash, "", SIM_WIFI_FROM="20000", **net)[3]) == len(" wifi! ")
    assert corner(run(flash, "echo long enough\r", **net)[3]) == 0  # connected: it hides
    _, _, _, image = run(flash, "echo long enough\rbt\rbt\r", **net)
    assert corner(image) == len(" wifi bt ")  # a change brings it back
    png(image, "build/sim/corner.png")
    run(flash, "wifi off\r", **net)


def test_wifi(flash):
    net = {"SIM_WIFI": "my home:secret-pass-1"}
    out = run(flash, 'wifi\rping mac\rwifi "my home"\rwrong-pass\rwifi nope\rsecret-pass-1\rwifi\r', **net)[1]
    for text in ("no saved network", "not connected (see wifi)", "wrong password, not saved",
                 "network not found, not saved"):
        assert text in out, (text, out)
    assert "wrong-pass" not in out and "secret-pass-1" not in out
    out = run(flash, 'wifi "my home"\rsecret-pasX\x7fs-1\rwifi\rping mac\rping nowhere\rping dead\r', **net)[1]
    for text in ("connected, ip 10.0.0.7", "my home: connected, ip 10.0.0.7", "mac (10.0.0.1): answer in 3 ms",
                 "nowhere: unknown host", "dead (10.0.0.1): no answer in 5 s"):
        assert text in out, (text, out)
    assert "secret" not in out
    assert b"secret-pass-1" in open(flash, "rb").read()[-4096:]
    # a new boot joins by itself; a failed try keeps the saved network
    out = run(flash, "wifi\rwifi other\r\rwifi\rls\r", **net)[1]
    assert out.count("my home: connected") >= 2 and "secret" not in out, out
    # not in range at boot: the shell works, and it joins when it appears
    out = run(flash, "wifi\r" + "echo waiting\r" * 3 + "wifi\r", SIM_WIFI_FROM="20000", **net)[1]
    assert out.index("my home: network not found") < out.index("my home: connected"), out
    assert "network forgotten" in run(flash, "wifi off\r", **net)[1]
    assert "no saved network" in run(flash, "wifi\r", **net)[1]
    assert b"secret-pass-1" not in open(flash, "rb").read()


def test_power_loss(flash):
    """Cut the power during every flash operation of a save: old or new, never anything else."""
    old = "old " * 700  # crosses a sector
    run(flash, "edit f\r" + old + CTRL_S + CTRL_Q + "echo keep > k\r")
    start = open(flash, "rb").read()
    change = "echo new >> f\r"
    ops = run(flash, change)[2]
    assert ops >= 10, ops
    new = old + "new\n"
    seen = set()
    for round_ in range(2):  # both directions: slot 0 -> 1 and 1 -> 0
        if round_:
            with open(flash, "wb") as f:
                f.write(start)
            run(flash, "echo x > x\r")
            start = open(flash, "rb").read()
        for n in range(1, ops + 1):
            with open(flash, "wb") as f:
                f.write(start)
            assert run(flash, change, cut=n)[0] == 9
            got = cat(flash, "f")
            assert got in (old + "\n", new), ("cut", n, got and got[-40:])
            assert cat(flash, "k") == "keep\n", ("cut", n)
            seen.add(got == new)
            run(flash, "echo after > a\r")  # still writable
            assert cat(flash, "a") == "after\n", ("cut", n)
    assert False in seen
    return ops


def test_old_layout(flash):
    """Files saved by the 512 KB layout (slots at 2 MB and 2.5 MB) are still there."""
    mb = 1 << 20
    run(flash, "echo one > f\r")
    first = open(flash, "rb").read()
    run(flash, "echo two >> f\r")
    second = open(flash, "rb").read()
    one, two = first[:4096], second[mb:mb + 4096]  # seq 1 and seq 2
    for at_2mb, at_2mb5, want in ((one, two, "one\ntwo\n"), (two, one, "one\ntwo\n"), (one, None, "one\n")):
        image = bytearray(b"\xff" * len(first))
        image[mb:mb + 4096] = at_2mb
        if at_2mb5:
            image[mb * 3 // 2:mb * 3 // 2 + 4096] = at_2mb5
        with open(flash, "wb") as f:
            f.write(image)
        assert cat(flash, "f") == want
        run(flash, "echo new >> f\r")
        assert cat(flash, "f") == want + "new\n"
        run(flash, "echo more >> f\r")
        assert cat(flash, "f") == want + "new\nmore\n"


def test_full(flash):
    line = "y" * 498
    run(flash, ("echo %s >> f0\r" % line) * 120)
    content = (line + "\n") * 119 + line
    out = run(flash, "".join("cp f0 f%d\r" % i for i in range(1, 21)) + "ls\r")[1]
    assert "no space" in out
    files = re.findall(r"(\d+)  (f\d+)", out)
    assert len(files) == 17 and all(s == "59880" for s, _ in files), files
    # fill what is left with small appends, then an editor save cannot fit
    out = run(flash, ("echo %s >> pad\r" % line) * 95)[1]
    assert "no space" in out
    pad = cat(flash, "pad")
    assert pad == "\n".join([line] * (len(pad) // 499)) + "\n"
    out = run(flash, "edit f0\r" + "z" * 600 + CTRL_S + CTRL_Q + CTRL_Q)[1]
    assert "SAVE FAILED: no space" in out
    assert cat(flash, "f0") == content + "\n" and cat(flash, "f7") == content + "\n"
    out = run(flash, "rm f1 f2\rcp f0 again\rls\r")[1]
    assert "no space" not in out and "again" in out


def test_hints(flash):
    """Ctrl-O: the small letter types the target, the capital acts, the screen comes back."""
    setup = "mkdir d\recho one > d/f\recho two >> d/f\rclear\recho see d/f:2\r"
    run(flash, setup)
    assert cat(flash, "d/f") == "one\ntwo\n"
    out = run(flash, "clear\recho see d/f\recho got \x0fa > g\r")[1]
    assert cat(flash, "g") == "got d/f\n", cat(flash, "g")
    run(flash, "clear\recho see d/f:2\r\x0fAX" + CTRL_S + CTRL_Q)
    assert cat(flash, "d/f") == "one\nXtwo\n", cat(flash, "d/f")
    shown = run(flash, "clear\recho see d/f\r\x0f1")[3]
    assert cells(shown) == cells(run(flash, "clear\recho see d/f\r")[3]), "labels left on the screen"
    labels = run(flash, "clear\rls\recho at 10.0.0.1 and me@host d/f\r\x0f")[3]
    png(labels, SCREEN.replace("screen", "hints"))


failed = 0
os.makedirs("build/sim", exist_ok=True)
for name, test in list(globals().items()):
    if not name.startswith("test_"):
        continue
    with tempfile.TemporaryDirectory() as tmp:
        try:
            result = test(os.path.join(tmp, "flash.bin"))
            if result:
                print("power loss: cut at each of %d flash operations, twice" % result)
        except Exception as e:
            failed += 1
            print("FAIL %s: %s" % (name, repr(e)[:1500]))
print("sim FAILED: %d" % failed if failed else "sim OK (screen: %s)" % SCREEN)
sys.exit(1 if failed else 0)
