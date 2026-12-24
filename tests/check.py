#!/usr/bin/env python3
"""Drives the real binaries through a pseudo-terminal. Usage: check.py BIN..."""
import fcntl, http.server, os, pty, re, resource, select, shutil, struct, subprocess, sys, tempfile, termios, threading, time

UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
HOME, END, DEL = "\x1b[H", "\x1b[F", "\x1b[3~"
BS, SAVE, QUIT, EOL = "\x7f", "\x13", "\x11", "\r"
PROMPT = re.compile(rb"\$ \x1b\[K\r\x1b\[\d+C\Z")


class OS:
    def __init__(self, binary, root, fsize=None):
        def setup():
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
            if fsize is not None:
                resource.setrlimit(resource.RLIMIT_FSIZE, (fsize, fsize))
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            try:
                setup()
                os.execv(binary, [binary, "--root", root])
            finally:
                os._exit(127)
        os.set_blocking(self.fd, False)
        self.log = b""
        self.wait(PROMPT)

    def read(self, timeout):
        if not select.select([self.fd], [], [], timeout)[0]:
            return b""
        try:
            return os.read(self.fd, 65536)
        except OSError:
            return None

    def wait(self, pattern, start=0, timeout=10):
        end = time.time() + timeout
        while not pattern.search(self.log, start):
            data = self.read(max(0, end - time.time()))
            if not data:
                raise AssertionError("waiting for %r, got: %r" % (pattern.pattern, self.log[-1500:]))
            self.log += data

    def keys(self, text, expect):
        start = len(self.log)
        data = text.encode()
        end = time.time() + 10
        while data:  # read while writing, or both sides can block on a full pty
            r, w, _ = select.select([self.fd], [self.fd], [], max(0, end - time.time()))
            if r:
                got = self.read(0)
                if got is None:
                    break
                self.log += got
            elif w:
                data = data[os.write(self.fd, data[:64]):]
            else:
                raise AssertionError("cannot send keys, got: %r" % self.log[-1500:])
        self.wait(expect, start)
        return self.log[start:].decode("utf-8", "replace")

    def cmd(self, line):
        """Runs one command and returns what it printed."""
        out = self.keys(line + EOL, re.compile(rb"\n(.|\n)*" + PROMPT.pattern))
        return out.split("\n", 1)[1].rsplit("\r", 2)[0].replace("\r", "").removesuffix("\n")

    def edit(self, name):
        return self.keys("edit %s%s" % (name, EOL), re.compile(rb"\x1b\[\?25h"))

    def ed(self, keys, expect=rb"\x1b\[\?25h"):
        return self.keys(keys, re.compile(expect))

    def quit_editor(self, presses=1):
        return self.ed(QUIT * presses, rb"\x1b\[\?1049l(.|\n)*" + PROMPT.pattern)

    def close(self):
        os.write(self.fd, ("exit" + EOL).encode())
        while True:
            data = self.read(10)
            if not data:
                break
            self.log += data
        _, status = os.waitpid(self.pid, 0)
        os.close(self.fd)
        assert status == 0, "exit status %d: %r" % (status, self.log[-3000:])


def put(path, data):
    with open(path, "wb") as f:
        f.write(data)


def get(path):
    with open(path, "rb") as f:
        return f.read()


def test_commands(sh, root, out):
    assert "edit FILE" in sh.cmd("help")
    assert sh.cmd("pwd") == "/"
    assert sh.cmd("echo hello   world") == "hello world"
    assert sh.cmd("""echo "a  >  b" 'c "d"' e\\ f""") == 'a  >  b c "d" e f'
    assert sh.cmd("mkdir docs") == ""
    sh.cmd('echo one > "docs/my file"')
    sh.cmd('echo two>>"docs/my file"')
    assert sh.cmd('cat "docs/my file"') == "one\ntwo"
    sh.cmd("echo new >> docs/fresh")
    assert get(root + "/docs/fresh") == b"new\n"
    sh.cmd("cd docs")
    assert sh.cmd("pwd") == "/docs"
    sh.cmd('cp "my file" copy')
    sh.cmd("mv copy moved")
    listing = sh.cmd("ls")
    assert "moved" in listing and "my file" in listing and "copy" not in listing
    sh.cmd("cd ..")
    sh.cmd("cp docs/moved /")
    assert get(root + "/moved") == b"one\ntwo\n"
    assert "not empty" in sh.cmd("rm docs")
    sh.cmd('rm moved docs/moved docs/fresh "docs/my file"')
    sh.cmd("rm docs")
    assert os.listdir(root) == []
    assert "static RAM" in sh.cmd("mem")
    assert "\x1b[2J" in sh.cmd("clear")


def test_no_radio(sh, root, out):
    assert sh.cmd("wifi") == "wifi: needs the Pico"
    assert sh.cmd("bt") == "bt: needs the Pico"
    assert sh.cmd("wifi home") == "wifi: needs the Pico"
    assert sh.cmd("ping example.com") == "ping: needs the Pico"


def test_errors(sh, root, out):
    for line, message in [
        ("nope", "unknown command"), ("cat missing", "no such file"),
        ('echo "open', "missing closing quote"), ("echo a >", "missing file name"),
        ("ls > x", "only work with echo"), ("cp a", "needs SRC and DST"),
        ("rm /", "cannot remove"), ("echo x > " + "n" * 300, "too long"),
        ("mkdir " + "n" * 80, "too long"), ("cd " + "a/" * 200, "too long"),
        ("echo " + "a " * 100, "too many arguments"),
        ("echo " + "x" * 2000 + " > big", "line too long"),
    ]:
        got = sh.cmd(line)
        assert message in got, (line[:40], got)
    sh.cmd("echo keep > f")
    assert "same" in sh.cmd("cp f ./f")
    assert get(root + "/f") == b"keep\n"
    assert os.listdir(root) == ["f"]


def test_line_editing(sh, root, out):
    assert sh.cmd("echo ac" + LEFT + "b") == "abc"
    assert sh.cmd("echo abX" + BS + "c") == "abc"
    assert sh.cmd("xcho z" + HOME + DEL + "e" + END + "z") == "zz"
    assert sh.cmd(UP) == "zz"
    assert sh.cmd(UP + UP) == "abc"
    assert sh.cmd("echo draft" + UP + DOWN) == "draft"
    assert sh.cmd("echo one two\x17three") == "one three"  # Ctrl-W
    assert sh.cmd("echo one two\x1b\x7fsix") == "one six"  # Alt-Delete
    assert sh.cmd("junk\x15echo ok") == "ok"  # Ctrl-U (Cmd-Delete)
    assert sh.cmd("echo ac\x1b[1;3Db\x01\x05d") == "bacd"  # Alt-left, Ctrl-A, Ctrl-E


def test_do_words(sh, root, out):
    sh.cmd("echo hi > notes")
    assert "> ls" in sh.cmd("do show my files")
    assert "type: rm notes" in sh.cmd("do delete notes")
    assert os.path.exists(os.path.join(root, "notes"))  # a delete is only shown, never run
    assert "type: wifi NAME" in sh.cmd("do get me on wifi")
    for line in ["do whats the weather", "do tell me a joke", "do sing me a song", "do ", "do " + "x " * 400]:
        assert "> " not in sh.cmd(line), line  # not a command: nothing runs


def test_sandbox(sh, root, out):
    secret = os.path.join(out, "secret")
    os.symlink(out, os.path.join(root, "dirlink"))
    os.symlink(secret, os.path.join(root, "filelink"))
    sh.cmd("echo mine > mine")
    for line in [
        "cat ../secret", "cat /../secret", "cat a/../../secret", "cd ..", "ls ..",
        "echo bad > ../secret", "cp mine ../secret", "mv ../secret here", "rm ../secret",
        "mkdir ../newdir", "cat filelink", "cat dirlink/secret", "cd dirlink",
        "ls dirlink", "echo bad > filelink", "echo bad >> filelink",
        "echo bad > dirlink/secret", "cp mine filelink", "cp mine dirlink",
        "cp filelink stolen", "mv mine dirlink/x", "mv dirlink/secret here",
        "rm dirlink/secret", "mkdir dirlink/newdir", "edit filelink",
        "edit dirlink/secret", "edit ../secret",
    ]:
        got = sh.cmd(line)
        assert ("outside the root" in got or "links are not allowed" in got), (line, got)
        assert "TOPSECRET" not in got, line
    assert get(secret) == b"TOPSECRET\n"
    assert sorted(os.listdir(out)) == ["root", "secret"]
    assert sorted(os.listdir(root)) == ["dirlink", "filelink", "mine"]


def test_editor_round_trip(sh, root, out):
    sh.edit("note.txt")
    sh.ed("helo" + LEFT + "l" + END + EOL + "wrld" + HOME + RIGHT + "o")
    sh.ed(UP + HOME + ">" + DOWN + END + "!!" + BS)
    sh.ed(SAVE, rb"saved")
    sh.quit_editor()
    assert get(root + "/note.txt") == b">hello\nworld!"
    sh.edit("note.txt")
    sh.ed(DEL + "<")
    sh.ed(QUIT, rb"UNSAVED")
    sh.quit_editor()
    assert get(root + "/note.txt") == b">hello\nworld!", "discard must not save"
    assert os.listdir(root) == ["note.txt"]


def test_editor_scrolls(sh, root, out):
    put(root + "/long", b"".join(b"line%d\t%s\n" % (i, b"w" * 200) for i in range(100)))
    before = get(root + "/long")
    sh.edit("long")
    sh.ed(DOWN * 60 + END + "Z", rb"Ln 61")
    sh.ed(SAVE, rb"saved")
    sh.quit_editor()
    lines = before.split(b"\n")
    lines[60] += b"Z"
    assert get(root + "/long") == b"\n".join(lines)


def test_editor_size_limit(sh, root, out):
    big = b"x" * (64 * 1024 + 1)
    put(root + "/big", big)
    assert "larger than 64 KB" in sh.cmd("edit big")
    assert get(root + "/big") == big
    put(root + "/full", b"y" * (64 * 1024))
    sh.edit("full")
    sh.ed("z", rb"file is full")
    sh.ed(SAVE, rb"saved")
    sh.quit_editor()
    assert get(root + "/full") == b"y" * (64 * 1024)


def test_failed_save_keeps_data(sh, root, out):
    put(root + "/ro", b"original\n")
    os.chmod(root + "/ro", 0o444)
    sh.edit("ro")
    sh.ed("new")
    sh.ed(SAVE, rb"SAVE FAILED: permission denied")
    sh.ed(QUIT, rb"UNSAVED")
    sh.quit_editor()
    assert get(root + "/ro") == b"original\n"
    assert os.listdir(root) == ["ro"]


def test_disk_full_keeps_data(sh, root, out):
    """Files are limited to 100 bytes here, so writing more fails part way."""
    put(root + "/f", b"original\n")
    put(root + "/src", b"s" * 500)
    sh.edit("f")
    sh.ed("n" * 300)
    sh.ed(SAVE, rb"SAVE FAILED: no space")
    sh.quit_editor(2)
    assert "no space" in sh.cmd("cp src f")
    assert "no space" in sh.cmd("echo " + "e" * 200 + " >> f")
    assert get(root + "/f") == b"original\n"
    assert sorted(os.listdir(root)) == ["f", "src"]


def test_calc_and_programs(sh, root, out):
    assert sh.cmd("calc 2*(3+4)/5") == "2.8"
    assert "division by zero" in sh.cmd("calc 1/0")
    assert "too many brackets" in sh.cmd("calc " + "(" * 40 + "1")
    put(root + "/p", b'func show\n  print "n", n\nend\nn = 0\nwhile n < 3\n  n = n + 1\n'
        b'  if n == 2\n    show\n  else\n    print n ^ 2\n  end\nend\nprint nope\n')
    assert sh.cmd("run p") == "1\nn2\n9\nrun: line 13: unknown name"


def test_clock_and_alerts(sh, root, out):
    assert sh.cmd("date 2026-12-22 10:00") == "2026-12-22 10:00"
    assert "2026-12-23 07:30" in sh.cmd("alarm 07:30 daily wake")
    sh.cmd("cal add 2026-12-24 20:00 dinner")
    assert "cal add" in sh.cmd("cal add 2026-02-31 10:00 no")
    month = sh.cmd("cal")
    assert "December 2026" in month and "22*" in month and "dinner" in month
    sh.cmd("alarm rm 2")
    assert "dinner" not in sh.cmd("alarm") and b"wake" in get(root + "/.alarms")
    sh.cmd("timer 1s tea")
    sh.wait(re.compile(rb"timer: tea - press a key"), timeout=5)
    sh.keys("x", re.compile(rb""))  # closes the banner and is not typed
    assert sh.cmd("echo ok") == "ok"
    sh.cmd("note buy milk")
    sh.cmd("note and eggs")
    assert get(root + "/notes.txt") == b"buy milk\nand eggs\n"


def test_web(sh, root, out):
    page = (b"<html><head><title>t</title><script>var no;</script></head><body><nav>menu</nav>"
            b"<h1>Caf&eacute; &amp; t\xc3\xa9</h1><p>one <a href=\"two\">next</a></p>")
    web = http.server.HTTPServer(("127.0.0.1", 0), type("H", (http.server.BaseHTTPRequestHandler,), {
        "log_message": lambda *a: None,
        "do_GET": lambda h: (h.send_response(200), h.send_header("Content-Type", "text/html"), h.end_headers(),
                             h.wfile.write(b"<p>second page</p>" if h.path == "/two" else page))}))
    threading.Thread(target=web.serve_forever, daemon=True).start()
    try:
        shown = sh.keys("web http://127.0.0.1:%d/%s" % (web.server_port, EOL), re.compile(rb"q quit"))
        assert "Cafe & te" in shown and "next[1]" in shown and "menu" not in shown and "var no" not in shown, shown
        sh.keys("1" + EOL, re.compile(rb"second page(.|\n)*q quit"))
        sh.keys("b", re.compile(rb"Cafe(.|\n)*q quit"))
        sh.keys("q", PROMPT)
    finally:
        web.shutdown()
        web.server_close()


def test_do_apps(sh, root, out):
    assert "timer 1 set" in sh.cmd("do set a timer for ten minutes")
    assert sh.cmd("do calculate 12 times 15").endswith("180")
    assert "> cal" in sh.cmd("do show my calendar")
    sh.cmd("do remind me to buy milk")
    assert get(root + "/notes.txt") == b"buy milk\n"
    assert "timer 2 set" in sh.cmd("set a timer for five minutes")
    assert "> cal" in sh.cmd("show my calendar")
    sh.cmd("don't let me forget to pay rent")
    assert b"rent" in get(root + "/notes.txt")


FILES = {
    "notes.txt": "buy milk and eggs\ncall the dentist on friday\npay rent before the first\nthe wifi password is on the router\n",
    "trip.txt": "flight to Madrid leaves at 9:40\nhotel near the station\nbring the passport\n",
    "docs/recipes.txt": "pancakes: flour, milk, two eggs\ntomato soup with basil\n",
    "docs/car.txt": "oil change due in march\ntyre pressure 2.3 bar\ninsurance ends in june\n",
    "projects/pico.txt": "solder the screen wires\nflash the board\nbattery lasts 6 hours\n",
    "shopping.txt": "batteries\nsoap\ncoffee beans\n",
    ".ssh_key": "dentist secretkey\n",
}
# words typed -> the line that must be first ("" = not found)
SEARCHES = [
    ("dentist", "notes.txt:2"), ("dentsit", "notes.txt:2"), ("dentis", "notes.txt:2"), ("DENTIST", "notes.txt:2"),
    ("rent", "notes.txt:3"), ("router password", "notes.txt:4"), ("pasword", "notes.txt:4"),
    ("madrid flight", "trip.txt:1"), ("flihgt", "trip.txt:1"), ("hotel", "trip.txt:2"), ("passport", "trip.txt:3"),
    ("pasport", "trip.txt:3"), ("pancakes", "docs/recipes.txt:1"), ("pancaks eggs", "docs/recipes.txt:1"),
    ("tomatoe soup", "docs/recipes.txt:2"), ("basil", "docs/recipes.txt:2"), ("oil change", "docs/car.txt:1"),
    ("tire pressure", "docs/car.txt:2"), ("insurence", "docs/car.txt:3"), ("car insurance", "docs/car.txt:3"),
    ("where did i write about the dentist", "notes.txt:2"), ("solder", "projects/pico.txt:1"),
    ("batery hours", "projects/pico.txt:3"), ("coffee", "shopping.txt:3"), ("recipes", "docs/recipes.txt"),
    ("shoping", "shopping.txt"), ("doctor", ""), ("elephant", ""), ("zebra crossing", ""), ("secretkey", ""),
]


def test_find(sh, root, out):
    os.mkdir(root + "/docs")
    os.mkdir(root + "/projects")
    for name, text in FILES.items():
        put(os.path.join(root, name), text.encode())
    wrong = []
    for words, want in SEARCHES:
        got = sh.cmd("find " + words).split("\n")[0].lstrip("/")
        if got != (want or "not found"):
            wrong.append((words, want, got))
    said = sh.cmd("where did i write about the dentist?")
    assert "> find dentist" in said and "notes.txt:2" in said, said
    assert not wrong, "%d of %d searches wrong: %r" % (len(wrong), len(SEARCHES), wrong)


def check_ram(binary):
    """data + bss of the portable OS objects, against the budget and `mem`."""
    total = 0
    for name in ("main", "shell", "edit", "fs", "term", "keys", "net", "ssh", "clock", "lang", "web", "link", "find", "nl"):
        text = subprocess.check_output(["size", "-m", "build/%s.o" % name], text=True)
        total += sum(int(n) for n in re.findall(r"\(__DATA, __(?:data|bss|common)\): (\d+)", text))
    with tempfile.TemporaryDirectory() as tmp:
        sh = OS(binary, tmp)
        reported = int(re.search(r"total\s+(\d+)", sh.cmd("mem")).group(1))
        sh.close()
    print("static RAM: %d bytes measured, %d reported by mem, budget %d" % (total, reported, 120 * 1024))
    assert 64 * 1024 < total <= 120 * 1024
    assert abs(total - reported) <= 256, "mem is missing a static buffer"


def main():
    tests = [v for k, v in globals().items() if k.startswith("test_")]
    failed = 0
    for binary in sys.argv[1:]:
        binary = os.path.abspath(binary)
        for test in tests:
            out = tempfile.mkdtemp(prefix="picoos-")
            root = os.path.join(out, "root")
            os.mkdir(root)
            put(os.path.join(out, "secret"), b"TOPSECRET\n")
            sh = None
            try:
                limit = 100 if test is test_disk_full_keeps_data else None
                sh = OS(binary, root, limit)
                test(sh, root, out)
                sh.close()
            except Exception as e:
                failed += 1
                print("FAIL %s %s: %r" % (os.path.basename(binary), test.__name__, e))
                if sh:
                    os.kill(sh.pid, 9)  # our own child
            finally:
                shutil.rmtree(out)
        print("%s: %d tests run" % (os.path.basename(binary), len(tests)))
    check_ram(os.path.abspath(sys.argv[1]))
    print("FAILED: %d" % failed if failed else "OK")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
