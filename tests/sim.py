#!/usr/bin/env python3
"""Tests of the Pico code on the Mac. Usage: sim.py SIM. Saves build/sim/screen.png."""
import os, random, re, struct, subprocess, sys, tempfile, zlib
from concurrent.futures import ThreadPoolExecutor

SIM = os.path.abspath(sys.argv[1])
SCREEN = "build/sim/screen.png"
CTRL_S, CTRL_Q = "\x13", "\x11"


def run(flash, keys, cut=None, counts=None, **env):
    """Boots the simulated Pico on this flash and types keys. Returns (status, output, ops, ppm)."""
    with tempfile.TemporaryDirectory() as tmp:
        ppm = os.path.join(tmp, "s.ppm")
        p = subprocess.run([SIM, flash, ppm] + (["--cut", str(cut)] if cut else []),
                           input=keys.encode(), capture_output=True, timeout=30,
                           env={**os.environ, **env})
        assert p.returncode in (0, 9) and (p.returncode == 9) == bool(cut), (p.returncode, p.stderr[-2000:])
        image = open(ppm, "rb").read() if p.returncode == 0 else b""
        ops = re.search(rb"ops (\d+) erases (\d+)", p.stderr)
        if counts is not None:
            counts.append(int(ops.group(2)))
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


# The flash layout of flashfs.c, to put a test straight into the state it is about.
MB, PAGE, SECTOR = 1 << 20, 256, 4096


def put(flash, image):
    assert len(image) == 2 * MB + SECTOR
    with open(flash, "wb") as f:
        f.write(image)


def blank():
    return bytearray(b"\xff" * (2 * MB + SECTOR))


def directory(files, at):
    """files: {path: bytes, or None for a directory}, their data from slot offset `at`. (data, directory)"""
    data = records = b""
    for path, content in files.items():
        records += struct.pack("<BBHII", content is None, len(path), 0, at + len(data), len(content or b"")) + path.encode()
        data += content or b""
    return data, records


def header(magic, seq, body, dir_off, count, seed=0):
    h = struct.pack("<6I", magic, seq, len(body), dir_off, count, zlib.crc32(body))
    return h + struct.pack("<I", zlib.crc32(h, seed))


def pages(n):
    return (n + PAGE - 1) // PAGE * PAGE


def snapshot(image, slot, files, seq=1):
    """Puts a snapshot of files into the slot. Returns the state to append journal() to."""
    data, records = directory(files, PAGE)
    h = header(0x31534650, seq, data + records, PAGE + len(data), len(files))
    part = h.ljust(PAGE, b"\xff") + data + records
    image[slot * MB:slot * MB + len(part)] = part
    return {"slot": slot, "seq": seq, "crc": zlib.crc32(h[:24]), "end": pages(len(part)), "files": files}


def journal(image, state, junk):
    """An entry that changes no file but takes junk bytes: what a slot looks like after many saves."""
    at = state["end"]
    base = state["slot"] * MB
    old = image[base:base + at]
    count = len(state["files"])
    dir_off = struct.unpack("<I", old[12:16])[0]
    records = bytes(old[dir_off:dir_off + sum(12 + len(p) for p in state["files"])])
    body = b"j" * junk + records
    h = header(0x31454650, state["seq"] + 1, body, at + PAGE + junk, count, state["crc"])
    image[base + at:base + at + PAGE + len(body)] = h.ljust(PAGE, b"\xff") + body
    state.update(seq=state["seq"] + 1, crc=zlib.crc32(h[:24], state["crc"]), end=pages(at + PAGE + len(body)))


def nearly_full(slot, files, room):
    """A flash whose slot has `room` bytes left behind the journal (whole pages)."""
    image = blank()
    state = snapshot(image, slot, files)
    records = len(directory(files, 0)[1])
    journal(image, state, MB - room - state["end"] - PAGE - records)
    assert state["end"] == MB - room
    return bytes(image)


def files_on(flash, paths):
    """{path: content or None} as one fresh boot shows them (cat() does one)."""
    rest = run(flash, "".join("cat %s\r" % p for p in paths))[1]
    got = {}
    for p in paths:
        rest = rest.split("\r\x1b[%dC\n" % (7 + len(p)), 1)[1]
        body, rest = rest.split("\r/$ ", 1)
        got[p] = None if "no such file" in body else body
    return got


def sweep(flash, start, keys, paths, after="echo after > zz\r"):
    """Cut the power at every flash operation of keys: the files are the old or the new ones, and
    the next save works. Returns (old, new, ops)."""
    put(flash, start)
    old = files_on(flash, paths)
    ops = run(flash, keys)[2]
    new = files_on(flash, paths)
    assert old != new and ops, (old, new, ops)
    seen = []
    for n in range(1, ops + 1):
        put(flash, start)
        assert run(flash, keys, cut=n)[0] == 9
        got = files_on(flash, paths)
        assert got in (old, new), ("cut", n, got)
        seen.append(got == new)
        run(flash, after)
        assert cat(flash, "zz") == "after\n" and files_on(flash, paths) == got, ("after cut", n)
    assert not seen[0]
    return old, new, ops


FILES = {"/k": b"keep\n", "/f": b"old " * 700 + b"\n", "/d": None, "/d/x": b"ex\n" * 200, "/d/y": b"why\n"}
PATHS = ["k", "f", "d/x", "d/y", "e/x", "e/y", "new/n"]
BIG = b"".join(b"%07d\n" % i for i in range(768))  # 6 KB


def started(slot, files=FILES):
    image = blank()
    snapshot(image, slot, files)
    return bytes(image)


def used(flash, slot):
    return open(flash, "rb").read()[slot * MB:][:4] == b"PFS1"


def test_journal_save_cheap(flash):
    image = blank()
    snapshot(image, 0, {"/note": b"n" * 100, **{"/f%d" % i: b"z" * 10240 for i in range(50)}})
    put(flash, image)
    erases = []
    run(flash, "echo x >> note\r", counts=erases)
    assert erases[0] < 5 and not used(flash, 1), erases
    assert cat(flash, "note") == "n" * 100 + "x\n"


def cut_both_slots(flash, keys, paths=PATHS):
    for slot in (0, 1):
        put(flash, started(slot))
        run(flash, keys)
        assert not used(flash, 1 - slot), "copied where an append should do"
        sweep(flash, started(slot), keys, paths)


def test_journal_cut_save(flash):
    cut_both_slots(flash, "echo new >> f\r")


def test_journal_cut_rm(flash):
    cut_both_slots(flash, "rm d/y\r")


def test_journal_cut_mv_dir(flash):
    cut_both_slots(flash, "mv d e\r")


def test_journal_cut_mkdir(flash):
    """A directory is not something cat shows: the listing is the old or the new one."""
    for slot in (0, 1):
        put(flash, started(slot))
        old = run(flash, "ls\r")[1]
        ops = run(flash, "mkdir new\r")[2]
        new = run(flash, "ls\r")[1]
        assert old != new
        for n in range(1, ops + 1):
            put(flash, started(slot))
            run(flash, "mkdir new\r", cut=n)
            assert run(flash, "ls\r")[1] in (old, new), ("cut", n)
            run(flash, "mkdir new\recho n > new/n\r")
            assert files_on(flash, ["new/n", "d/y"]) == {"new/n": "n\n", "d/y": "why\n"}, ("cut", n)


def test_journal_cut_full_copy(flash):
    """The journal is full: the save copies the files to the other slot."""
    for slot in (0, 1):
        sweep(flash, nearly_full(slot, FILES, 8 * PAGE), "echo new >> f\r", PATHS)
        assert used(flash, 1 - slot)


def test_journal_cut_twice(flash):
    """A cut leaves a dirty tail, and the save after it is cut too."""
    change = "echo new >> f\r"
    for slot in (0, 1):
        put(flash, started(slot))
        ops = run(flash, change)[2]
        for n in (2, ops // 2, ops):
            put(flash, started(slot))
            run(flash, change, cut=n)
            # (half of a header page holds the whole header, so the last cut may give the new state)
            assert cat(flash, "f") in (FILES["/f"].decode(), FILES["/f"].decode() + "new\n")
            sweep(flash, open(flash, "rb").read(), change, PATHS)


def test_journal_cut_new_file_moves(flash):
    """A file that outgrows the slot while it is written goes on in the other one."""
    for slot in (0, 1):
        sweep(flash, nearly_full(slot, {"/big": BIG, "/k": b"keep\n"}, 16 * PAGE), "cp big two\r",
              ["big", "k", "two"])
        assert used(flash, 1 - slot) and cat(flash, "two") == BIG.decode()


def test_journal_no_room_for_directory(flash):
    """The new file's data just fits behind the journal, its directory does not."""
    sweep(flash, nearly_full(0, {"/big": BIG, "/k": b"keep\n"}, PAGE + len(BIG)), "cp big two\r", ["big", "k", "two"])
    assert used(flash, 1) and cat(flash, "two") == BIG.decode()


def test_journal_given_up(flash):
    """A command that fails leaves what it wrote behind the journal; the next save copes."""
    put(flash, started(0, {"/big": BIG, "/k": b"keep\n"}))
    run(flash, "cat big nothing > out\recho next >> k\r")
    assert files_on(flash, ["big", "k", "out"]) == {"big": BIG.decode(), "k": "keep\nnext\n", "out": None}


def test_journal_over_the_end(flash):
    put(flash, nearly_full(0, {"/k": b"keep\n"}, 20 * SECTOR))
    want = {"f%d" % i: "line %d\n" % i * 40 for i in range(40)}
    run(flash, "".join(("echo line %d >> %s\r" % (i, f)) * 40 for i, f in enumerate(want) if i < 4))
    run(flash, "".join("cp f%d f%d\recho line %d > f%d\r" % (i % 4, i, i, i) for i in range(4, 40)))
    for i in range(4, 40):
        want["f%d" % i] = "line %d\n" % i
    assert used(flash, 1)
    assert files_on(flash, list(want) + ["k"]) == {**want, "k": "keep\n"}


def test_journal_old_life(flash):
    """An entry an earlier life of the slot left right behind the snapshot is not taken."""
    def life(k):
        image = blank()
        k = k * (SECTOR - PAGE - len(directory({"/k": b""}, 0)[1]) - 1) + "\n"
        assert snapshot(image, 0, {"/k": k.encode()}, seq=7)["end"] == SECTOR
        put(flash, image)
        return k
    life("a")
    run(flash, "echo s > s\r")
    left = open(flash, "rb").read()[SECTOR:2 * SECTOR]
    k = life("b")
    image = bytearray(open(flash, "rb").read())
    image[SECTOR:2 * SECTOR] = left
    put(flash, image)
    assert files_on(flash, ["s", "k"]) == {"s": None, "k": k}
    run(flash, "echo new > n\r")
    assert files_on(flash, ["n", "k"]) == {"n": "new\n", "k": k}


def test_journal_damaged_entry(flash):
    """An entry whose data did not stay on the flash is not taken."""
    image = blank()
    end = snapshot(image, 0, FILES)["end"]
    put(flash, image)
    run(flash, "echo new >> f\r")
    image = bytearray(open(flash, "rb").read())
    assert image[end + PAGE] == ord("o")
    image[end + PAGE] = 0
    put(flash, image)
    assert cat(flash, "f") == FILES["/f"].decode()
    run(flash, "echo after > zz\r")
    assert files_on(flash, ["zz", "k"]) == {"zz": "after\n", "k": "keep\n"}


def test_journal_cut_full_rm(flash):
    """No room left even for a new directory: rm copies the files without the one."""
    for slot in (0, 1):
        sweep(flash, nearly_full(slot, FILES, PAGE), "rm d/y\r", PATHS)
        assert used(flash, 1 - slot)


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


def test_bt_alone_pairs(flash):
    out = run(flash, "ls\r", SIM_IDLE="5000", SIM_BT="1")[1]
    assert "connected" in out, out


def test_bt_alone_key_stops_and_stays(flash):
    out = run(flash, "echo kept\r", SIM_IDLE="5000")[1]
    assert "hold its pairing key" in out and "bt: stopped" in out and "\nkept" in out, out


def test_bt_alone_not_with_a_saved_one(flash):
    out = run(flash, "ls\r", SIM_IDLE="5000", SIM_BT="1", SIM_BT_SAVED="1")[1]
    assert "bt:" not in out, out


def test_bt_hint(flash):
    out = run(flash, "ls\r", SIM_IDLE="25000", SIM_BT_SAVED="1")[1]
    assert out.count("no keyboard? hold the white button 3 s") == 1, out


def test_bt_hint_not_after_a_key(flash):
    out = run(flash, "ls\r", SIM_IDLE="1000:25000", SIM_BT_SAVED="1")[1]
    assert "no keyboard?" not in out, out


def test_bt_button_pairs(flash):
    out = run(flash, "ls\r", SIM_IDLE="10000", SIM_BUTTON="4000", SIM_BT="1", SIM_BT_SAVED="1")[1]
    assert "found Fake Keyboard" in out and "connected" in out, out


def test_bt_button_short(flash):
    out = run(flash, "ls\r", SIM_IDLE="10000", SIM_BUTTON="2000", SIM_BT="1", SIM_BT_SAVED="1")[1]
    assert "bt:" not in out, out


def test_bt_button_while_waiting(flash):
    out = run(flash, "bt\r\x1b", SIM_BT_SAVED="1", SIM_IDLE="3000:12000", SIM_BUTTON="100000")[1]
    assert "connecting to" in out and "hold its pairing key" in out and "bt: stopped" in out, out


def test_bt_sound_pairs(flash):
    out = run(flash, "bt sound\r..", SIM_BT_SOUND="1")[1]  # keys are read, and ignored, while it waits
    for text in ("pairing mode", "found Fake Buds, pairing", "paired Fake Buds. music plays there now"):
        assert text in out, (text, out)


def test_bt_sound_q_stops(flash):
    out = run(flash, "bt sound\rqecho kept\r")[1]
    assert "bt: stopped" in out and "paired" not in out and "\nkept" in out, out


def test_bt_sound_off(flash):
    out = run(flash, "bt sound off\rbt\r\x1b", SIM_BT_SOUND_SAVED="1", SIM_BT_SAVED="1")[1]
    assert "headphones forgotten" in out and "music plays on" not in out, out


def test_bt_says_headphones(flash):
    out = run(flash, "bt\r\x1b", SIM_BT_SOUND_SAVED="1", SIM_BT_SAVED="1")[1]
    assert "bt: music plays on Fake Buds" in out, out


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


NOON = str(1798718400)  # 2026-12-31 12:00 UTC
HOME = {"SIM_WIFI": "home:secret-1"}


def test_clock_sets_itself(flash):
    run(flash, "wifi home\rsecret-1\r", **HOME)
    out = run(flash, "date\r", SIM_TIME=NOON, **HOME)
    assert "2026-12-31 12:00" in out[1], out[1]
    assert out[2] == 0, "it wrote to the flash"


def test_clock_from_the_network_in_the_time_zone(flash):
    run(flash, "tz -3\rwifi home\rsecret-1\r", **HOME)
    assert "2026-12-31 09:00" in run(flash, "date\r", SIM_TIME=NOON, **HOME)[1]


def test_new_time_zone_moves_the_network_time(flash):
    run(flash, "wifi home\rsecret-1\r", **HOME)
    out = run(flash, "tz 1\rdate\r", SIM_TIME=NOON, **HOME)[1]
    assert "UTC+1" in out and "2026-12-31 13:00" in out, out


def test_clock_set_by_hand_stays(flash):
    run(flash, "wifi home\rsecret-1\r", **HOME)
    out = run(flash, "date 2027-02-03 04:05\rtz 2\rdate\r", SIM_TIME=NOON, **HOME)[1]
    assert out.count("\n2027-02-03 04:05") == 2, out


def test_timer_goes_on_when_the_time_comes(flash):
    run(flash, "wifi home\rsecret-1\rtimer 10m tea\r", **HOME)
    out = run(flash, "timer\r", SIM_TIME=NOON, **HOME)[1]
    assert re.search(r"1 timer 10m \d\ds +tea", out), out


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
    for round_ in range(2):  # from a fresh slot, and again behind one more entry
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
    one, two = blank(), blank()
    snapshot(one, 0, {"/f": b"one\n"}, seq=1)
    snapshot(two, 0, {"/f": b"one\ntwo\n"}, seq=2)
    one, two = bytes(one[:4096]), bytes(two[:4096])
    for at_2mb, at_2mb5, want in ((one, two, "one\ntwo\n"), (two, one, "one\ntwo\n"), (one, None, "one\n")):
        image = blank()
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


GLYPHS = "ñÑáéíóúü¿¡─│┌┐└┘├┤┬┴┼█░·…←↑→↓"  # the cell codes 1.., as in src/glyphs.h


def shown(code):
    return GLYPHS[code - 1] if 0 < code <= len(GLYPHS) else chr(code)


def term(data):
    """The console as ssh uses it: (its answers, application arrows, 30 lines, the inverse cells)."""
    p = subprocess.run([SIM, "--term"], input=data if isinstance(data, bytes) else data.encode(),
                       capture_output=True, timeout=30)
    assert p.returncode == 0, p.stderr[-3000:]
    cells = p.stdout[-30 * 53:]
    answers, mode = p.stdout[:-30 * 53].rsplit(b"\n", 1)[0].rsplit(b"\n", 1)[0], p.stdout[:-30 * 53].rsplit(b"\n", 2)[1]
    rows = [cells[r * 53:(r + 1) * 53] for r in range(30)]
    inverse = {(r, c) for r in range(30) for c in range(53) if rows[r][c] & 128}
    return answers, mode == b"1", ["".join(shown(b & 127) for b in row).rstrip() for row in rows], inverse


E, REMOTE = "\x1b[", "\x1b[?7701h"  # ssh says: a remote shell


def shows(data, *lines):
    got = term(data)[2]
    want = list(lines) + [""] * (30 - len(lines))
    assert got == want, (data, got[:len(lines) + 2])


def test_term_moves(flash):
    shows(E + "2;3Ha" + E + "1Gb" + E + "4dc" + E + "Ed" + E + "Fe" + E + "1;5fz", "    z", "b a", "", "ec", "d")
    shows("abc" + E + "3D" + E + "2C!" + E + "20;20Hq" + E + "99A^", "ab!" + " " * 17 + "^", *[""] * 18, " " * 19 + "q")


def test_term_lines(flash):
    five = "".join("%s\r\n" % c for c in "abcd") + "e"
    shows(five + E + "2;1H" + E + "2L", "a", "", "", "b", "c", "d", "e")
    shows(five + E + "2;1H" + E + "2M", "a", "d", "e")
    shows(five + E + "2;4r" + E + "4;1H\n", "a", "c", "d", "", "e")  # the scrolling lines
    shows(five + E + "2;4r" + E + "2;1H\x1bM", "a", "", "b", "c", "e")
    shows(five + E + "2S", "c", "d", "e")
    shows(five + E + "1T", "", "a", "b", "c", "d", "e")


def test_term_cells(flash):
    shows("abcdef" + E + "1;2H" + E + "2@", "a  bcdef")
    shows("abcdef" + E + "1;2H" + E + "2P", "adef")
    shows("abcdef" + E + "1;2H" + E + "2X", "a  def")
    shows("abcdef" + E + "1;2H" + E + "4hXY" + E + "4lz", "aXYzcdef")
    shows("ab\r\ncd\r\nef" + E + "2;2H" + E + "1J", "", "", "ef")
    shows("-" + E + "4b", "-----")


def test_term_wrap(flash):
    shows("x" * 53 + E + "K", "x" * 53)  # the last column: the wrap waits
    shows("x" * 53 + "y", "x" * 53, "y")
    shows(E + "?7l" + "x" * 60 + "y", "x" * 52 + "y")
    shows(REMOTE + "x" * 53 + "\b!", "x" * 51 + "!x")


def test_term_inverse(flash):
    assert term(E + "1;31;7ma" + E + "27mb" + E + "0;10;7mc" + E + "md")[3] == {(0, 0), (0, 2)}
    # colours of every form are read past, their numbers are not attributes
    colours = E + "38;5;7ma" + E + "48;2;7;7;7mb" + E + "38:2::7:7:7mc" + E + "97;103md" + E + ";".join(["31"] * 40) + "me"
    got = term(colours)
    assert got[2][0] == "abcde" and not got[3], got[2:]


def test_term_screens(flash):
    for mode in ("47", "1047", "1049"):
        shows("shell" + E + "?%sh" % mode + E + "Hvim" + E + "?%sl" % mode, "shell")
    shows("here" + E + "?1049l", "here")  # never entered: nothing to bring back
    shows("a\x1b7" + E + "5;5Hb\x1b8c", "ac", "", "", "", "    b")


def test_term_swallowed(flash):
    shows("\x1b]0;title\x07a\x1bP1$r\x1b\\b\x1b_x\x1b\\c\x1b^y\x1b\\d\x1b=\x1b>\x1b F\x1b#8e" + E + "4 q" + E +
          "?2004h" + E + "!p" + E + ">4;2mf" + E + "22;0;0tg", "abcdefg")
    shows("\x1b[>\x1b[?1lok", "ok")  # vt220's own start-up string
    shows("ab" + E + "\r1Cz", "az")  # a control byte inside a sequence still works


def test_term_utf8(flash):
    shows(GLYPHS, GLYPHS)
    shows("╭━╗┃╌▀▒ ÀΩ’ ●⠋✓", "┌─┐│─█░ A?' ·*v")  # no picture of its own: the nearest
    shows("a\u0301b\ufe0f\u200bc", "abc")  # marks take no cell
    shows(b"a\xf1b\x80c", "a?b?c")  # latin-1 from a remote: shown as broken, the rest stays


def test_term_wide(flash):
    """CJK and emoji move the cursor two cells, as the server counts them."""
    shows("漢x😀y✅z", "? x? y? z")
    shows("x" * 52 + "漢", "x" * 52, "?")  # it does not fit: whole on the next line


def test_term_line_set(flash):
    shows("\x1b(0lqwqk\r\nx x x\r\ntqnqu\r\nmqvqj\x1b(B q", "┌─┬─┐", "│ │ │", "├─┼─┤", "└─┴─┘ q")


def test_typed_letters(flash):
    """A letter of two bytes is one step for the arrows and the erasing keys."""
    left = "\x1b[D"
    run(flash, "echo añ\x7fo > a\recho ñ > b" + left * 4 + "z\recho ñ > c" + left * 5 + "\x1b[3~y\r")
    got = [cat(flash, f).encode("latin1").decode() for f in "abc"]
    assert got == ["ao\n", "ñz\n", "y\n"], got


def test_alt_letters(flash):
    """Alt and a key types a Spanish letter, at the prompt, in a question and in the editor."""
    run(flash, "echo \x1bn\x1bN\x1ba\x1be\x1bi\x1bo\x1bu\x1by\x1b/\x1b1\x1bq. > a\redit b\r\x1bnx\x1b/" + CTRL_S + CTRL_Q)
    got = [cat(flash, f).encode("latin1").decode().rstrip() for f in "ab"]
    assert got == ["ñÑáéíóúü¿¡.", "ñx¿"], got
    run(flash, "edit p\rinput v\rprint v" + CTRL_S + CTRL_Q)
    out = run(flash, "run p\r\x1bnu\x7f\x7fo\x1bn\r")[1].encode("latin1").decode("utf-8", "replace")
    assert "\noñ" in out, out[-200:]  # one Backspace takes the whole letter


def test_editor_letters(flash):
    left = "\x1b[D"
    run(flash, "edit f\rañob\ncé" + left + "\x1b[3~x\x1b[A\x7f" + CTRL_S + CTRL_Q)
    got = cat(flash, "f").encode("latin1").decode()
    assert got.rstrip() == "aob\ncx", got


def test_editor_shows_letters(flash):
    """A file with Spanish letters shows them in the editor, in the same cells as plain ones."""
    for name, word in (("a", "ano"), ("b", "año")):
        run(flash, "edit %s\r%s\x13\x11" % (name, " ".join([word] * 20)))
    plain = run(flash, "clear\redit a\r")[3]
    spanish = run(flash, "clear\redit b\r")[3]
    diff = sum(x != y for x, y in zip(plain, spanish))
    assert 0 < diff < 4000, diff  # the tildes and the name, nothing shifted


def test_term_answers(flash):
    asked = E + "3;7H" + E + "6n" + E + "5n" + E + "c" + E + ">c"
    assert term(asked)[0] == b"", "answered while picoos itself is on screen"
    assert term(REMOTE + asked)[0] == b"\x1b[3;7R\x1b[0n\x1b[?62;1;6c\x1b[>1;10;0c"
    assert term(REMOTE + E + "?1h")[1] and not term(REMOTE + E + "?1h" + E + "?1l")[1]


def test_term_fuzz(flash):
    """Whatever comes, nothing is written outside the screen (asan and ubsan watch)."""
    rng = random.Random(1)
    parts = [E, "\x1b", "\x1b]", "\x1bP", ";", ":", "?", ">", " ", "7701h", "1049h", "1049l", "47h", "4h", "r", "\r", "\n",
             "\b", "\t", "65535", "999999999", "53", "30", "1", "0", "-", "é", "─", "漢", "́"]
    parts += list("ABCDEFGHIJKLMPSTXZ@`abcdefghlmnrsu78cM(")
    for _ in range(12):
        data = "".join(rng.choice(parts) if rng.random() < 0.9 else chr(rng.randrange(256))
                       for _ in range(6000)).encode("utf-8", "surrogatepass")
        term(data)
    term(rng.randbytes(40000))


def one(item):
    name, test = item
    with tempfile.TemporaryDirectory() as tmp:
        try:
            return name, test(os.path.join(tmp, "flash.bin")), None
        except Exception as e:
            return name, None, repr(e)[:1500]


failed = 0
os.makedirs("build/sim", exist_ok=True)
tests = [(n, t) for n, t in list(globals().items()) if n.startswith("test_")]
with ThreadPoolExecutor(6) as pool:
    for name, result, error in pool.map(one, tests):
        if error:
            failed += 1
            print("FAIL %s: %s" % (name, error))
        elif result:
            print("power loss: cut at each of %d flash operations, twice" % result)
print("sim FAILED: %d" % failed if failed else "sim OK (screen: %s)" % SCREEN)
sys.exit(1 if failed else 0)
