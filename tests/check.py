#!/usr/bin/env python3
"""Drives the real binaries through a pseudo-terminal. Usage: check.py BIN..."""
import base64, concurrent.futures, ctypes, email, email.policy, email.utils, fcntl, gzip, hashlib, http.server, io, json, multiprocessing, os, pty, random, re, resource, select, shutil, socket, ssl, struct, subprocess, sys, tempfile, termios, threading, time, zipfile, zlib

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "pico"))
import update_files

UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
HOME, END, DEL = "\x1b[H", "\x1b[F", "\x1b[3~"
BS, SAVE, QUIT, EOL = "\x7f", "\x13", "\x11", "\r"
PROMPT = re.compile(rb"\$ \x1b\[K\r\x1b\[\d+C\Z")


class OS:
    def __init__(self, binary, root, fsize=None, expect=PROMPT):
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
        self.wait(expect)

    def read(self, timeout):
        """What comes next, already added to the log, so no caller can lose any of it."""
        if not select.select([self.fd], [], [], timeout)[0]:
            return b""
        try:
            data = os.read(self.fd, 65536)
        except OSError:
            return None
        self.log += data
        return data

    def wait(self, pattern, start=0, timeout=10):
        end = time.time() + timeout
        while not pattern.search(self.log, start):
            if not self.read(max(0, end - time.time())):
                raise AssertionError("waiting for %r, got: %r" % (pattern.pattern, self.log[-1500:]))
            for _ in range(64):  # all that is coming, then one look: each look reads the log again from `start`
                if not self.read(0.002):
                    break

    def keys(self, text, expect):
        start = len(self.log)
        data = text.encode()
        end = time.time() + 10
        while data:  # read while writing, or both sides can block on a full pty
            r, w, _ = select.select([self.fd], [self.fd], [], max(0, end - time.time()))
            if r:
                if self.read(0) is None:
                    break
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
        if self.log.endswith(b"ask> \x1b[K") or self.log.endswith(b"ask> "):
            self.keys(EOL, PROMPT)
        os.write(self.fd, ("exit" + EOL).encode())
        while self.read(10):
            pass
        end, done = time.time() + 5, 0
        while not done:
            done, status = os.waitpid(self.pid, os.WNOHANG)
            assert done or time.time() < end, "does not exit: %r" % self.log[-300:]
            if not done:
                time.sleep(0.002)
        os.close(self.fd)
        assert status == 0, "exit status %d: %r" % (status, self.log[-3000:])


def put(path, data):
    with open(path, "wb") as f:
        f.write(data)


def get(path):
    with open(path, "rb") as f:
        return f.read()


class serve:
    """A web server on this Mac: pages by path, or for a POST the next of the answers."""
    def __init__(self, pages, length=None, answers=()):
        self.asked, self.keys, left = [], [], list(answers)

        class H(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def reply(self, status, data):
                self.send_response(status)
                self.send_header("Content-Type", "text/html")
                self.send_header("Content-Length", str(length or len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_GET(self):
                data = pages.get(self.path.split("?")[0])
                self.reply(200 if data is not None else 404, data or b"")

            def do_POST(h):
                self.asked.append(json.loads(h.rfile.read(int(h.headers["Content-Length"]))))
                self.keys.append(h.headers["x-api-key"])
                data = left.pop(0)
                h.reply(400 if b'"error"' in data else 200, data)

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
        self.url = "http://127.0.0.1:%d" % self.server.server_port
        threading.Thread(target=self.server.serve_forever, args=(0.02,), daemon=True).start()

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.server.shutdown()
        self.server.server_close()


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
        ("ls | nope", "nope"), ("ls |", "needs a command on both sides"), ("ls | edit x", "or ask can stand"), ("edit x | wc", "needs the screen"), ("cp a", "needs SRC and DST"),
        ("rm /", "cannot remove"), ("echo x > " + "n" * 300, "too long"),
        ("mkdir " + "n" * 80, "too long"), ("cd " + "a/" * 200, "too long"),
        ("echo " + "a " * 200, "too many arguments"),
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


def test_apostrophe(sh, root, out):
    assert sh.cmd("echo what's new, don't stop James' car") == "what's new, don't stop James' car"
    assert sh.cmd("echo 'it's  done' año's") == "it's  done año's"
    assert sh.cmd("""echo don't 'a | b' x='c d'""") == "don't a | b x=c d"
    words = "and then " * 40 + "why"
    assert sh.cmd("echo " + words) == words
    sh.cmd("note don't forget")
    assert get(root + "/notes.txt") == b"don't forget\n"


def test_tab(sh, root, out):
    for name in "notes.txt", "news", "my file", ".hidden", "año", "añejo", "Ana's":
        put(root + "/" + name, name.encode() + b"\n")
    os.mkdir(root + "/docs")
    put(root + "/docs/plan", b"the plan\n")

    def typed(line):
        return sh.cmd(line).split("\n")[-1]


    assert typed("cat no\t") == "notes.txt"
    assert typed("cat do\tpl\t") == "the plan"  # into a directory
    assert typed("cat /docs/pl\t") == "the plan"
    assert typed("cat my\t") == "my file"  # the space is escaped
    assert typed('cat "my\t') == "my file"  # or the quote closed
    assert typed("cat An\t") == "Ana's"
    assert typed("cat a\tej\t") == "añejo"  # as far as they agree: añ
    assert typed("ech\t done") == "done"  # a command
    assert typed("echo x | gre\t x") == "x"
    listed = sh.cmd("cat n\t" + BS * 9)
    assert "news" in listed and "notes.txt" in listed and ".hidden" not in listed, listed
    assert typed("cat zz\t") == "cat: zz: no such file or directory"


def test_stop_loading(sh, root, out):
    silent = socket.create_server(("127.0.0.1", 0))  # takes the call, never answers
    url = "http://127.0.0.1:%d/" % silent.getsockname()[1]
    for key in "q", "\x1b", "\x03":
        sh.keys("get %s%s" % (url, EOL), re.compile(rb""))
        time.sleep(0.3)
        sh.keys(UP + "x", re.compile(rb""))  # an arrow is not Esc, a letter is not q
        assert "stopped" in sh.keys(key, PROMPT), repr(key)
    silent.close()


def test_do_words(sh, root, out):
    sh.cmd("echo hi > notes")
    assert "> ls" in sh.cmd("do show my files")
    assert "type: rm notes" in sh.cmd("do delete notes")
    assert os.path.exists(os.path.join(root, "notes"))  # a delete is only shown, never run
    assert "type: wifi NAME" in sh.cmd("do get me on wifi")
    for line in ["do whats the weather", "do tell me a joke", "do sing me a song", "do ", "do " + "x " * 400]:
        assert "> " not in sh.cmd(line), line  # not a command: nothing runs


SPOKEN = {  # what the server hears -> the line picoos makes of it ("" = nothing runs)
    "Show me videos about cooking.": "> yt cooking",
    "Show me some cooking videos.": "> yt cooking",
    "Can you find funny videos of cats, please?": "> yt funny cats",
    "Watch how to fix a bike.": "> yt how to fix a bike",
    "Search for Daft Punk on YouTube.": "> yt daft punk",
    "Search YouTube for pasta recipes.": "> yt pasta recipes",
    "Open YouTube and search for lo-fi beats.": "> yt lo fi beats",
    "Open YouTube.": "> yt",
    "Show me the trailer of Dune.": "> yt trailer of dune",
    "I want to hear some reggaeton.": "> music reggaeton",
    "Find my notes about the dentist.": "> find dentist",
    "Play the video of Thriller.": "> yt thriller",
    "Play Bohemian Rhapsody.": "> music bohemian rhapsody",
    "Play Video Killed the Radio Star.": "> music video killed the radio star",
    "Play the song Hello by Adele.": "> music hello by adele",
    "Play songs by Bad Bunny.": "> music bad bunny",
    "Play something by Queen.": "> music queen",
    "Put on some jazz music.": "> music jazz music",
    "I want to listen to Don't Stop Me Now.": "> music dont stop me now",
    "Play the album Thriller by Michael Jackson.": "> music album thriller by michael jackson",
    "Play Michael Jackson's album Thriller.": "> music album michael jacksons thriller",
    "Search for the artist Rosal\u00eda.": "> music artist rosal\u00eda",
    "Play a workout playlist.": "> music playlist workout",
    "Play some music.": "> music",
    "Show me pictures of the moon.": "> pins the moon",
    "Wake me up at half past six.": "> alarm 6:30",
    "Wake me up at 6:30.": "> alarm 6:30",
    "Set an alarm for 7 p.m.": "> alarm 19:00",
    "Set an alarm for quarter to eight in the evening.": "> alarm 19:45",
    "Set an alarm for seven thirty every day.": "> alarm 7:30 daily",
    "Set a 10-minute timer.": "> timer 10m",
    "Set a timer for an hour and a half.": "> timer 1h30m",
    "How much is twelve times nine?": "> calc 12*9",
    "How much is 12 \u00d7 9?": "> calc 12*9",
    "What is 20% of 150?": "> calc 20/100*150",
    "Make a folder for my music.": "> mkdir music",
    "Make a folder called holiday photos.": "> mkdir holiday-photos",
    "Remind me to buy milk.": "> note buy milk",
    "Show my files.": "> ls",
    "Delete notes.": "type: rm notes",
    "Disconnect from the Wi-Fi.": "",
    "My brother is coming on Sunday.": "",
    "Tell me a joke.": "",
}


def test_talk_needs_a_key(sh, root, out):
    assert "no key yet" in sh.cmd("talk")
    assert "key saved" in sh.keys("talk key" + EOL + "gsk-secret" + EOL, PROMPT)
    assert b"gsk-secret" not in sh.log and get(root + "/.talk_key") == b"gsk-secret"
    assert "talk: needs the Pico" in sh.cmd("talk")


def ask_test_talk(sh, root, out):
    """A pretend microphone and a pretend Groq: the sound arrives whole, and what was said is done."""
    asked, texts = [], []

    class Groq(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            asked.append((dict(self.headers), self.rfile.read(int(self.headers["content-length"]))))
            status, text = texts.pop(0)
            text = (" " + text + "\n").encode()
            self.send_response(status)
            self.send_header("content-length", str(len(text)))
            self.end_headers()
            self.wfile.write(text)

        def log_message(self, *_):
            pass

    web = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Groq)
    threading.Thread(target=web.serve_forever, daemon=True).start()
    noise = random.Random(1)
    sound = [noise.randrange(-20, 20) + (int(noise.gauss(0, 3000)) if 24000 <= i < 48000 else 0) for i in range(80000)]
    sound[30000:30800] = [noise.choice((-32768, 32767)) for _ in range(800)]  # the worst there is: it cannot be packed
    raw = struct.pack("<80000h", *sound)
    put(out + "/mic", raw)
    put(root + "/.talk_key", b"gsk-secret")
    put(root + "/.talk_url", b"http://127.0.0.1:%d/" % web.server_address[1])
    put(root + "/notes", b"x")
    os.environ["PICOOS_MIC"] = out + "/mic"
    try:
        me = OS(BINARY[0], root)
    finally:
        del os.environ["PICOOS_MIC"]
    wrong = []
    for text, line in SPOKEN.items():
        texts.append((200, text))
        shown = me.cmd("talk")
        did = [x for x in shown.split("\n") if x.startswith(("> ", "type: "))]
        if "you: " not in shown or (line not in did if line else any(x.startswith("> ") for x in did)):
            wrong.append((text, line, did))
    assert not wrong, wrong
    head, body = asked[0]
    assert head["authorization"] == "Bearer gsk-secret" and b"whisper-large-v3-turbo" in body
    edge = b"--" + head["content-type"].split("boundary=")[1].encode()
    flac = body[body.index(b"fLaC"):body.rindex(b"\r\n" + edge + b"--\r\n")]
    if shutil.which("ffmpeg"):
        put(out + "/a.flac", flac)
        pcm = subprocess.run(["ffmpeg", "-v", "error", "-xerror", "-err_detect", "explode", "-i", out + "/a.flac", "-f", "s16le", "-"],
                             check=True, capture_output=True)
        assert not pcm.stderr and len(pcm.stdout) > 48000 and pcm.stdout in raw, pcm.stderr
        at = raw.index(pcm.stdout) // 2
        assert at < 24000 and at + len(pcm.stdout) // 2 >= 48000, at  # all of the voice
    for status, why in (401, "key was not accepted"), (429, "used up"), (500, "said no (500)"):
        texts.append((status, "no"))
        assert why in me.cmd("talk")
    texts.append((200, ""))
    assert "heard no words" in me.cmd("talk")
    me.close()
    web.shutdown()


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
    sh.ed(QUIT, rb"unsaved")
    sh.quit_editor()
    assert get(root + "/note.txt") == b">hello\nworld!", "discard must not save"
    assert os.listdir(root) == ["note.txt"]


def test_editor_scrolls(sh, root, out):
    put(root + "/long", b"".join(b"line%d\t%s\n" % (i, b"w" * 200) for i in range(100)))
    before = get(root + "/long")
    sh.edit("long")
    sh.ed(DOWN * 60 + END + "Z", rb"ln 61")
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
    sh.ed(SAVE, rb"not saved: permission denied")
    sh.ed(QUIT, rb"unsaved")
    sh.quit_editor()
    assert get(root + "/ro") == b"original\n"
    assert os.listdir(root) == ["ro"]


def test_disk_full_keeps_data(sh, root, out):
    """Files are limited to 100 bytes here, so writing more fails part way."""
    put(root + "/f", b"original\n")
    put(root + "/src", b"s" * 500)
    sh.edit("f")
    sh.ed("n" * 300)
    sh.ed(SAVE, rb"not saved: no space")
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
    sh.keys("timer 1s tea" + EOL, re.compile(rb"timer: tea - press a key"))  # whole seconds: it can ring at once
    sh.keys("x", re.compile(rb""))  # closes the banner and is not typed
    assert sh.cmd("echo ok") == "ok"
    sh.cmd("note buy milk")
    sh.cmd("note and eggs")
    assert get(root + "/notes.txt") == b"buy milk\nand eggs\n"


def test_web(sh, root, out):
    page = (b"<html><head><title>t</title><script>var no;</script></head><body><nav>menu</nav>"
            b"<h1>Caf&eacute; &amp; t\xc3\xa9</h1><p>one <a href=\"two\">next</a></p>")
    with serve({"/": page, "/two": b"<p>second page</p>"}) as web:
        shown = sh.keys("web %s/%s" % (web.url, EOL), re.compile(rb"q quit"))
        assert "Café & té" in shown and "next[1]" in shown and "menu" not in shown and "var no" not in shown, shown
        sh.keys("1" + EOL, re.compile(rb"second page(.|\n)*q quit"))
        sh.keys("b", re.compile(rb"Caf\xc3\xa9(.|\n)*q quit"))
        sh.keys("q", PROMPT)


def test_web_keys(sh, root, out):
    """The keys of every app: hjkl, n p, g G, Esc."""
    page = b"<pre>" + b"".join(b"line%03d\n" % i for i in range(200)) + b"</pre>"
    with serve({"/": page}) as web:
        def top(keys):
            shown = sh.keys(keys, re.compile(rb"q quit"))
            return int(re.findall(r"line(\d+)", shown.split("\x1b[2J")[-1])[0])
        assert top("web %s/%s" % (web.url, EOL)) == 0
        assert top("j") == 1 and top("k") == 0
        page = top("n")
        assert page > 5 and top("p") == 0 and top("l") == page and top("h") == 0
        assert top("G") > 150 and top("g") == 0
        sh.keys("\x1b", PROMPT)


def test_web_in_a_pipe(sh, root, out):
    with serve({"/": b'<h1>Title</h1><p>one <a href="two">next</a></p>'}) as web:
        assert sh.cmd("web %s/ | grep next" % web.url).split("\n")[0].startswith("one next")
        assert "[1] %s/two" % web.url in sh.cmd("web %s/ | more" % web.url)


def test_get_keeps_every_byte(sh, root, out):
    data = bytes(range(256)) * 300
    with serve({"/a/b.bin": data}) as web:
        assert "b.bin: %d bytes" % len(data) in sh.cmd("get %s/a/b.bin?x=1" % web.url)
    assert get(root + "/b.bin") == data


def test_get_failed_keeps_the_old_file(sh, root, out):
    put(root + "/f", b"old")
    with serve({}) as web:
        assert "not found on the server" in sh.cmd("get %s/no f" % web.url)
    assert get(root + "/f") == b"old"


def test_get_cut_keeps_the_old_file(sh, root, out):
    put(root + "/f", b"old")
    with serve({"/cut": b"half"}, length=100) as web:
        assert sh.cmd("get %s/cut f" % web.url).startswith("get: ")
    assert get(root + "/f") == b"old"


def test_filters(sh, root, out):
    put(root + "/f", b"red\nGreen\nblue\ngreen tea\n")
    for line, want in [
        ("cat f | grep green", "Green\ngreen tea"), ("cat f | grep -v green", "red\nblue"),
        ("grep blue f", "blue"), ("cat f | head 2", "red\nGreen"), ("cat f | grep green | head 1", "Green"),
        ("cat f | more", "red\nGreen\nblue\ngreen tea"), ("echo a \\| b", "a | b"),
    ]:
        assert sh.cmd(line) == want, (line, sh.log[-200:])
    assert re.findall(r"\d+", sh.cmd("cat f | wc")) == ["4", "5", "25"]


def test_any_command_to_a_file(sh, root, out):
    sh.cmd("mkdir docs")
    sh.cmd("ls > list")
    assert b"docs" in get(root + "/list")
    sh.cmd("calc 6*7 >> list")
    assert get(root + "/list").endswith(b"42\n") and b"docs" in get(root + "/list")


def test_failed_command_keeps_the_old_file(sh, root, out):
    put(root + "/f", b"old")
    assert "no such file" in sh.cmd("cat missing > f")
    assert get(root + "/f") == b"old"


def test_pipe_onto_its_own_file(sh, root, out):
    put(root + "/f", b"b\na\n")
    sh.cmd("cat f | grep a > f")
    assert get(root + "/f") == b"a\n"


def says(text):
    return {"stop_reason": "end_turn", "content": [{"type": "text", "text": text}]}


def runs(command):
    return {"stop_reason": "tool_use", "content": [
        {"type": "thinking", "thinking": "", "signature": "s=="},
        {"type": "tool_use", "id": "t1", "name": "shell", "input": {"command": command}}]}


ASK, SURE = re.compile(rb"ask> "), re.compile(rb"run it\? ")


def claude(root, *answers):
    """A server that gives these answers in turn; web.asked is what it got."""
    web = serve({}, answers=[a if isinstance(a, bytes) else json.dumps(a).encode() for a in answers])
    put(root + "/.ask_key", b"test-key\n")
    put(root + "/.ask_url", web.url.encode() + b"/v1/messages")
    return web


def result(web):
    return web.asked[-1]["messages"][-1]["content"][0]["content"]


def ask_test_key_is_hidden_and_saved(sh, root, out):
    shown = sh.keys("ask key" + EOL + "test-secret" + EOL, re.compile(rb"key saved"))
    assert "test-secret" not in shown and get(root + "/.ask_key") == b"test-secret"


def ask_test_without_a_key(sh, root, out):
    assert "ask key" in sh.cmd("ask hello")


def ask_test_answers(sh, root, out):
    with claude(root, says("Hola \u2014 \"se\u00f1or\"\nbye")) as web:
        assert 'Hola - "señor"\r\nbye' in sh.keys("ask hi there" + EOL, ASK)
    assert web.asked[0]["model"] == "claude-opus-5-6" and web.keys == ["test-key"]
    assert web.asked[0]["messages"] == [{"role": "user", "content": "hi there"}]


def ask_test_next_question_sends_the_talk(sh, root, out):
    with claude(root, says("one"), says("two")) as web:
        sh.keys("ask a" + EOL, ASK)
        sh.keys("b" + EOL, ASK)
    assert web.asked[1]["messages"] == [{"role": "user", "content": "a"},
                                        {"role": "assistant", "content": says("one")["content"]}, {"role": "user", "content": "b"}]


def ask_test_reading_runs_at_once(sh, root, out):
    put(root + "/f", b'say "hi"\n')
    with claude(root, runs("cat f"), says("done")) as web:
        shown = sh.keys("ask read f" + EOL, ASK)
    assert "> cat f" in shown and "run it?" not in shown
    assert result(web) == 'say "hi"\n' and web.asked[1]["messages"][1]["content"] == runs("cat f")["content"]
    assert web.asked[1]["system"] == web.asked[0]["system"]


def ask_test_yes_writes(sh, root, out):
    with claude(root, runs('echo "a\nb" > new'), says("done")):
        sh.keys("ask write" + EOL, SURE)
        sh.keys("y", ASK)
    assert get(root + "/new") == b"a\nb\n"


def ask_test_asks_first(sh, root, out):
    """Whatever changes something, reads a hidden file or uses the network waits for a yes."""
    put(root + "/f", b"keep")
    risky = ["rm f", "ls > f", "cat /.ask_key", "grep t .ask_key", "cat f | grep e >> f", "web http://127.0.0.1:1/", "cp f g",
             "get http://127.0.0.1:1/ f"]
    with claude(root, *[runs(line) for line in risky], says("ok")) as web:
        sh.keys("ask go" + EOL, SURE)
        for line in risky[1:]:
            sh.keys("n", SURE)
            assert result(web) == "The user said no to this command.", line
        sh.keys("n", ASK)
    assert get(root + "/f") == b"keep" and "test-key" not in json.dumps(web.asked)


def ask_test_find_leaves_the_key_out(sh, root, out):
    with claude(root, runs("find test-key"), runs("ls"), says("ok")) as web:
        sh.keys("ask go" + EOL, ASK)
    assert not any("test-key" in m["content"][0]["content"] for m in web.asked[2]["messages"][2::2])


def ask_test_not_a_command_is_refused(sh, root, out):
    """The screen's own, itself, and plain words, which could mean anything."""
    lines = ["edit f", "ask me", "ls | ask me", "delete the file f"]
    with claude(root, *[runs(line) for line in lines], says("ok")) as web:
        sh.keys("ask go" + EOL, ASK)
    for m in web.asked[-1]["messages"][2::2]:
        said = m["content"][0]["content"]
        assert "not a command that can run here" in said or "not inside another command" in said, m


def ask_test_web_page_keeps_the_talk(sh, root, out):
    with serve({"/": b"<p>" + b"word " * 9000 + b"</p>"}) as page, \
            claude(root, runs("web %s/" % page.url), says("read it")) as web:
        sh.keys("ask read" + EOL, SURE)
        assert "read it" in sh.keys("y", ASK)
    assert result(web).startswith("word word") and "cut here" in result(web)
    assert web.asked[1]["messages"][0] == web.asked[0]["messages"][0]


def ask_test_piped_text(sh, root, out):
    put(root + "/f", b"x [1] \xff caf\xc3\xa9\n")
    with claude(root, says("ok")) as web:
        sh.keys("cat f | ask what is it" + EOL, ASK)
    assert web.asked[0]["messages"] == [{"role": "user", "content": "x [1] ? caf\u00e9\n\n\nwhat is it"}]


def ask_test_error_is_shown_and_forgotten(sh, root, out):
    with claude(root, {"type": "error", "error": {"message": "credit is too low"}}, says("ok")) as web:
        assert "credit is too low" in sh.keys("cat .ask_url | ask a" + EOL, ASK)
        sh.keys("b" + EOL, ASK)
    assert web.asked[1]["messages"] == [{"role": "user", "content": "b"}]


def ask_test_long_talk_stops_clean(sh, root, out):
    with claude(root, *[says("x" * 11000)] * 9) as web:
        for i in range(9):
            shown = sh.keys(("ask a" if not i else "b") + EOL, ASK)
            if "this talk is full" in shown:
                break
    assert i > 3 and "this talk is full" in shown and web.asked


def ask_test_broken_answers(sh, root, out):
    for bad in (b"", b"{", b'{"stop_reason":"tool_use","content":[{"type":"tool_use","id"', b"[[[[", b'"\\', b"<html>"):
        with claude(root, bad):
            assert "the server gave no answer" in sh.keys("ask a" + EOL, ASK)
            sh.keys(EOL, PROMPT)


CERT = []  # of the pretend mail server: certificate and key, made at the start


class mailbox:
    """A pretend IMAP and SMTP server with these messages, oldest first. box.said: what came; box.sent: what was sent.
    (Sign-in: only the password "good pass".) Its account is written to /.mail."""
    def __init__(self, root, *messages, host="127.0.0.1", starttls=False, refuse=None, sent=(), gmail=False,
                 folders=(b'(\\Sent) "/" "Env iados"',)):
        self.outbox, self.gmail, self.folders = sent, gmail, folders
        self.messages, self.said, self.sent, self.refuse = messages, [], [], refuse
        self.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.tls.load_cert_chain(*CERT)
        self.starttls, self.sockets = starttls, []
        self.imap, self.smtp = self.listen(self.imap_talk, True), self.listen(self.smtp_talk, not starttls)
        self.account = "me@x.org\ngood pass\n%s:%d\n%s:%d\n" % (host, self.imap, host, self.smtp)
        put(root + "/.mail", self.account.encode())

    def __enter__(self):
        return self

    def __exit__(self, *a):
        for s in self.sockets:
            s.close()

    def listen(self, talk, secure):
        server = socket.create_server(("127.0.0.1", 0))
        self.sockets.append(server)

        def client(c):
            try:
                c.settimeout(10)
                talk(self.tls.wrap_socket(c, server_side=True) if secure else c)
            except OSError:
                pass  # it left, or did not trust the certificate
            finally:
                c.close()

        def accept():
            while True:
                try:
                    c = server.accept()[0]
                except OSError:
                    return
                threading.Thread(target=client, args=(c,), daemon=True).start()
        threading.Thread(target=accept, daemon=True).start()
        return server.getsockname()[1]

    def imap_talk(self, c):
        f = c.makefile("rb")
        c.sendall(b"* OK ready\r\n")
        for line in f:
            line = line.decode().strip()
            self.said.append(line)
            word = line.split()[1]
            if word == "LOGIN" and not line.endswith('"good pass"'):
                c.sendall(b"a NO wrong password\r\n")
                continue
            if word in ("SELECT", "EXAMINE"):
                box, first = (self.messages, 101) if word == "SELECT" else (self.outbox, 201)
                c.sendall(b"* FLAGS (\\Seen)\r\n* %d EXISTS\r\n" % len(box))
            if word == "CAPABILITY":
                c.sendall(b"* CAPABILITY IMAP4rev1%s\r\n" % (b" X-GM-EXT-1" if self.gmail else b""))
            if word == "LIST":
                c.sendall(b"".join(b"* LIST %s\r\n" % f for f in (b'() "/" "INBOX"', *self.folders)))
            if " SEARCH " in line:  # by the first message's id, or (gmail) all of them
                name = re.findall(r'"(.*?)"', line)
                c.sendall(b"* SEARCH%s\r\n" % b"".join(b" %d" % (first + i) for i, text in enumerate(box)
                                                       if self.gmail or name[0].encode() in text))
            if "INTERNALDATE" in line:
                for uid in map(int, line.split()[3].split(",")):
                    text = box[uid - first]
                    at = email.utils.parsedate_to_datetime(re.search(rb"Date: (.*?)\r", text)[1].decode())
                    c.sendall(b'* 1 FETCH (UID %d FLAGS () INTERNALDATE "%s" RFC822.SIZE %d)\r\n'
                              % (uid, at.strftime("%e-%b-%Y %H:%M:%S %z").encode(), len(text)))
            if "(MESSAGE-ID" in line:
                n = int(line.split()[3]) - 101 if word == "UID" else int(line.split()[2]) - 1
                head = box[n].split(b"\r\n\r\n")[0] + b"\r\n\r\n"
                c.sendall(b"* %d FETCH (UID %d %sBODY[HEADER.FIELDS (X)] {%d}\r\n%s)\r\n"
                          % (n + 1, n + 101, b"X-GM-THRID 77 " if self.gmail else b"", len(head), head))
                c.sendall(b"a OK done\r\n")
                continue
            if "BODY.PEEK[]<0." in line:
                text = box[int(line.split()[3]) - first][:int(re.search(r"<0\.(\d+)>", line)[1])]
                c.sendall(b"* 1 FETCH (UID 1 BODY[]<0> {%d}\r\n%s)\r\n" % (len(text), text))
            if "HEADER.FIELDS" in line:
                low, high = map(int, line.split()[2].split(":"))
                for n in range(low, high + 1):
                    head = self.messages[n - 1].split(b"\r\n\r\n")[0] + b"\r\n\r\n"
                    c.sendall(b"* %d FETCH (UID %d FLAGS (%s) BODY[HEADER.FIELDS (FROM SUBJECT DATE)] {%d}\r\n%s)\r\n"
                              % (n, n + 100, b"" if n % 2 else b"\\Seen", len(head), head))
            elif "BODY[]" in line:
                n = int(line.split()[3]) - 100 if word == "UID" else int(line.split()[2])
                body = self.messages[n - 1]
                c.sendall(b"* %d FETCH (UID %d BODY[] {%d}\r\n%s)\r\n" % (n, n + 100, len(body), body))
            c.sendall(b"a OK done\r\n")

    def smtp_talk(self, c):
        f, secure = c.makefile("rb"), not self.starttls
        c.sendall(b"220 ready\r\n")
        while line := f.readline():
            line = line.decode().strip()
            self.said.append(("" if secure else "plain ") + line)
            word = line.split()[0]
            if word == self.refuse:
                c.sendall(b"550 not this one\r\n")
            elif word == "EHLO":
                c.sendall(b"250-hello\r\n250 AUTH PLAIN\r\n")
            elif word == "STARTTLS":
                c.sendall(b"220 go\r\n")
                c = self.tls.wrap_socket(c, server_side=True)
                f, secure = c.makefile("rb"), True
            elif word == "AUTH":
                good = base64.b64encode(b"\0me@x.org\0good pass").decode()
                c.sendall(b"235 in\r\n" if line.endswith(" " + good) else b"535 wrong password\r\n")
            elif word == "DATA":
                c.sendall(b"354 go\r\n")
                text = b""
                while not text.endswith(b"\r\n.\r\n"):
                    text += f.readline()
                self.sent.append(text[:-3])
                c.sendall(b"250 taken\r\n")
            else:
                c.sendall(b"250 ok\r\n")


def letter(body, headers="", sender="Ana P <ana@y.org>", subject="Hi"):
    head = "From: %s\nTo: me@x.org\nSubject: %s\nDate: Thu, 3 Dec 2026 10:00:00 +0000\nMessage-ID: <1@y.org>\n%s\n"
    return (head % (sender, subject, headers) + body).replace("\n", "\r\n").encode()


def draft(root, body="hello", to="ana@y.org", subject="Hi", more=""):
    put(root + "/mail.txt", ("To: %s\nCc: \nSubject: %s\n%s\n%s" % (to, subject, more, body)).encode())


SEND = re.compile(rb"send this to [^\n]*\? y yes, n no ")


def sends(sh):
    """`mail send` and y; what the screen says then."""
    sh.keys("mail send" + EOL, SEND)
    return sh.keys("y", PROMPT)


def reads(sh, root, message):
    with mailbox(root, message):
        return sh.cmd("mail 1 | grep -v zzz")


def mail_test_list(sh, root, out):
    with mailbox(root, letter("a", subject="old"), letter("b", subject="new")):
        shown = sh.cmd("mail").split("\n")
    assert shown[:2] == [" 1   3 Dec Ana P          new", " 2*  3 Dec Ana P          old"], shown


def mail_test_list_is_the_newest_15(sh, root, out):
    with mailbox(root, *[letter("", subject="n%d" % i) for i in range(1, 21)]):
        shown = sh.cmd("mail | grep Ana").split("\n")
    assert len(shown) == 15 and shown[0].endswith("n20") and shown[-1].endswith("n6"), shown


def mail_test_list_decodes_names(sh, root, out):
    with mailbox(root, letter("", sender="=?utf-8?B?Sm9zw6k=?= <j@y.org>", subject="=?iso-8859-1?q?ma=F1ana?=\n =?utf-8?q?_s=C3=AD?=")):
        assert "José           mañana sí" in sh.cmd("mail")  # the padding counts letters, not bytes


def mail_test_number_stays_on_its_message(sh, root, out):
    """A mail that comes after the list does not move the numbers."""
    with mailbox(root, letter("first"), letter("second")) as box:
        sh.cmd("mail")
        box.messages += (letter("third"),)
        assert "second" in sh.cmd("mail 1 | grep d")


def mail_test_opens_on_the_screen(sh, root, out):
    with mailbox(root, letter("the body")):
        shown = sh.keys("mail 1" + EOL, re.compile(rb"mail reply 1"))
        assert "Subject: Hi" in shown and "the body" in shown
        sh.keys("q", PROMPT)


def mail_test_quoted_printable(sh, root, out):
    shown = reads(sh, root, letter("ma=C3=B1=\nana =3D\n", "Content-Type: text/plain; charset=utf-8\nContent-Transfer-Encoding: quoted-printable\n"))
    assert "manana =" in shown.replace("\u00f1", "n"), shown


def mail_test_base64(sh, root, out):
    body = base64.encodebytes(b"one line\nand another that is long enough to be cut in two lines of base64\n").decode()
    shown = reads(sh, root, letter(body, "Content-Transfer-Encoding: base64\n"))
    assert "one line\nand another that is long enough to be cut in two lines of base64" in shown, shown


def mail_test_html(sh, root, out):
    shown = reads(sh, root, letter("<style>p{}</style><main><p>Tom &amp; <a href='https://y.org/a'>link</a>", "Content-Type: text/html\n"))
    assert "Subject: Hi" in shown and "Tom & " in shown and "https://y.org/a" in shown and "p{}" not in shown, shown


def mail_test_parts(sh, root, out):
    """The plain text inside two levels of parts, and nothing of the file after it."""
    parts = ("--A\nContent-Type: multipart/alternative; boundary=\"B b\"\n\n--B b\nContent-Type: text/plain\n\nplain one\n"
             "--B b\nContent-Type: text/html\n\n<b>html one</b>\n--B b--\n--A\nContent-Type: application/pdf\n\nFILE\n--A--\n")
    shown = reads(sh, root, letter(parts, "Content-Type: multipart/mixed;\n boundary=A\n"))
    assert "plain one" in shown and "html one" not in shown and "FILE" not in shown and "--" not in shown, shown


def mail_test_empty_plain_part_gives_the_html(sh, root, out):
    parts = "--A\n\n \n--A\nContent-Type: text/html\n\n<b>html one</b>\n--A--\n"
    assert "html one" in reads(sh, root, letter(parts, "Content-Type: multipart/alternative; boundary=A\n"))


def mail_test_only_a_file(sh, root, out):
    shown = reads(sh, root, letter("FILE", "Content-Type: text/plain\nContent-Disposition: attachment; filename=a.txt\n"))
    assert "(no text in this message)" in shown and "FILE" not in shown


def mail_test_long_message_is_cut(sh, root, out):
    with mailbox(root, letter("x" * 3000 + "\n" + "word word\n" * 9000)):
        sh.cmd("mail 1 > x")
    text = get(root + "/x")
    assert b"x" * 3000 in text and 24000 < len(text) < 25000, len(text)


def mail_test_no_escape_codes(sh, root, out):
    with mailbox(root, letter("a\x1b[2Jb", subject="=?utf-8?b?" + base64.b64encode(b"s\x1b]0;x").decode() + "?=")):
        assert "\x1b]0" not in sh.cmd("mail")
        assert "\x1b[2Jb" not in sh.keys("mail 1" + EOL, re.compile(rb"mail reply 1"))
        sh.keys("q", PROMPT)


def said(n, body, sender="Ana P <ana@y.org>", headers="", subject="Re: Hi", day=3):
    """Message n of a thread, sent n minutes after ten; every one but the first names the first."""
    text = letter(body, headers + ("References: <1@y.org>\n" if n > 1 else ""), sender, subject)
    return text.replace(b"<1@y.org>", b"<%d@y.org>" % n, 1).replace(b"3 Dec 2026 10:00", b"%d Dec 2026 10:%02d" % (day, n))


def thread(sh, root, *messages, n=1, **more):
    with mailbox(root, *messages, **more) as box:
        return sh.cmd("mail thread %d | grep -v zzz" % n), box


def mail_test_thread_oldest_first_with_mine(sh, root, out):
    """What I sent stands between the two it was written between; another thread stays out."""
    other = letter("not this").replace(b"<1@y.org>", b"<9@y.org>")
    shown, box = thread(sh, root, said(1, "first"), other, said(3, "third"), sent=(said(2, "second", "me@x.org"),))
    assert re.search(r"oldest message first.*Ana P.*first.*me@x.org.*second.*Ana P.*third", shown, re.S), shown
    assert "not this" not in shown and 'a EXAMINE "Env iados"' in box.said, (shown, box.said)


def mail_test_thread_gmail_goes_by_its_number(sh, root, out):
    shown, box = thread(sh, root, said(1, "first"), said(2, "second"), gmail=True)
    assert "a UID SEARCH X-GM-THRID 77" in box.said and "first" in shown and "second" in shown, (shown, box.said)


def mail_test_thread_sent_folder_by_name(sh, root, out):
    folders = (b'() "/" "Notes"', b'() "/" "Sent Messages"')
    assert "second" in thread(sh, root, said(1, "first"), sent=(said(2, "second"),), folders=folders)[0]


def mail_test_thread_without_a_sent_folder(sh, root, out):
    assert "first" in thread(sh, root, said(1, "first"), folders=())[0]


def mail_test_thread_time_zones(sh, root, out):
    early = said(2, "early").replace(b"+0000", b"+0200")
    shown = thread(sh, root, said(1, "late"), early)[0]
    assert shown.index("early") < shown.index("late"), shown


def mail_test_thread_to_myself_once(sh, root, out):
    assert thread(sh, root, said(1, "only"), sent=(said(1, "only"),))[0].count("only") == 1


def hides(sh, root, body, headers="", subject="Re: Hi"):
    shown = thread(sh, root, said(1, body, headers=headers, subject=subject))[0]
    return "[older text hidden]" in shown and "OLD" not in shown and "new" in shown, shown


def mail_test_thread_hides_the_quote(sh, root, out):
    ok, shown = hides(sh, root, "new\n\nOn Thu, 3 Dec 2026 at 10:00, Ana\n<ana@y.org> wrote:\n\n> OLD\n>\n> OLD\n")
    assert ok and "wrote" not in shown, shown


def mail_test_thread_hides_outlook_block(sh, root, out):
    ok, shown = hides(sh, root, "new\n\n________________________________\nFrom: Ana\nSent: Monday\nTo: me\n\nOLD\n")
    assert ok and "____" not in shown, shown


def mail_test_thread_hides_the_html_quote(sh, root, out):
    body = "<p>new</p><div>On Thu, 3 Dec 2026 Ana wrote:</div><blockquote>OLD</blockquote>"
    ok, shown = hides(sh, root, body, "Content-Type: text/html\n")
    assert ok, shown


def mail_test_thread_keeps_answers_between_quotes(sh, root, out):
    shown = thread(sh, root, said(1, "On 3 Dec Ana wrote:\n> one?\nyes\n> two?\nno\n"))[0]
    assert "one?" in shown and "yes" in shown and "two?" in shown and "hidden" not in shown, shown


def mail_test_thread_keeps_a_forward(sh, root, out):
    shown = thread(sh, root, said(1, "look\n\nFrom: Bo\nSent: Monday\n\nthe news\n", subject="Fwd: Hi"))[0]
    assert "the news" in shown and "hidden" not in shown, shown


def mail_test_thread_too_long_drops_the_oldest(sh, root, out):
    shown = thread(sh, root, *(said(n, "body%d " % n + "word " * 1800) for n in (1, 2, 3, 4)))[0]
    assert "older ones not shown" in shown and "body4" in shown and "body3" in shown and "body1" not in shown, shown[:300]
    assert shown.index("body3") < shown.index("body4")


def mail_test_thread_goes_on_after_a_big_file(sh, root, out):
    """Only the start of a message is asked for, and what is left of it is not taken for the next answer."""
    parts = "--A\n\nbig one\n--A\nContent-Type: application/pdf\n\n" + "a OK x\n" * 20000 + "--A--\n"
    shown = thread(sh, root, said(1, "first"), said(2, parts, headers="Content-Type: multipart/mixed; boundary=A\n"))[0]
    assert "first" in shown and "big one" in shown and "a OK" not in shown, shown


def mail_test_thread_counts_as_read(sh, root, out):
    assert "a UID STORE 102,101 +FLAGS.SILENT (\\Seen)" in thread(sh, root, said(1, "a"), said(2, "b"))[1].said


def mail_test_thread_of_a_message_without_an_id(sh, root, out):
    alone = letter("alone").replace(b"Message-ID: <1@y.org>\r\n", b"")
    assert "alone" in thread(sh, root, alone)[0]


def mail_test_thread_no_such_message(sh, root, out):
    assert "no message with that number" in thread(sh, root, said(1, "a"), n=7)[0]


def mail_test_to_ask(sh, root, out):
    with mailbox(root, letter("the body")), claude(root, says("short")) as web:
        sh.keys("mail 1 | ask summarize" + EOL, ASK)
    assert "the body" in json.dumps(web.asked[0]["messages"]) and "summarize" in json.dumps(web.asked[0]["messages"])


def mail_test_no_such_message(sh, root, out):
    with mailbox(root, letter("")):
        assert "no message with that number" in sh.cmd("mail 2")


def mail_test_wrong_password(sh, root, out):
    with mailbox(root, letter("")) as box:
        put(root + "/.mail", box.account.replace("good", "bad").encode())
        assert "wrong password" in sh.cmd("mail")


def test_mail_unknown_certificate(sh, root, out):
    """In both builds: the password does not go to a server that cannot prove its name."""
    with mailbox(root, letter(""), host="localhost") as box:
        assert "secure connection failed" in sh.cmd("mail") and box.said == []


def test_mail_without_an_account(sh, root, out):
    assert "mail login" in sh.cmd("mail")


def test_mail_login_microsoft(sh, root, out):
    assert "Microsoft takes no password" in sh.keys("mail login" + EOL + "me@hotmail.es" + EOL, PROMPT)


def mail_login(sh, box, password):
    imap, smtp = box.account.split("\n")[2:4]
    return sh.keys(EOL.join(["mail login", "me@x.org", imap, smtp, password, ""]), PROMPT)


def mail_test_login(sh, root, out):
    with mailbox(root) as box:
        os.remove(root + "/.mail")
        shown = mail_login(sh, box, "good pass")
    assert "signed in" in shown and "good pass" not in shown and get(root + "/.mail").decode() == box.account


def mail_test_login_pasted_unseen_spaces(sh, root, out):
    with mailbox(root) as box:
        os.remove(root + "/.mail")
        assert "signed in" in mail_login(sh, box, "\u200bgood\u00a0 pass\u00a0")
    assert get(root + "/.mail").decode() == box.account


def mail_test_login_refused_is_not_saved(sh, root, out):
    with mailbox(root) as box:
        os.remove(root + "/.mail")
        assert "wrong password" in mail_login(sh, box, "bad")
    assert not os.path.exists(root + "/.mail")


def mail_test_new(sh, root, out):
    with mailbox(root) as box:
        sh.keys("mail new ana@y.org" + EOL, re.compile(rb"subject: "))
        sh.ed("Hi there" + EOL)
        sh.ed("hello" + SAVE)
        sh.keys(QUIT, SEND)
        assert "sent" in sh.keys("y", PROMPT)
    sent = email.message_from_bytes(box.sent[0])
    assert (sent["From"], sent["To"], sent["Subject"]) == ("me@x.org", "ana@y.org", "Hi there")
    assert sent.get_payload(decode=True).strip() == b"hello" and not os.path.exists(root + "/mail.txt")


def mail_test_reply(sh, root, out):
    with mailbox(root, letter("how are you?\nbye", "Reply-To: \"P, Ana\" <other@y.org>\n")) as box:
        sh.keys("mail reply 1" + EOL, re.compile(rb"\x1b\[\?25h"))
        sh.ed("fine" + SAVE)
        sh.keys(QUIT, SEND)
        sh.keys("y", PROMPT)
    sent = email.message_from_bytes(box.sent[0])
    assert (sent["To"], sent["Subject"], sent["In-Reply-To"]) == ("other@y.org", "Re: Hi", "<1@y.org>")
    assert sent.get_payload(decode=True).split() == b"fine > how are you? > bye".split()


def mail_test_shows_what_it_sends(sh, root, out):
    with mailbox(root):
        draft(root, "the body", "Ana <ana@y.org>, bo@y.org")
        shown = sh.keys("mail send" + EOL, SEND)
        sh.keys("n", PROMPT)
    assert "To: ana@y.org, bo@y.org" in shown and "Subject: Hi" in shown and "the body" in shown
    assert "send this to ana@y.org, bo@y.org?" in shown


def mail_test_long_quote_keeps_what_was_written_in_sight(sh, root, out):
    with mailbox(root) as box:
        draft(root, "ok, eight\n\n" + "".join("> old line %d\n" % i for i in range(40)), subject="Dinner")
        shown = sh.keys("mail send" + EOL, SEND)
        sh.keys("n", PROMPT)
    last = shown.replace("\r", "").rsplit("without the quoted lines", 1)[1]
    assert "Subject: Dinner\n\nok, eight\n\n\nsend this to ana@y.org?" in last and "> old" not in last, last
    assert "> old line 39" in shown and not box.sent


def mail_test_no_does_not_send(sh, root, out):
    with mailbox(root) as box:
        draft(root)
        sh.keys("mail send" + EOL, SEND)
        assert "not sent" in sh.keys("n", PROMPT)
    assert box.said == [] and os.path.exists(root + "/mail.txt")


def mail_test_goes_to_everybody(sh, root, out):
    with mailbox(root) as box:
        put(root + "/mail.txt", b"To: Ana <ana@y.org>, bo@y.org\nCc: cy@y.org\nSubject: s\n\nb")
        sends(sh)
    assert [w for w in box.said if w.startswith("RCPT")] == ["RCPT TO:<%s@y.org>" % n for n in ("ana", "bo", "cy")]


def mail_test_text_arrives_as_written(sh, root, out):
    body = ".\n..dots\n" + "\u00f1 = long " * 200 + "\nend \n"
    subject = "ma\u00f1ana " * 12
    with mailbox(root) as box:
        draft(root, body, subject=subject)
        sends(sh)
    assert max(map(len, box.sent[0].split(b"\r\n"))) <= 78
    sent = email.message_from_bytes(box.sent[0], policy=email.policy.default)
    assert sent.get_content().replace("\r", "").rstrip("\n") == body.rstrip("\n") and sent["Subject"].strip() == subject.strip()


def mail_test_starttls(sh, root, out):
    """Port 587: nothing but the hello goes before TLS."""
    with mailbox(root, starttls=True) as box:
        put(root + "/.mail", (box.account.rstrip("\n") + "+\n").encode())
        draft(root)
        assert "sent" in sends(sh)
    assert [w for w in box.said if w.startswith("plain")] == ["plain EHLO [127.0.0.1]", "plain STARTTLS"] and box.sent


def mail_test_refused_keeps_the_text(sh, root, out):
    with mailbox(root, refuse="RCPT") as box:
        draft(root)
        assert "550 not this one" in sends(sh)
    assert not box.sent and os.path.exists(root + "/mail.txt")


def mail_test_bad_address(sh, root, out):
    with mailbox(root) as box:
        draft(root, to="ana@y.org> SIZE=1")
        assert "address in mail.txt is not right" in sh.cmd("mail send")
    assert box.said == []


def mail_test_new_asks_before_it_writes_over(sh, root, out):
    with mailbox(root):
        draft(root, "keep me")
        sh.keys("mail new b@y.org" + EOL, re.compile(rb"Write over it\?"))
        sh.keys("n", PROMPT)
    assert b"keep me" in get(root + "/mail.txt")


def test_mail_never_sends_in_a_pipe(sh, root, out):
    put(root + "/.mail", b"me@x.org\np\n127.0.0.1:1\n127.0.0.1:1\n")
    draft(root)
    for line in ("mail send > x", "mail new a@y.org | grep a", "mail reply 1 | wc", "mail login > x"):
        assert "needs the screen" in sh.cmd(line), line


def mail_test_ask_cannot_send(sh, root, out):
    """`ask` can run none of the forms that send, whatever the user would answer."""
    for line in ("mail send", "mail  send", "mail new a@y.org", "mail reply 1", "mail login", "mail send | wc"):
        with mailbox(root, letter("")) as box, claude(root, runs(line), says("done")) as web:
            draft(root)
            assert "run it?" not in sh.keys("ask x" + EOL, ASK), line
            sh.keys(EOL, PROMPT)
        assert "not a command that can run here" in result(web) and box.said == [], line


def mail_test_ask_reads_after_a_yes(sh, root, out):
    with mailbox(root, letter("the body")) as box, claude(root, runs("mail 1"), says("done")) as web:
        sh.keys("ask read it" + EOL, SURE)
        assert box.said == []
        sh.keys("y", ASK)
    assert "the body" in result(web)


def mail_test_ask_web_pages_ask_again_after_a_mail(sh, root, out):
    """The yes to all web pages ends when a mail is read: what it says could go out in an address."""
    page = "web http://127.0.0.1:1/"
    with mailbox(root, letter("the body")), claude(root, runs(page), runs("mail 1"), runs(page), says("done")):
        sh.keys("ask x" + EOL, SURE)
        sh.keys("a", SURE)
        sh.keys("y", SURE)
        sh.keys("n", ASK)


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


def ige(encrypt, key, iv, data):
    """AES-256 IGE with macOS's own AES, so that picoos is not checked against itself."""
    lib, out, n = ctypes.CDLL("/usr/lib/libSystem.dylib"), b"", ctypes.c_size_t()
    before, after = (iv[:16], iv[16:]) if encrypt else (iv[16:], iv[:16])
    xor = lambda a, b: bytes(x ^ y for x, y in zip(a, b))
    for i in range(0, len(data), 16):
        block = ctypes.create_string_buffer(16)
        assert not lib.CCCrypt(0 if encrypt else 1, 0, 2, key, ctypes.c_size_t(32), None, xor(data[i:i + 16], before),
                               ctypes.c_size_t(16), block, ctypes.c_size_t(16), ctypes.byref(n))
        before, after = xor(block.raw, after), data[i:i + 16]
        out += before
    return out


def tl(data):
    """Bytes the way Telegram writes them: length, bytes, zeros up to 4."""
    head = bytes([len(data)]) if len(data) < 254 else b"\xfe" + len(data).to_bytes(3, "little")
    return head + data + bytes(-len(head + data) % 4)


def untl(data):
    n, head = (data[0], 1) if data[0] < 254 else (int.from_bytes(data[1:4], "little"), 4)
    return data[head:head + n], data[head + n + -(head + n) % 4:]


sha1, sha256 = (lambda b: hashlib.sha1(b).digest()), (lambda b: hashlib.sha256(b).digest())
num = lambda n: n.to_bytes(256, "big")
ints = lambda *n: struct.pack("<%dI" % len(n), *n)
PRIMES = []
API_ID, API_HASH, PHONE, CODE = 1234567, "0123456789abcdef" * 2, "34600111222", "24680"
WHO = ints(0xda9b0d0d, 225, 0xc1cd5ea9, 0, API_ID) + b"".join(map(tl, (b"Raspberry Pi Pico 2 W", b"picoos", b"1", b"en", b"", b"en")))
WAYS = {  # how the code can be sent, and what picoos says about it
    "app": (ints(0x3dbb5986, 5), "to your other Telegram apps"), "sms": (ints(0xc000bba2, 5), "by SMS"),
    "call": (ints(0x5353e5a7, 5), "calls you"), "word": (ints(0xa416ac81, 1) + tl(b"s"), "words by SMS"),
    "phrase": (ints(0xb37794af, 0), "words by SMS"), "fragment": (ints(0xd9565c39) + tl(b"https://x.org/a") + ints(5), "fragment.com"),
    "mail": (ints(0xf450f59b, 8 | 16) + tl(b"a***@x.org") + ints(6, 86400, 1), "to your mail")}


class refuse(Exception):
    """Telegram's way to say no: a number and a word."""


class reader:
    def __init__(self, data):
        self.data = data

    def take(self, n):
        assert n <= len(self.data), "too short"
        said, self.data = self.data[:n], self.data[n:]
        return said

    def int(self):
        return struct.unpack("<I", self.take(4))[0]

    def long(self):
        return struct.unpack("<Q", self.take(8))[0]

    def text(self):
        said, self.data = untl(self.data)
        return said


def longs(*values):
    return b"".join(struct.pack("<q", v) for v in values)


def vector(items):
    return ints(0x1cb5c415, len(items)) + b"".join(items)


def words(text):
    return tl(text if isinstance(text, bytes) else text.encode())


class Talk:
    """One chat of the pretend Telegram. kind: "user", "chat" (small group), "group" (supergroup) or "channel"."""
    def __init__(self, kind, number, name, texts=(), unread=0, pinned=False, username="", me=False, deleted=False):
        self.kind, self.id, self.name, self.hash, self.unread, self.pinned = kind, number, name, number * 7919 + 2 ** 40, unread, pinned
        self.username, self.me, self.deleted, self.messages = username, me, deleted, []
        for text in texts:
            self.say(text)

    def say(self, text="", out=False, sender=0, date=None, media=b"", action=b"", fwd=""):
        """sender: who, in a group. Each message is a minute after the one before it."""
        number = self.messages[-1][0] + 1 if self.messages else 1
        date = date or 1700000000 + self.id % 1000 * 3600 + number * 60
        self.messages.append((number, date, text, out, sender, media, action, fwd))
        return self

    def peer(self):
        ctor = {"user": 0x59511722, "chat": 0x36c6019a}.get(self.kind, 0xa2a5371e)
        return ints(ctor) + longs(self.id)

    def card(self):
        """The user or chat object"""
        at = [words(self.username)] if self.username else []
        if self.kind == "user":
            first, _, last = self.name.partition(" ")
            flags = 1 | 2 * bool(first) | 4 * bool(last) | 8 * bool(at) | self.me << 10 | self.deleted << 13
            names = [words(n) for n in (first, last) if n]
            return ints(0x31774388, flags, 0) + longs(self.id, self.hash) + b"".join(names + at)
        if self.kind == "chat":
            return ints(0x41cbf256, 0) + longs(self.id) + words(self.name) + ints(0x37c1011c, 2, 0, 1)
        flags = 1 << 13 | (1 << 8 if self.kind == "group" else 1 << 5) | (1 << 6 if at else 0)
        return ints(0x1c32b11c, flags, 0) + longs(self.id, self.hash) + words(self.name) + b"".join(at) + ints(0x37c1011c, 0)

    def message(self, one):
        number, date, text, out, sender, media, action, fwd = one
        flags = (2 if out else 0) | (1 << 8 if sender else 0) | (1 << 9 if media else 0) | (4 if fwd else 0)
        head = ints(0x7a800e0a, flags, number) if action else ints(0x95ef6f2b, flags, 0, number)
        who = ints(0x59511722) + longs(sender) if sender else b""
        passed = ints(0x4e4df4bb, 1 << 5) + words(fwd) + ints(date) if fwd else b""
        return head + who + self.peer() + passed + ints(date) + (action or words(text) + media)


def cards(talks, senders=()):
    """The chats and users vectors of an answer"""
    every = [*talks, *senders]
    return vector([t.card() for t in every if t.kind != "user"]) + vector([t.card() for t in every if t.kind == "user"])


class telegram:
    """A pretend Telegram with two servers, 2 and 4, strict with all that picoos sends. spoil: what it does wrong, or what is
    special about the account. signed: picoos has a key that is signed in."""
    def __init__(self, root, spoil="", password=None, signed=True):
        while len(PRIMES) < 2:
            p = int(subprocess.check_output(["openssl", "prime", "-generate", "-bits", "1024"]))
            if p % 65537 != 1:
                PRIMES.append(p)
        self.spoil, self.password, self.wrong, self.asked, self.n = spoil, password, [], [], PRIMES[0] * PRIMES[1]
        self.known, self.signed, self.session, self.shift = {}, set(), None, {"ahead": 7200, "behind": -7200}.get(spoil, 0)
        self.unsaid, self.lost, self.count = set(), 0, 0  # lost: how many messages picoos can never confirm, set by a test
        self.connections, self.stop = 0, socket.socketpair()
        self.talks, self.people, self.found, self.limits, self.odd, self.drop = [], [], ([], []), [], b"", False  # people: senders in groups
        self.read_marks, self.push, self.push_after = [], None, "4423e6c5"  # read_marks: (chat, id); push: what comes unasked, set by a test
        self.outbox, self.refuse_send, self.lose_answer = {}, "", 0  # outbox: random id -> text
        self.mute = None  # an Event: set when a chat is asked for, which then gets no answer
        self.prime = int.from_bytes(bytes(int(b, 16) for b in re.findall(
            r"0x(\w\w)", re.search(r"dh_prime\[256\] = \{(.*?)\}", open("src/tg.c").read(), re.S)[1])), "big")
        self.servers = {socket.create_server(("127.0.0.1", 0)): dc for dc in (2, 4)}
        shown = self.n + 2 if spoil == "key" else self.n
        put(root + "/.tg_server", b"".join(b"127.0.0.1 %d %d %0512x\n" % (s.getsockname()[1], dc, shown) for s, dc in self.servers.items()))
        if signed:
            key = os.urandom(256)
            put(root + "/.tg", b"tg1\n" + ints(2, API_ID) + key)
            self.signed.add(self.learn(key, 2, os.urandom(8)))
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def __enter__(self):
        return self

    def __exit__(self, kind, *_):
        self.stop[1].send(b"x")
        self.thread.join(12)
        for s in (*self.servers, *self.stop):
            s.close()
        assert not self.wrong, (self.spoil, self.wrong)
        if not kind:
            assert len(self.unsaid) == self.lost, "not confirmed: %d, expected %d" % (len(self.unsaid), self.lost)

    def serve(self):
        while True:
            ready = select.select([self.stop[0], *self.servers], [], [])[0]
            if self.stop[0] in ready:
                return
            self.c, self.dc = ready[0].accept()[0], self.servers[ready[0]]
            self.connections += 1
            self.c.settimeout(10)
            try:
                with self.c, self.c.makefile("rb") as self.f:
                    self.talk()
            except (OSError, EOFError):
                pass
            except Exception as e:
                while e.__traceback__.tb_next:
                    e.__traceback__ = e.__traceback__.tb_next
                self.wrong.append("line %d: %r" % (e.__traceback__.tb_lineno, e))

    def now(self):
        return int(time.time()) + self.shift

    def packet(self, data):
        self.c.sendall(ints(len(data)) + data)

    def receive(self):
        head = self.f.read(4)
        if len(head) < 4:
            raise EOFError
        return self.f.read(struct.unpack("<I", head)[0])

    def learn(self, key, dc, salt):
        name = sha1(key)[-8:]
        self.known[name] = key, dc, salt
        return name

    def talk(self):
        assert self.f.read(4) == b"\xee" * 4
        data = self.receive()
        if self.spoil == "closed":
            return
        if self.spoil == "refused":
            return self.packet(struct.pack("<i", -404))
        if self.spoil == "huge":
            return self.c.sendall(b"\xff\xff\xff\x7f")
        if data[:8] == bytes(8):
            self.last = 0
            self.make_key(data)
            data = self.receive()
        while True:
            self.secret(data)
            data = self.receive()

    # ---- a new key ----

    def plain(self, data):
        self.packet(struct.pack("<QQI", 0, self.now() << 32 | 1, len(data)) + data)

    def ask(self, kind, data=None):
        data = data or self.receive()
        key, number, n = struct.unpack("<QQI", data[:20])
        assert not key and n == len(data) - 20 and number % 4 == 0 and number > self.last
        assert abs((number >> 32) - time.time()) < 15 * 3600  # picoos sends its local time
        self.last = number
        assert data[20:24] == ints(kind)
        return data[24:]

    def make_key(self, first):
        spoil, nonce, mine = self.spoil, self.ask(0xbe7e8ef1, first), os.urandom(16)
        if spoil == "short":
            return self.plain(ints(0x05162463) + nonce)
        p, q = 1229739323, 1402015859
        rsa = tl(num(self.n)) + tl(b"\1\0\1")
        said = bytes(16) if spoil == "nonce" else nonce
        self.plain(ints(0x05162463) + said + mine + tl((p * q).to_bytes(8, "big")) + struct.pack("<IIQ", 0x1cb5c415, 2, 7) + sha1(rsa)[-8:])

        data = self.ask(0xd712e4be)
        assert data[:32] == nonce + mine
        pp, data = untl(data[32:])
        qq, data = untl(data)
        assert (pp, qq) == (p.to_bytes(4, "big"), q.to_bytes(4, "big")) and data[:8] == sha1(rsa)[-8:]
        d = pow(65537, -1, (PRIMES[0] - 1) * (PRIMES[1] - 1))
        box = num(pow(int.from_bytes(untl(data[8:])[0], "big"), d, self.n))
        key = bytes(x ^ y for x, y in zip(box[:32], sha256(box[32:])))
        box = ige(False, key, bytes(32), box[32:])
        inner = box[:192][::-1]
        assert sha256(key + inner) == box[192:] and inner[:4] == ints(0xa9f55f95)
        a, inner = untl(inner[4:])
        b, inner = untl(inner)
        e, inner = untl(inner)
        assert a == (p * q).to_bytes(8, "big") and (b, e) == (pp, qq) and inner[:32] == nonce + mine
        new = inner[32:64]
        assert inner[64:68] == ints(self.dc)

        prime = self.prime - 2 if spoil == "prime" else self.prime
        secret = int.from_bytes(os.urandom(256), "big")
        half = {"small": 1, "big": self.prime - 1}.get(spoil) or pow(3, secret, self.prime)
        k1, k2, k3 = sha1(new + mine), sha1(mine + new), sha1(new + new)
        aes = k1 + k2[:12], k2[12:] + k3 + new[:4]
        answer = ints(0xb5890dba) + nonce + mine + ints(5 if spoil == "g" else 3) + tl(num(prime)) + tl(num(half)) + ints(self.now())
        answer = (bytes(20) if spoil == "hash" else sha1(answer)) + answer
        answer += os.urandom(-len(answer) % 16)
        self.plain(ints(0xd0e8075c) + nonce + mine + tl(ige(True, *aes, answer)))

        before, halves, self.last = 0, set(), 0  # from here on picoos goes by our clock, which may be behind its own
        while True:
            data = self.ask(0xf5045f1f)
            assert data[:32] == nonce + mine
            box = ige(False, *aes, untl(data[32:])[0])
            inner = box[20:]
            assert inner[:36] == ints(0x6643b654) + nonce + mine and struct.unpack("<Q", inner[36:44])[0] == before
            theirs, rest = untl(inner[44:])
            assert box[:20] == sha1(inner[:len(inner) - len(rest)]) and len(rest) < 16 and theirs not in halves
            halves.add(theirs)
            key = num(pow(int.from_bytes(theirs, "big"), secret, self.prime))
            name = sha1(key)
            again = spoil == "retry" and len(halves) == 1
            proof = bytes(16) if spoil == "proof" else sha1(new + (b"\2" if again else b"\1") + name[:8])[-16:]
            self.plain(ints(0x46dc1fb9 if again else 0x3bcbf734) + nonce + mine + proof)
            if not again:
                break
            before = struct.unpack("<Q", name[:8])[0]
        self.learn(key, self.dc, bytes(x ^ y for x, y in zip(new, mine[:8])))

    # ---- messages with a key ----

    def keys(self, name, x):
        a, b = sha256(name + self.key[x:x + 36]), sha256(self.key[40 + x:76 + x] + name)
        return a[:8] + b[8:24] + a[24:], b[:8] + a[8:24] + b[24:]

    def send(self, *messages, number=None, session=None, spoil=""):
        """Messages are pairs: the bytes, and 1 if picoos must confirm it. Several go in one container."""
        numbered = []
        for body, counts in messages:
            self.count += 1
            numbered.append((number or self.now() << 32 | self.count * 4 + 1, self.told * 2 + counts, body))
            self.told += counts
            if counts and not number:
                self.unsaid.add(numbered[-1][0])
        if len(numbered) > 1:
            self.count += 1
            both = b"".join(struct.pack("<QII", n, c, len(b)) + b for n, c, b in numbered)
            numbered = [(self.now() << 32 | self.count * 4 + 1, self.told * 2, ints(0x73f1f8dc, len(messages)) + both)]
        number, count, body = numbered[0]
        size = len(body) + (4096 if spoil == "length" else 0)
        data = self.salt + (session or self.session) + struct.pack("<QII", number, count, size) + body
        data += os.urandom(12 + -(len(data) + 12) % 16)
        name = sha256(self.key[96:128] + data)[8:24]
        data = self.key_id + name + ige(True, *self.keys(name, 8), data)
        self.packet(data[:-1] + bytes([data[-1] ^ 1]) if spoil == "tampered" else data)
        return data

    def secret(self, data):
        self.key_id = data[:8]
        if self.key_id not in self.known or self.known[self.key_id][1] != self.dc or self.spoil == "lost":
            self.packet(struct.pack("<i", -404))
            raise EOFError
        self.key, _, self.salt = self.known[self.key_id]
        name, data = data[8:24], ige(False, *self.keys(data[8:24], 0), data[24:])
        assert sha256(self.key[88:120] + data)[8:24] == name
        new = data[8:16] != self.session
        if new:
            self.session, self.last, self.sent, self.told = data[8:16], 0, 0, 0
        number, count, n = struct.unpack("<QII", data[16:32])
        assert number > self.last and number % 4 == 0 and 12 <= len(data) - 32 - n < 28
        self.last, r = number, reader(data[32:32 + n])
        if data[32:36] == ints(0x62d6b459):  # msgs_ack
            r.int()
            assert count == self.sent * 2 and r.int() == 0x1cb5c415
            for _ in range(r.int()):
                self.unsaid.remove(r.long())
            assert not r.data
            return
        assert count == self.sent * 2 + 1
        self.sent += 1
        late = self.now() - (number >> 32)
        if late > 300 or late < -30 or self.spoil == "clock":
            return self.send((struct.pack("<IQII", 0xa7eff811, number, count, 16 if late > 0 else 17), 0))
        if self.spoil == "number":
            return self.send((struct.pack("<IQII", 0xa7eff811, number, count, 32), 0))
        if data[:8] != self.salt or (self.spoil == "salt" and not self.asked):
            self.asked += ["salt"] * (data[:8] == self.salt)
            self.learn(self.key, self.dc, os.urandom(8))
            old = self.salt
            self.send((struct.pack("<IQII", 0xedab447b, number, count, 48) + self.known[self.key_id][2], 0))
            return
        said = self.question(r)
        if self.mute and self.asked[-1] == "4423e6c5":
            return self.mute.set()
        if self.spoil == "gzip":
            said = ints(0x3072cfa1) + tl(gzip.compress(said))
        if self.spoil in GZIPS:
            said = ints(0x3072cfa1) + tl(GZIPS[self.spoil]())
        said = struct.pack("<IQ", 0xf35c6d01, number) + said
        if self.spoil == "old":
            for off in (-400, 400):
                self.send((said[:12] + ints(0x2144ca19, 500) + tl(b"OLD"), 1), number=self.now() + off << 32 | 1)
        if self.spoil == "copy":
            self.packet(self.send((ints(0xe317af7e), 1)))  # to be confirmed once
        both = [(struct.pack("<IQQ", 0x9ec20908, number, 1) + self.salt, 1)] * new + [(said, 1)]
        if self.spoil == "apart":
            for one in both:
                self.send(one)
        else:
            self.send(*both, session=bytes(8) if self.spoil == "session" else None, spoil=self.spoil)
        if self.push and self.asked[-1] == self.push_after:  # by itself after a chat was loaded: something happens, and Telegram says so
            happen, self.push = self.push, None
            happen()
            self.send((ints(0xe317af7e), 1))  # updatesTooLong

    def question(self, r):
        assert r.take(len(WHO)) == WHO
        kind = "%08x" % r.int()
        self.asked.append(kind)
        try:
            said = getattr(self, "on_" + kind)(r)
            assert not r.data
            return said
        except refuse as e:
            return struct.pack("<Ii", 0x2144ca19, e.args[0]) + tl(e.args[1].encode())

    # ---- what Telegram can do ----

    def on_a677244f(self, r):  # auth.sendCode
        assert (r.text(), r.int(), r.text()) == (PHONE.encode(), API_ID, API_HASH.encode()) and (r.int(), r.int()) == (0xad253d78, 0)
        if self.spoil == "flood":
            raise refuse(420, "FLOOD_WAIT_300")
        if self.spoil == "round" or (self.spoil == "moved" and self.dc == 2):
            raise refuse(303, "PHONE_MIGRATE_%d" % (6 - self.dc))
        if self.spoil == "nowhere":
            raise refuse(303, "PHONE_MIGRATE_9")
        if self.spoil == "money":
            return ints(0xf8827ebf) + tl(b"x")
        way = {"set up": ints(0xa5491dea, 0), "strange": ints(0x12345678)}.get(self.spoil) or WAYS.get(self.spoil, WAYS["app"])[0]
        self.hash = os.urandom(9).hex().encode()
        return ints(0x5e002502, 2 | 4) + way + tl(self.hash) + ints(0x72a3158c, 60)

    def welcome(self):
        self.signed.add(self.key_id)
        return struct.pack("<IIIQ", 0x2ea2c0d4, 0, 0xd3bc4b7a, 1)

    def on_8d52a951(self, r):  # auth.signIn
        flags = r.int()
        assert flags == (2 if self.spoil == "mail" else 1) and (r.text(), r.text()) == (PHONE.encode(), self.hash)
        assert flags == 1 or r.int() == 0x922e55a9
        if r.text() != CODE.encode():
            raise refuse(400, "PHONE_CODE_INVALID")
        if self.password:
            raise refuse(401, "SESSION_PASSWORD_NEEDED")
        return ints(0x44747e9a, 0) if self.spoil == "no account" else self.welcome()

    def on_548a30f5(self, r):  # account.getPassword
        self.salts, self.b, self.srp, g = (os.urandom(40), os.urandom(16)), int.from_bytes(os.urandom(256), "big"), os.urandom(8), 3
        one = lambda data, salt: sha256(salt + data + salt)
        x = one(one(self.password.encode(), self.salts[0]), self.salts[1])
        self.v = pow(g, int.from_bytes(one(hashlib.pbkdf2_hmac("sha512", x, self.salts[0], 100000), self.salts[1]), "big"), self.prime)
        k = int.from_bytes(sha256(num(self.prime) + num(g)), "big")
        self.half = {"B 0": 0, "B prime": self.prime, "B small": 5}.get(self.spoil, (k * self.v + pow(g, self.b, self.prime)) % self.prime)
        prime = self.prime - 2 if self.spoil == "other prime" else self.prime
        algo = ints(0x3a912d4a) + tl(self.salts[0]) + tl(self.salts[1]) + ints(5 if self.spoil == "other g" else g) + tl(num(prime))
        return ints(0x957b50fb, 4 | 8) + algo + tl(num(self.half)) + self.srp + tl(b"my\x1b dog") + algo + ints(0x4a82327e) + tl(os.urandom(256))

    def on_d18b4d16(self, r):  # auth.checkPassword
        assert r.int() == 0xd27ff082 and r.take(8) == self.srp
        theirs, proof = r.text(), r.text()
        a, u = int.from_bytes(theirs, "big"), int.from_bytes(sha256(theirs + num(self.half)), "big")
        assert len(theirs) == 256 and 1 < a < self.prime - 1
        shared = sha256(num(pow(a * pow(self.v, u, self.prime), self.b, self.prime)))
        mix = bytes(x ^ y for x, y in zip(sha256(num(self.prime)), sha256(num(3))))
        if proof != sha256(mix + sha256(self.salts[0]) + sha256(self.salts[1]) + theirs + num(self.half) + shared):
            raise refuse(400, "PASSWORD_HASH_INVALID")
        return self.welcome()

    def need_sign_in(self):
        if self.key_id not in self.signed or self.spoil == "ended":
            raise refuse(401, "AUTH_KEY_UNREGISTERED")

    def on_edd4882a(self, r):  # updates.getState
        self.need_sign_in()
        return ints(0xa56c2a3e, 1, 0, self.now(), 1, 0)

    def peer_of(self, r):
        """Reads an InputPeer; the hash must be the one that was given out"""
        ctor = r.int()
        if ctor == 0x7f3b18ea:
            return None
        number = r.long()
        kinds = {0xdde8a54c: ("user",), 0x35a95cb9: ("chat",), 0x27bcbbfc: ("group", "channel")}[ctor]
        talk, = [t for t in self.talks + self.people if t.id == number and t.kind in kinds]
        assert ctor == 0x35a95cb9 or r.long() == talk.hash
        return talk

    def on_a0f4cb4f(self, r):  # messages.getDialogs
        self.need_sign_in()
        flags, folder, date, number = r.int(), r.int(), r.int(), r.int()
        after, limit = self.peer_of(r), r.int()
        if self.drop:
            self.drop = False
            raise EOFError  # the line breaks: no answer
        assert flags & ~1 == 2 and folder == 0 and r.long() == 0 and 0 < limit <= 100
        self.limits.append(limit)
        every = [t for t in self.talks if not t.pinned]
        if after:
            assert (number, date) == after.messages[-1][:2]
            every = every[every.index(after) + 1:]
        if not flags & 1:  # pinned ones come first whatever the offset
            every = [t for t in self.talks if t.pinned] + every
        shown = every[:limit]
        dialogs = [ints(0xfc89f7f3, 4 if t.pinned else 0) + t.peer() + ints(t.messages[-1][0], 0, 0, t.unread, 0, 0, 0, 0x99622c0c, 0)
                   for t in shown]
        head = ints(0x71e094f3, len(every)) if len(every) > len(shown) else ints(0x15ba6c40)
        tops = [t.message(t.messages[-1]) for t in shown]
        return head + vector(dialogs) + vector(tops) + cards(shown, self.people) + self.odd

    def on_4423e6c5(self, r):  # messages.getHistory: the newest first
        self.need_sign_in()
        talk = self.peer_of(r)
        offset, date, add, limit, top, low = (struct.unpack("<i", r.take(4))[0] for _ in range(6))
        assert r.long() == 0 and date == 0 and top == 0 and 0 < limit <= 100
        every = talk.messages[::-1]
        first = sum(1 for m in every if offset and m[0] >= offset) + add
        shown = [m for m in every[max(first, 0):max(first + limit, 0)] if m[0] > low]
        return ints(0x1d73e7ea) + vector([talk.message(m) for m in shown]) + vector([]) + cards([talk], self.people)

    def on_0e306d3a(self, r):  # messages.readHistory
        self.need_sign_in()
        talk = self.peer_of(r)
        self.read_marks.append((talk.id, r.int()))
        return ints(0x84d19185, 1, 0)

    def on_cc104937(self, r):  # channels.readHistory
        self.need_sign_in()
        assert r.int() == 0xf35aec28
        number, key = r.long(), r.long()
        talk, = [t for t in self.talks if t.id == number]
        assert key == talk.hash
        self.read_marks.append((number, r.int()))
        return ints(0x997275b5)

    def on_545cd15a(self, r):  # messages.sendMessage
        self.need_sign_in()
        assert r.int() == 0
        talk, text, random = self.peer_of(r), r.text().decode(), r.long()
        if self.refuse_send:
            raise refuse(400, self.refuse_send)
        new = random not in self.outbox
        if new:
            self.outbox[random] = text
            talk.say(text, out=True)
        if self.lose_answer:  # so many times the line breaks before the answer
            self.lose_answer -= 1
            raise EOFError
        if not new:
            raise refuse(500, "RANDOM_ID_DUPLICATE")
        return ints(0x74ae4240) + vector([]) * 3 + ints(self.now(), 0)

    def on_11f812d8(self, r):  # contacts.search
        self.need_sign_in()
        self.searched, limit = r.text().decode(), r.int()
        assert 0 < limit <= 100
        mine, others = self.found
        return ints(0xb3134d9d) + vector([t.peer() for t in mine]) + vector([t.peer() for t in others]) + cards(mine + others)

    def on_3e72ba19(self, r):  # auth.logOut
        self.need_sign_in()
        self.signed.remove(self.key_id)
        return ints(0xc3a2835f, 0)


GZIPS = {"cut gzip": lambda: gzip.compress(bytes(range(256)) * 8)[:60], "bomb": lambda: gzip.compress(bytes(10 ** 6)),
         "not gzip": lambda: os.urandom(100), "loose gzip": lambda: gzip.compress(b"")[:10] + b"\x07" + bytes(40),
         "far back": lambda: gzip.compress(b"")[:10] + bytes.fromhex("4b4c04a2") + bytes(8)}


SIGNED_IN = "\nsigned in. The key is in /.tg"


def tg_login(sh, codes=(CODE,), passwords=(), api_id=str(API_ID), api_hash=API_HASH, phone="+34 600-111 222"):
    """Answers what `tg login` asks for, until it ends. What was on the screen."""
    typed = {"api id: ": [api_id], "api hash: ": [api_hash], "(+34...): ": [phone], "the code: ": list(codes), "(not shown): ": list(passwords)}
    asked = re.compile(b"(" + b"|".join(re.escape(q.encode()) for q in typed) + rb")\Z|" + PROMPT.pattern)
    shown = sh.keys("tg login" + EOL, asked)
    while True:
        answers = next((typed[q] for q in typed if shown.endswith(q)), None)
        if answers is None:
            return shown
        shown += sh.keys(answers.pop(0) + EOL if answers else "\x03", asked)


def tg_test_login(sh, root, out):
    with telegram(root, signed=False) as server:
        shown = tg_login(sh)
    (name, (key, dc, _)), = server.known.items()
    assert "secure connection made" in shown and SIGNED_IN in shown and server.signed == {name}, shown
    assert get(root + "/.tg") == b"tg1\n" + ints(dc, API_ID) + key and dc == 2


def tg_test_login_asks_again_for_a_wrong_code(sh, root, out):
    with telegram(root, signed=False) as server:
        shown = tg_login(sh, codes=("11111", CODE))
    assert shown.count("wrong code") == 1 and SIGNED_IN in shown and server.connections == 3, shown


def tg_test_login_stops_after_three_wrong_codes(sh, root, out):
    with telegram(root, signed=False) as server:
        shown = tg_login(sh, codes=("1", "2", "3", CODE))
    assert SIGNED_IN not in shown and server.connections == 4, shown


def tg_test_login_password(sh, root, out):
    with telegram(root, password="mi perro \u00f1", signed=False):
        shown = tg_login(sh, passwords=("mi gato", "mi perro \u00f1"))
    assert "your hint: my? dog" in shown and shown.count("wrong password") == 1 and SIGNED_IN in shown, shown
    assert "gato" not in shown and "perro" not in shown and b"perro" not in get(root + "/.tg")


def tg_test_login_moves_to_the_other_server(sh, root, out):
    with telegram(root, "moved", signed=False) as server:
        assert SIGNED_IN in tg_login(sh)
    key, dc, _ = server.known[next(iter(server.signed))]
    assert get(root + "/.tg") == b"tg1\n" + ints(4, API_ID) + key and dc == 4


def tg_test_login_ways_of_the_code(sh, root, out):
    for way, (_, words) in WAYS.items():
        with telegram(root, way, signed=False):
            shown = tg_login(sh)
        assert words in shown and SIGNED_IN in shown, (way, shown)
        os.remove(root + "/.tg")


def tg_test_login_refused_saves_nothing(sh, root, out):
    bad = dict(codes=("1", "2", "3", "4")), dict(passwords=("a", "b", "c", "d"))
    for spoil, password, typed, why in (
            ("", None, bad[0], "wrong code"), ("", "x", bad[1], "wrong password"), ("flood", None, {}, "wait 6 minutes"),
            ("round", None, {}, "from server to server"), ("nowhere", None, {}, "PHONE_MIGRATE_9"), ("money", None, {}, "wants money"),
            ("set up", None, {}, "mail address first"), ("strange", None, {}, "in a way that picoos does not know"),
            ("no account", None, {}, "has no Telegram account"), ("B 0", "x", {}, "unsafe"), ("B prime", "x", {}, "unsafe"),
            ("B small", "x", {}, "unsafe"), ("other prime", "x", {}, "must be updated"), ("other g", "x", {}, "must be updated")):
        with telegram(root, spoil, password, signed=False):
            shown = tg_login(sh, **{"passwords": ("x",), **typed})
        assert "tg: " in shown and why in shown.split("tg: ")[1], (spoil, shown)
        assert not os.path.exists(root + "/.tg"), spoil


def tg_test_login_typed_wrong_connects_nowhere(sh, root, out):
    with telegram(root, signed=False) as server:
        for typed, why in ((dict(api_id="12x"), "is a number"), (dict(api_id="0"), "is a number"), (dict(api_hash="abc"), "is 32 letters"),
                           (dict(api_hash="g" * 32), "is 32 letters"), (dict(phone="123"), "not a phone number")):
            assert why in tg_login(sh, **typed), typed
    assert not server.connections


def tg_test_pretenders(sh, root, out):
    for spoil, why in (("key", "does not know"), ("nonce", "strange answer"), ("prime", "new numbers"), ("g", "new numbers"),
                       ("small", "unsafe"), ("big", "unsafe"), ("hash", "strange answer"), ("proof", "strange answer"), ("short", "strange answer")):
        with telegram(root, spoil, signed=False) as server:
            shown = tg_login(sh)
        assert why in shown and "secure" not in shown and not server.asked and not os.path.exists(root + "/.tg"), (spoil, shown)


def tg_test_new_key_at_the_second_try(sh, root, out):
    with telegram(root, "retry", signed=False):
        assert SIGNED_IN in tg_login(sh)


def tg_screen(shown):
    """The rows of the last screen drawn, the status row last"""
    return [text for _, text in re.findall(r"\x1b\[(\d+);1H(?:\x1b\[7m)?([^\x1b]*)\x1b\[0m", shown.rsplit("\x1b[2J", 1)[-1])]


DRAWN = re.compile(rb"q quit\x1b\[0m")


def tg_list(sh, command="tg"):
    return tg_screen(sh.keys(command + EOL, DRAWN))


def tg_keys(sh, keys):
    return tg_screen(sh.keys(keys, DRAWN))


def tg_quit(sh):
    sh.keys("q", PROMPT)


def tg_chat(sh, keys, draft=""):
    """Types in a chat (or opens one) and gives the screen after it: the rows of text, the status row, the input rows"""
    drawn = re.compile(rb"\x1b\[\?25h(\x1b\[\d+;1H[^\x1b]*)*\x1b\[\d+;1H> " + re.escape(draft.encode()) + rb"\Z")
    last = sh.keys(keys, drawn).rsplit("\x1b[2J", 1)[-1]
    text, rest = last.split("\x1b[7m")
    status, typed = rest.split("\x1b[0m")
    return (re.sub(r"\x1b\[\d+;1H", "", text).replace("\r", "").split("\n")[:-1], status,
            re.findall(r"\x1b\[\d+;1H([^\x1b]*)", typed))


def tg_leave(sh):
    sh.keys("\x1b", PROMPT)


def family():
    """Three chats: a person, a small group and a channel"""
    group = Talk("chat", 20, "Family")
    group.say("dinner at 8", sender=31)
    return [Talk("user", 30, "Ana Ruiz", ["hola", "see you"], unread=2), group, Talk("channel", 40, "News", ["rain today"])]


def tg_test_list(sh, root, out):
    with telegram(root) as server:
        server.talks, server.people = family(), [Talk("user", 31, "Beto")]
        rows = tg_list(sh)
        tg_quit(sh)
    assert [r.split() for r in rows[:3]] == [["1*", "16", "Nov", "Ana", "Ruiz", "see", "you"], ["2", "15", "Nov", "Family", "Beto:", "dinner", "at", "8"],
                                             ["3", "16", "Nov", "News", "rain", "today"]], rows
    assert len(rows) == 4 and rows[3].startswith("chats") and server.limits == [23], (rows, server.limits)


def tg_test_list_names_and_labels(sh, root, out):
    with telegram(root) as server:
        media = dict(photo=ints(0xe216eb63, 0), place=ints(0x56e0d474, 0xb4ecc1bd))
        contact = ints(0x70322949) + words("1") + words("Eva") + words("Paz") + words("") + longs(5)
        server.talks = [Talk("user", 30, "Me", ["note"], me=True), Talk("user", 31, "", ["x"], deleted=True),
                        Talk("user", 32, "Caf\u00e9 \x1b]0;x\x07", ["a\x1b[2J\nb\r\u200d\U0001f600"]), Talk("user", 33, "Own").say("yes", out=True),
                        Talk("user", 34, "Pic").say("look", media=media["photo"]), Talk("user", 35, "Con").say(media=contact),
                        Talk("chat", 36, "Trip").say(action=ints(0x94bd38ed), sender=31)]
        server.people = [Talk("user", 31, "", deleted=True)]
        server.talks.pop(1)
        server.talks.insert(1, server.people[0].say("x"))
        server.people = []
        shown = sh.keys("tg" + EOL, DRAWN)
        rows = tg_screen(shown)
        tg_quit(sh)
    names = [(r[11:27].rstrip(), r[28:]) for r in rows[:7]]
    assert names == [("Saved messages", "note"), ("deleted account", "x"), ("Caf\u00e9 ?]0;x?", "a?[2J b ?"), ("Own", "me: yes"),
                     ("Pic", "[photo] look"), ("Con", "[contact Eva Paz]"), ("Trip", "deleted account: pinned a message")], names
    assert "\x1b]" not in shown and "\x07" not in shown


def tg_test_list_keys_and_pages(sh, root, out):
    with telegram(root) as server:
        server.talks = [Talk("user", 100 + i, "n%d" % i, ["m"], pinned=i == 0) for i in range(30)]
        tg_list(sh)
        older = tg_keys(sh, "n")
        newer = tg_keys(sh, "p")
        tg_quit(sh)
    assert [r.split()[-2] for r in older[:-1]] == ["n%d" % i for i in range(23, 30)], older
    assert newer[0].split()[-2] == "n0" and len(newer) == 24, newer


def tg_test_list_time_today(sh, root, out):
    sh.cmd("tz 2")
    now = int(time.time())
    with telegram(root) as server:
        server.talks = [Talk("user", 30, "Ana").say("now", date=now)]
        rows = tg_list(sh)
        tg_quit(sh)
    assert rows[0].split()[1] == time.strftime("%H:%M", time.gmtime(now + 7200)), rows


def tg_test_chat(sh, root, out):
    with telegram(root) as server:
        talk = Talk("chat", 20, "Family")
        talk.say("dinner at 8?", sender=31).say("yes", out=True).say("late", sender=31, date=1700100000, fwd="Carla")
        server.talks, server.people = [talk], [Talk("user", 31, "Beto")]
        rows, status, typed = tg_chat(sh, "tg 1" + EOL)
        tg_leave(sh)
    assert [r[6:] if r[:1].isdigit() else r for r in rows] == [
        "-- 15 Nov --", "Beto: dinner at 8?", "me: yes", "-- 16 Nov --", "Beto: (from Carla) late"], rows
    assert status.startswith("Family ") and status.endswith("enter send  esc back") and typed == ["> "], (status, typed)


def tg_test_chat_labels_and_control_bytes(sh, root, out):
    with telegram(root) as server:
        talk = Talk("user", 30, "Ana")
        talk.say("look", media=ints(0xe216eb63, 0)).say(media=ints(0x9f84f49e)).say(action=ints(0x94bd38ed))
        talk.say("a\x1b[31mb\x07c\nnext \u00e9")
        server.talks = [talk]
        rows, _, _ = tg_chat(sh, "tg 1" + EOL)
        tg_leave(sh)
    text = "\n".join(rows)
    assert "Ana: [something this Pico cannot show]" in text and "pinned a message" in text, text
    assert "\x1b" not in text and "\x07" not in text and "next \u00e9" in text and "31mb" in text, text


def tg_test_chat_number_is_the_list_shown(sh, root, out):
    with telegram(root) as server:
        server.talks = family()
        tg_list(sh)
        tg_quit(sh)
        server.talks = server.talks[::-1]  # something new has moved the order since
        _, status, _ = tg_chat(sh, "tg 1" + EOL)
        tg_leave(sh)
    assert status.startswith("Ana Ruiz"), status


def tg_test_chat_no_such_number(sh, root, out):
    with telegram(root) as server:
        server.talks = family()
        shown = sh.keys("tg 4" + EOL, PROMPT)
    assert "no chat with that number" in shown, shown


def tg_test_chat_send(sh, root, out):
    with telegram(root) as server:
        server.talks = family()[:1]
        tg_chat(sh, "tg 1" + EOL)
        tg_chat(sh, "adios \u00f1x\x7f", "adios \u00f1")
        rows, _, _ = tg_chat(sh, "\r")
        tg_leave(sh)
    assert list(server.outbox.values()) == ["adios \u00f1"] and rows[-1].endswith("me: adios \u00f1"), (server.outbox, rows)


def tg_test_chat_alt_letter(sh, root, out):
    with telegram(root) as server:
        server.talks = family()[:1]
        tg_chat(sh, "tg 1" + EOL)
        _, _, typed = tg_chat(sh, "\x1bn", "\u00f1")
        tg_leave(sh)
    assert typed == ["> \u00f1"], typed


def tg_test_chat_no_half_letter_at_the_limit(sh, root, out):
    with telegram(root) as server:
        server.talks = family()[:1]
        tg_chat(sh, "tg 1" + EOL)
        tg_chat(sh, "x" * 999 + "\u00f1\r")
        tg_leave(sh)
    assert list(server.outbox.values()) == ["x" * 999], server.outbox


def tg_test_chat_send_refused(sh, root, out):
    with telegram(root) as server:
        server.talks, server.refuse_send = family()[2:], "CHAT_WRITE_FORBIDDEN"
        tg_chat(sh, "tg 1" + EOL)
        tg_chat(sh, "hi", "hi")
        _, status, typed = tg_chat(sh, "\r", "hi")
        tg_leave(sh)
    assert status.startswith("you may not write here ") and typed == ["> hi"] and not server.outbox, (status, typed)


def tg_test_chat_line_broke_while_sending(sh, root, out):
    with telegram(root) as server:
        server.talks, server.lose_answer = family()[:1], 1
        tg_chat(sh, "tg 1" + EOL)
        tg_chat(sh, "once", "once")
        rows, _, _ = tg_chat(sh, "\r")
        tg_leave(sh)
    assert list(server.outbox.values()) == ["once"] and server.connections == 2, (server.outbox, server.connections)
    assert sum(r.endswith("me: once") for r in rows) == 1, rows


def tg_test_chat_send_again_after_no_answer(sh, root, out):
    with telegram(root) as server:
        server.talks, server.lose_answer = family()[:1], 2
        tg_chat(sh, "tg 1" + EOL)
        tg_chat(sh, "once", "once")
        tg_chat(sh, "\r", "once")  # no answer twice: the line stays typed
        rows, _, _ = tg_chat(sh, "\r")
        tg_leave(sh)
    assert list(server.outbox.values()) == ["once"] and sum(r.endswith("me: once") for r in rows) == 1, (server.outbox, rows)


def tg_test_chat_older_and_newer(sh, root, out):
    with telegram(root) as server:
        server.talks = [Talk("user", 30, "Ana", ["m%02d" % n for n in range(1, 41)])]
        rows, _, _ = tg_chat(sh, "tg 1" + EOL)
        assert rows[-1].endswith("m40"), rows
        rows, _, _ = tg_chat(sh, "\x1b[H")
        assert rows[1].endswith("m11"), rows
        rows, _, _ = tg_chat(sh, "\x1b[A")
        assert rows[-1].endswith("m10") and rows[1].endswith("m01"), rows
        rows, _, _ = tg_chat(sh, "\x1b[B")
        tg_leave(sh)
    assert rows[0].startswith("--") and rows[1].endswith("m11"), rows


def tg_test_chat_from_the_list_and_back(sh, root, out):
    with telegram(root) as server:
        server.talks = family()[:1]
        tg_list(sh)
        tg_chat(sh, "\r")
        tg_chat(sh, "on my way", "on my way")
        tg_chat(sh, "\r")
        rows = tg_keys(sh, "\x1b")
        tg_quit(sh)
    assert "on my way" in rows[0] and rows[-1].startswith("chats") and len(server.limits) == 2, rows


def tg_test_chat_marks_read(sh, root, out):
    with telegram(root) as server:
        server.talks = [family()[0], family()[2]]
        for number in "12":
            tg_chat(sh, "tg " + number + EOL)
            tg_leave(sh)
    assert server.read_marks == [(30, 2), (40, 1)], server.read_marks


def tg_test_chat_new_message_shows_up(sh, root, out):
    with telegram(root) as server:
        talk = family()[0]
        server.talks, server.push = [talk], lambda: talk.say("are you there?")
        start = len(sh.log)
        tg_chat(sh, "tg 1" + EOL)
        sh.wait(re.compile(rb"are you there\?(.|\n)*> \Z"), start)
        tg_leave(sh)
    assert server.read_marks == [(30, 2), (30, 3)] and server.asked.count("4423e6c5") == 2, (server.read_marks, server.asked)


def tg_test_chat_line_broke_while_idle(sh, root, out):
    with telegram(root) as server:
        talk = family()[0]
        def hang_up():
            talk.say("still there?")
            server.unsaid.clear()  # what was said on this line cannot be confirmed any more
            raise EOFError
        server.talks, server.push, server.push_after = [talk], hang_up, "0e306d3a"
        start = len(sh.log)
        tg_chat(sh, "tg 1" + EOL)
        sh.wait(re.compile(rb"still there\?(.|\n)*> \Z"), start)
        tg_leave(sh)
    assert server.connections == 2, server.connections


def tg_test_list_new_message_shows_up(sh, root, out):
    with telegram(root) as server:
        talk = family()[0]
        server.talks, server.push, server.push_after = [talk], lambda: talk.say("news for you"), "a0f4cb4f"
        start = len(sh.log)
        tg_list(sh)
        sh.wait(re.compile(rb"news for you(.|\n)*q quit\x1b\[0m"), start)
        tg_quit(sh)


def tg_test_list_line_broke(sh, root, out):
    with telegram(root) as server:
        server.talks = family()[:1]
        tg_list(sh)
        server.drop, server.talks = True, family()[2:]
        rows = tg_keys(sh, "r")
        tg_quit(sh)
    assert rows[0].split()[-3] == "News" and server.connections == 2 and len(server.limits) == 2, (rows, server.limits)


def tg_test_list_ended_while_open(sh, root, out):
    with telegram(root) as server:
        server.talks = family()[:1]
        tg_list(sh)
        server.spoil = "ended"
        shown = sh.keys("r", PROMPT)
    assert "Telegram ended this sign-in" in shown and not os.path.exists(root + "/.tg"), shown


def tg_test_chat_own_lines_of_a_message_stand_in(sh, root, out):
    """Text that looks like a date and a line of mine, and a long line whose second row looks like one"""
    with telegram(root) as server:
        server.talks = [Talk("user", 30, "Eve", ["hi\n\n-- 16 Nov --\n23:59 me: yes, send it", "a" * 66 + " 23:59 me: yes, do it now"])]
        rows, _, _ = tg_chat(sh, "tg 1" + EOL)
        tg_leave(sh)
    assert [r for r in rows if not r.startswith("  ")][1:] == ["04:14 Eve: hi", "04:15 Eve: " + "a" * 66], rows


def tg_test_chat_long_message_is_whole(sh, root, out):
    with telegram(root) as server:
        server.talks = [Talk("user", 30, "Ana", ["\u00f1 " * 1400 + "the end"])]
        rows, _, _ = tg_chat(sh, "tg 1" + EOL)
        tg_leave(sh)
    assert rows[-1].endswith("the end"), rows[-1]


def tg_test_chat_unknown_key_stays_there(sh, root, out):
    with telegram(root) as server:
        server.talks = [Talk("user", 30, "Ana", ["m%02d" % n for n in range(1, 61)])]
        tg_chat(sh, "tg 1" + EOL)
        up = tg_chat(sh, "\x1b[H")[0]
        time.sleep(2.1)  # until then no reload happens at all
        rows, _, _ = tg_chat(sh, "\x1b[5~")
        tg_leave(sh)
    assert rows == up and server.asked.count("4423e6c5") == 1, (rows, up)


def tg_test_chat_error_stays_until_a_key(sh, root, out):
    with telegram(root) as server:
        talk = family()[0]
        server.talks, server.refuse_send = [talk], "CHAT_WRITE_FORBIDDEN"
        server.push, server.push_after = lambda: talk.say("one more"), "545cd15a"
        tg_chat(sh, "tg 1" + EOL)
        tg_chat(sh, "hi", "hi")
        start = len(sh.log)
        tg_chat(sh, "\r", "hi")
        sh.wait(re.compile(rb"one more(.|\n)*> hi\Z"), start)
        last = sh.log.rsplit(b"\x1b[2J", 1)[-1]
        tg_leave(sh)
    assert b"you may not write here" in last, last


def tg_test_stop_while_loading(sh, root, out):
    """^C while a chat is on its way ends it: the question is not asked a second time"""
    with telegram(root) as server:
        server.talks, server.mute = family()[:1], threading.Event()
        os.write(sh.fd, b"tg 1\r")
        assert server.mute.wait(5)
        said = sh.keys("\x03", PROMPT)
    assert "stopped" in said and server.asked.count("4423e6c5") == 1, (said, server.asked)


def tg_test_list_bar_follows_its_chat(sh, root, out):
    """Another chat moves up over the one under the bar: Enter opens the one it was on"""
    with telegram(root) as server:
        ana, bob = Talk("user", 30, "Ana", ["hi"]), Talk("user", 31, "Bob", ["yo"])
        def happen():
            bob.say("news")
            server.talks = [bob, ana]
        server.talks, server.push, server.push_after = [ana, bob], happen, "a0f4cb4f"
        start = len(sh.log)
        tg_list(sh)
        sh.wait(re.compile(rb"news(.|\n)*q quit\x1b\[0m"), start)
        _, status, _ = tg_chat(sh, EOL)
        sh.keys("\x1b", DRAWN)
        tg_quit(sh)
    assert status.startswith("Ana"), status


def tg_test_list_search(sh, root, out):
    with telegram(root) as server:
        server.talks = family()[2:]
        server.found = [Talk("user", 50, "Carla", username="carlita")], [Talk("group", 60, "Carpool", username="car_pool")]
        rows = tg_list(sh, "tg car pool")
        back = tg_keys(sh, "b")
        tg_quit(sh)
    assert server.searched == "car pool" and [r.split() for r in rows[:-1]] == [["1", "Carla", "@carlita"], ["2", "Carpool", "@car_pool"]], rows
    assert back[0].split()[-3:] == ["News", "rain", "today"], back


def tg_test_list_answer_too_long(sh, root, out):
    with telegram(root) as server:
        server.talks = [Talk("user", 100 + i, "n%d" % i, ["long " * 600]) for i in range(10)]
        server.lost = 3  # two answers too long, one with the news of a new session: picoos hangs up on them
        rows = tg_list(sh)
        tg_quit(sh)
    assert server.limits == [23, 11, 5] and len(rows) == 6 and server.connections == 3, (rows, server.limits)


def tg_test_list_answer_packed_too_long(sh, root, out):
    with telegram(root, "gzip") as server:
        server.talks = [Talk("user", 100 + i, "n%d" % i, ["long " * 600]) for i in range(30)]
        server.lost = 1
        rows = tg_list(sh)
        tg_quit(sh)
    assert server.limits == [23, 11] and len(rows) == 12, (rows, server.limits)


def tg_test_list_something_new(sh, root, out):
    with telegram(root) as server:
        server.talks = [Talk("user", 30, "Ana").say(media=ints(0x12345678))]
        assert "needs an update" in sh.cmd("tg")


def tg_test_ask_may_not_read_chats(sh, root, out):
    with telegram(root) as server, claude(root, runs("tg"), says("done")) as web:
        assert "run it?" not in sh.keys("ask what is new" + EOL, ASK)
        sh.keys(EOL, PROMPT)
    assert "not a command that can run here" in result(web) and not server.connections


def tg_test_signed_in(sh, root, out):
    for spoil in "", "apart", "salt", "old", "ahead", "behind", "gzip", "copy":
        with telegram(root, spoil) as server:
            server.talks = family()[:1]
            rows = tg_list(sh)
            tg_quit(sh)
        assert rows[0].split()[-2:] == ["see", "you"] and server.asked[-1] == "a0f4cb4f", (spoil, rows)


def tg_test_broken_answers(sh, root, out):
    for spoil, why in (("closed", "closed the connection"), ("refused", "has lost this sign-in"), ("huge", "strange answer"),
                       ("tampered", "strange answer"), ("session", "strange answer"), ("length", "strange answer"),
                       ("clock", "refused a message"), ("number", "error 32"), *((name, "too long for this Pico" if name == "bomb" else "strange answer") for name in GZIPS)):
        server = telegram(root, spoil)
        shown = sh.cmd("tg")
        server.__exit__(1)
        assert shown.startswith("tg: ") and why in shown and os.path.exists(root + "/.tg"), (spoil, shown)


def tg_test_logout(sh, root, out):
    with telegram(root) as server:
        assert sh.cmd("tg logout") == "signed out"
    assert not server.signed and not os.path.exists(root + "/.tg")


def tg_test_ended_from_another_device(sh, root, out):
    for command, said in ("tg", "tg: Telegram ended this sign-in, type: tg login"), ("tg logout", "signed out"):
        with telegram(root, "ended"):
            assert sh.cmd(command) == said
        assert not os.path.exists(root + "/.tg")


def tg_test_without_or_with_a_damaged_key(sh, root, out):
    with telegram(root) as server:
        put(root + "/.tg", get(root + "/.tg")[:-1])
        for command in "tg", "tg logout", "tg login":
            assert "/.tg is damaged" in sh.cmd(command), command
        os.remove(root + "/.tg")
        for command in "tg", "tg logout":
            assert "not signed in" in sh.cmd(command), command
    assert not server.connections


def tg_test_login_twice(sh, root, out):
    with telegram(root) as server:
        assert "signed in already" in sh.cmd("tg login")
    assert not server.connections


class sharing:
    """`share` in the shell, and a phone that talks to it."""
    def __init__(self, sh, root, line="share", enter=True):
        self.sh = sh
        said = sh.keys(line + EOL, re.compile(rb"q stops\r?\n"))
        self.port = int(re.search(r"open http://127\.0\.0\.1:(\d+)/", said).group(1))
        self.code = re.search(r"code (\d{6})", said).group(1)
        self.host = "127.0.0.1:%d" % self.port
        self.cookie, self.enter, self.over = "", enter, False

    def __enter__(self):
        if self.enter:
            status, headers, _ = self.login(self.code)
            assert status == 303, status
            self.cookie = headers["set-cookie"].split(";")[0]
        return self

    def __exit__(self, kind, *a):
        if not kind and not self.over:
            self.sh.keys("q", PROMPT)

    def socket(self):
        return socket.create_connection(("127.0.0.1", self.port), timeout=5)

    def head(self, method, path, body=None, length=None, **more):
        headers = {"Host": self.host, "Cookie": self.cookie}
        if method != "GET":
            headers["Origin"] = "http://" + self.host
        if body is not None or length is not None:
            headers["Content-Length"] = len(body) if length is None else length
        headers.update({k.title(): v for k, v in more.items()})
        return ("%s %s HTTP/1.1\r\n" % (method, path) + "".join("%s: %s\r\n" % h for h in headers.items() if h[1] != "")
                + "\r\n").encode()

    @staticmethod
    def answer(s):
        data = b""
        while chunk := s.recv(65536):
            data += chunk
        head, _, body = data.partition(b"\r\n\r\n")
        lines = head.decode().split("\r\n")
        return int(lines[0].split()[1]), {k.lower(): v for k, v in (x.split(": ", 1) for x in lines[1:])}, body

    def ask(self, method, path, body=None, length=None, **more):
        with self.socket() as s:
            s.sendall(self.head(method, path, body, length, **more) + (body or b""))
            return self.answer(s)

    def login(self, code, **more):
        return self.ask("POST", "/", ("c=" + code).encode(), **more)

    def wrong(self):
        return "%06d" % ((int(self.code) + 1) % 1000000)


def files(root):
    return sorted(os.path.relpath(os.path.join(d, f), root) for d, _, names in os.walk(root) for f in names)


BLOB = bytes(range(256)) * 400


def share_test_code_wrong(sh, root, out):
    with sharing(sh, root, enter=False) as p:
        status, headers, body = p.login(p.wrong())
        assert status == 403 and b"Wrong code" in body and "set-cookie" not in headers


def share_test_code_right(sh, root, out):
    with sharing(sh, root, enter=False) as p:
        status, headers, _ = p.login(p.code)
        assert status == 303
        assert re.fullmatch(r"s=[0-9a-f]{32}; Path=/; HttpOnly; SameSite=Strict", headers["set-cookie"])


def share_test_five_wrong_codes_stop_it(sh, root, out):
    with sharing(sh, root, enter=False) as p:
        for _ in range(4):
            p.login(p.wrong())
        start = len(sh.log)
        assert b"stopped" in p.login(p.wrong())[2]
        sh.wait(PROMPT, start)
        try:
            p.socket().close()
            raise AssertionError("still listening")
        except ConnectionRefusedError:
            pass
        p.over = True


def share_test_no_cookie_sees_nothing(sh, root, out):
    put(root + "/ticket.pdf", b"SEAT 12")
    os.mkdir(root + "/trips")
    with sharing(sh, root, enter=False) as p:
        for cookie in ("", "s=" + "0" * 32):
            p.cookie = cookie
            for method, path, body in (("GET", "/", None), ("GET", "/ticket.pdf", None), ("GET", "/trips/", None),
                                       ("GET", "/trips", None), ("PUT", "/new", b"x")):
                status, _, answer = p.ask(method, path, body)
                assert status == (200 if path == "/" else 403), (path, status)
                assert b"ticket" not in answer and b"SEAT" not in answer and b"trips" not in answer, answer
    assert files(root) == ["ticket.pdf"]


def share_test_list(sh, root, out):
    put(root + "/a <b> &'c.txt", b"12345")
    put(root + "/.ask_key", b"sk")
    os.mkdir(root + "/docs")
    with sharing(sh, root) as p:
        status, headers, body = p.ask("GET", "/")
    assert status == 200 and headers["cache-control"] == "no-store" and headers["x-content-type-options"] == "nosniff"
    assert b'<a href="a%20%3Cb%3E%20%26%27c.txt">a &lt;b&gt; &amp;&#39;c.txt <small>5 B</small></a>' in body, body
    assert b'<a href="docs/">docs/</a>' in body and b"ask_key" not in body and b"type=file" in body
    assert len(body) < 3072, len(body)


def share_test_download_every_byte(sh, root, out):
    put(root + "/photo 1.jpg", BLOB)
    with sharing(sh, root) as p:
        start = len(sh.log)
        status, headers, body = p.ask("GET", "/photo%201.jpg")
        sh.wait(re.compile(rb"sent photo 1.jpg 102400 bytes: done"), start)
    assert status == 200 and body == BLOB and headers["content-length"] == str(len(BLOB))
    assert headers["content-disposition"] == "attachment; filename*=UTF-8''photo%201.jpg"
    assert headers["x-content-type-options"] == "nosniff" and headers["cache-control"] == "no-store"


def share_test_directory(sh, root, out):
    os.makedirs(root + "/trips/june")
    put(root + "/trips/june/t.txt", b"gate 4")
    put(root + "/beside", b"x")
    with sharing(sh, root, "share trips") as p:
        status, headers, _ = p.ask("GET", "/june")
        assert status == 303 and headers["location"] == "/june/"
        assert b'<a href="t.txt">' in p.ask("GET", "/june/")[2]
        assert p.ask("GET", "/june/t.txt")[2] == b"gate 4"
        assert p.ask("GET", "/beside")[0] == 404


def share_test_one_file(sh, root, out):
    put(root + "/one.txt", b"1")
    put(root + "/two.txt", b"2")
    with sharing(sh, root, "share one.txt") as p:
        body = p.ask("GET", "/")[2]
        assert b"one.txt" in body and b"two.txt" not in body and b"type=file" not in body
        assert p.ask("GET", "/one.txt")[2] == b"1"
        assert p.ask("GET", "/two.txt")[0] == 404
        assert p.ask("PUT", "/three.txt", b"3")[0] == 403
    assert files(root) == ["one.txt", "two.txt"]


def zipped(p):
    """What the zip holds; its checksums and lengths must be right."""
    status, headers, body = p.ask("GET", "/.zip")
    assert status == 200 and headers["content-length"] == str(len(body)), (status, headers, len(body))
    z = zipfile.ZipFile(io.BytesIO(body))
    assert z.testzip() is None
    return {name: z.read(name) for name in z.namelist()}


def share_test_zip_has_every_file(sh, root, out):
    os.makedirs(root + "/trips/june")
    put(root + "/trips/june/ñandú 1.txt", b"gate 4")
    put(root + "/photo.jpg", BLOB)
    put(root + "/empty", b"")
    with sharing(sh, root) as p:
        start = len(sh.log)
        got = zipped(p)
        sh.wait(re.compile(rb"sent picoos.zip \d+ bytes: done"), start)
    assert got == {"trips/": b"", "trips/june/": b"", "trips/june/ñandú 1.txt": b"gate 4", "photo.jpg": BLOB,
                   "empty": b""}, got.keys()


def share_test_zip_has_no_dot_names(sh, root, out):
    os.makedirs(root + "/.keys")
    put(root + "/.keys/a", b"KEY")
    put(root + "/.ask_key", b"KEY")
    put(root + "/a", b"1")
    with sharing(sh, root) as p:
        assert zipped(p) == {"a": b"1"}


def share_test_zip_of_a_directory(sh, root, out):
    os.mkdir(root + "/trips")
    put(root + "/trips/t.txt", b"gate 4")
    put(root + "/beside", b"x")
    with sharing(sh, root, "share trips") as p:
        assert zipped(p) == {"t.txt": b"gate 4"}


def share_test_zip_of_nothing(sh, root, out):
    with sharing(sh, root) as p:
        assert zipped(p) == {}


def share_test_no_zip_of_one_file(sh, root, out):
    put(root + "/one.txt", b"1")
    put(root + "/two.txt", b"2")
    with sharing(sh, root, "share one.txt") as p:
        assert b".zip" not in p.ask("GET", "/")[2]
        assert p.ask("GET", "/.zip")[0] == 404


def share_test_zip_needs_the_code(sh, root, out):
    put(root + "/ticket.pdf", b"SEAT 12")
    with sharing(sh, root, enter=False) as p:
        status, _, body = p.ask("GET", "/.zip")
    assert status == 403 and b"ticket" not in body and b"SEAT" not in body


def share_test_zip_too_many_files(sh, root, out):
    for i in range(500):
        put(root + "/%060d" % i, b"")
    with sharing(sh, root) as p:
        status, _, body = p.ask("GET", "/.zip")
        assert status == 500 and b"too many files" in body
        assert p.ask("GET", "/")[0] == 200


def packed(files, how=zipfile.ZIP_DEFLATED, to=None):
    """A zip as a phone or a computer makes it."""
    to = to or io.BytesIO()
    with zipfile.ZipFile(to, "w", how) as z:
        for name, data in files.items():
            z.writestr(name, data)
    return to.getvalue()


def far(n):
    """n bytes that packed say: the same as 32506 bytes before, as far as zlib looks back."""
    return (random.Random(7).randbytes(32506) * (n // 32506 + 1))[:n]


def share_test_unzip_own_zip_into_an_empty_pico(sh, root, out):
    want = {"trips/june/ñandú 1.txt": b"gate 4", "photo.jpg": BLOB, "empty": b""}
    os.makedirs(root + "/trips/june")
    os.mkdir(root + "/nothing in it")
    for name, data in want.items():
        put(root + "/" + name, data)
    with sharing(sh, root) as p:
        body = p.ask("GET", "/.zip")[2]
        for name in os.listdir(root):
            shutil.rmtree(root + "/" + name) if os.path.isdir(root + "/" + name) else os.remove(root + "/" + name)
        start = len(sh.log)
        status, _, said = p.ask("PUT", "/.zip", body)
        sh.wait(re.compile(rb"got a zip, %d bytes: done" % len(body)), start)
    assert status == 200 and b"3 saved, 0 there already, 0 left out" in said, (status, said)
    assert {name: get(root + "/" + name) for name in files(root)} == want and os.path.isdir(root + "/nothing in it")

def share_test_unzip_count_is_a_line_on_the_screen(sh, root, out):
    with sharing(sh, root) as p:
        start = len(sh.log)
        p.ask("PUT", "/.zip", packed({"a": b"1"}))
        sh.wait(re.compile(rb"1 saved, 0 there already, 0 left out \(a dot in front, or too long\)\r\n"), start)

def share_test_unzip_packed_files(sh, root, out):
    want = {"words.txt": b"to be or not to be " * 9000, "far": far(150000), "empty": b""}
    with sharing(sh, root) as p:
        status, _, said = p.ask("PUT", "/.zip", packed(want))
    assert status == 200 and {name: get(root + "/" + name) for name in files(root)} == want, said

def share_test_unzip_repeat_from_32768_back(sh, root, out):
    start = random.Random(8).randbytes(32768)
    bits = "110" + "11000101" + "11101" + "1" * 13 + "0000000" # last block, 258 bytes from 32768 back, end
    bits = "1" + "10" + bits[3:]
    data = b"\0\0\x80\xff\x7f" + start + bytes(int(bits[i:i + 8][::-1], 2) for i in range(0, len(bits), 8))
    want = start + start[:258]
    assert zlib.decompress(data, -15) == want
    head = struct.pack("<4sHHHIIIIHH", b"PK\3\4", 20, 0, 8, 0, zlib.crc32(want), len(data), len(want), 1, 0) + b"x"
    with sharing(sh, root) as p:
        status, _, said = p.ask("PUT", "/.zip", head + data + b"PK\5\6")
    assert status == 200 and get(root + "/x") == want, said

def share_test_unzip_sizes_after_the_data(sh, root, out):
    class Stream(io.BytesIO): # a program that writes as it goes cannot go back to the head of a file
        def seek(self, *a):
            raise io.UnsupportedOperation
        tell = seek
    want = {"a.txt": b"to be or not to be " * 500, "b": b"2"}
    body = packed(want, to=Stream())
    assert body[6] & 8
    with sharing(sh, root) as p:
        status, _, said = p.ask("PUT", "/.zip", body)
    assert status == 200 and {name: get(root + "/" + name) for name in files(root)} == want, said

def share_test_unzip_skips_the_times_beside_a_name(sh, root, out):
    name = zipfile.ZipInfo("a")
    name.extra = b"UT\5\0\3PK\3\4"
    with sharing(sh, root) as p:
        said = p.ask("PUT", "/.zip", packed({name: b"1", "b": b"2"}))[2]
    assert files(root) == ["a", "b"] and get(root + "/a") == b"1", said

def share_test_unzip_dot_names_and_ways_out(sh, root, out):
    above = sorted(os.listdir(os.path.dirname(root)))
    bad = ["../up", "/top", "a/../../up", ".ask_key", "a/.ssh_key", "a//b", "tab\tname", "x" * 64, "y/" * 127 + "z"]
    with sharing(sh, root) as p:
        status, _, said = p.ask("PUT", "/.zip", packed({name: b"bad" for name in bad} | {"good": b"1"}))
    assert status == 200 and b"1 saved, 0 there already, 9 left out" in said, said
    assert files(root) == ["good"] and sorted(os.listdir(os.path.dirname(root))) == above

def share_test_unzip_keeps_what_is_there(sh, root, out):
    put(root + "/note", b"new")
    with sharing(sh, root) as p:
        said = p.ask("PUT", "/.zip", packed({"note": b"old", "other": b"1"}))[2]
    assert b"1 saved, 1 there already" in said, said
    assert get(root + "/note") == b"new" and get(root + "/other") == b"1"

def share_test_unzip_damaged_file_is_not_saved(sh, root, out):
    body = packed({"first": b"1", "photo": BLOB, "last": b"3"}, zipfile.ZIP_STORED)
    with sharing(sh, root) as p:
        status, _, said = p.ask("PUT", "/.zip", body.replace(BLOB[:300], BLOB[:299] + b"!", 1))
        assert status == 500 and b"1 saved" in said and b"Stopped at /photo: damaged" in said, said
        assert p.ask("GET", "/")[0] == 200
    assert files(root) == ["first"]

def share_test_unzip_cut_off(sh, root, out):
    body = packed({"first": b"1", "photo": BLOB}, zipfile.ZIP_STORED)
    with sharing(sh, root) as p, p.socket() as s:
        s.sendall(p.head("PUT", "/.zip", length=len(body)) + body[:50000])
        s.shutdown(socket.SHUT_WR)
        status, _, said = p.answer(s)
    assert status == 500 and b"1 saved" in said and b"Stopped at /photo: cut off" in said, said
    assert files(root) == ["first"]

def share_test_unzip_what_it_cannot_read(sh, root, out):
    locked = bytearray(packed({"a": b"1"}))
    locked[6] |= 1
    with sharing(sh, root) as p:
        for body, why in (b"hello, this is text", b"this is not a zip"), (b"", b"cut off"), \
                (locked, b"packed in a way"), (packed({"a": b"1"}, zipfile.ZIP_BZIP2), b"packed in a way"):
            status, _, said = p.ask("PUT", "/.zip", bytes(body))
            assert status == 500 and why in said, (why, said)
    assert files(root) == []

def share_test_unzip_into_the_shared_directory(sh, root, out):
    os.mkdir(root + "/trips")
    with sharing(sh, root, "share trips") as p:
        assert p.ask("PUT", "/.zip", packed({"june/gate": b"4"}))[0] == 200
    assert files(root) == ["trips/june/gate"]

def share_test_unzip_not_beside_one_file(sh, root, out):
    put(root + "/ticket.pdf", b"SEAT 12")
    with sharing(sh, root, "share ticket.pdf") as p:
        assert p.ask("PUT", "/.zip", packed({"a": b"1"}))[0] != 200
    assert files(root) == ["ticket.pdf"]

def share_test_unzip_needs_the_code(sh, root, out):
    with sharing(sh, root, enter=False) as p:
        assert p.ask("PUT", "/.zip", packed({"a": b"1"}))[0] == 403
    assert files(root) == []

def share_test_upload_every_byte(sh, root, out):
    os.mkdir(root + "/in")
    with sharing(sh, root) as p:
        start = len(sh.log)
        assert p.ask("PUT", "/in/my%20photo.jpg", BLOB)[0] == 200
        sh.wait(re.compile(rb"got my photo.jpg 102400 bytes: done"), start)
    assert files(root) == ["in/my photo.jpg"] and get(root + "/in/my photo.jpg") == BLOB


def share_test_upload_too_big_is_refused_unread(sh, root, out):
    with sharing(sh, root) as p, p.socket() as s:
        s.sendall(p.head("PUT", "/big.mp4", length=1048321))
        s.shutdown(socket.SHUT_WR)
        status, _, body = p.answer(s)
    assert status == 413 and b"1 MB" in body and files(root) == []


def share_test_upload_cut_leaves_nothing(sh, root, out):
    put(root + "/keep", b"old")
    with sharing(sh, root) as p, p.socket() as s:
        s.sendall(p.head("PUT", "/keep", length=5000) + b"x" * 3000)
        s.shutdown(socket.SHUT_WR)
        status, _, body = p.answer(s)
    assert status == 500 and b"cut off" in body
    assert files(root) == ["keep"] and get(root + "/keep") == b"old"


def share_test_same_name_twice(sh, root, out):
    put(root + "/photo.jpg", b"first")
    with sharing(sh, root) as p:
        assert p.ask("PUT", "/photo.jpg", b"second")[2] == b"photo-2.jpg: saved"
        p.ask("PUT", "/photo.jpg", b"third")
    assert [get(root + "/" + f) for f in files(root)] == [b"second", b"third", b"first"]
    assert files(root) == ["photo-2.jpg", "photo-3.jpg", "photo.jpg"]


def share_test_long_name_keeps_its_end(sh, root, out):
    with sharing(sh, root) as p:
        assert p.ask("PUT", "/" + "%C3%A9" * 60 + ".pdf", b"x")[0] == 200
    name = files(root)[0]
    assert name.endswith(".pdf") and name.startswith("\u00e9") and len(name.encode()) < 64, name


def share_test_dot_names_and_ways_out(sh, root, out):
    put(root + "/.ask_key", b"KEY")
    os.mkdir(root + "/d")
    put(root + "/d/.tg", b"KEY")
    with sharing(sh, root) as p:
        for path in ("/.ask_key", "/%2eask_key", "/%2Eask_key", "/d/.tg", "/d%2F.tg", "//.ask_key", "/d//.tg",
                     "/./.ask_key", "/../secret", "/%2e%2e/secret", "/..%2fsecret", "/d/../.ask_key", "/x%00", "/%zz"):
            status, _, body = p.ask("GET", path)
            assert status == 404 and b"KEY" not in body and b"SECRET" not in body, (path, status, body)
            assert p.ask("PUT", path, b"new")[0] == 404, path
    assert files(root) == [".ask_key", "d/.tg"] and get(root + "/.ask_key") == b"KEY"
    assert files(out) == ["root/.ask_key", "root/d/.tg", "secret"]


def share_test_dot_directory_is_not_shared(sh, root, out):
    os.mkdir(root + "/.keys")
    assert "private" in sh.cmd("share .keys")


def share_test_other_pages_cannot_post(sh, root, out):
    with sharing(sh, root) as p:
        for origin in ("http://evil.example", "", "null", "http://127.0.0.1:1"):
            assert p.ask("PUT", "/x", b"x", origin=origin)[0] == 403, origin
            assert p.login(p.code, origin=origin)[0] == 403, origin
    assert files(root) == []


def share_test_other_host_name_is_refused(sh, root, out):
    put(root + "/a", b"A")
    with sharing(sh, root) as p:
        assert p.ask("GET", "/a", host="evil.example:%d" % p.port)[0] == 403


def share_test_text_box(sh, root, out):
    with sharing(sh, root) as p:
        page = p.ask("GET", "/")[2]
        assert b"put('/shared.txt'" in page
        assert p.ask("PUT", "/shared.txt", b"https://example.com/x\n")[0] == 200
    assert get(root + "/shared.txt") == b"https://example.com/x\n"


def share_test_silent_callers_block_nobody(sh, root, out):
    put(root + "/a", b"A")
    with sharing(sh, root) as p:
        silent = [p.socket() for _ in range(6)]
        start = time.time()
        assert p.ask("GET", "/a")[2] == b"A"
        assert time.time() - start < 2
        for s in silent:
            s.close()


def share_test_head_byte_by_byte(sh, root, out):
    put(root + "/a", b"A")
    with sharing(sh, root) as p, p.socket() as s:
        for b in p.head("GET", "/a"):
            s.send(bytes([b]))
        assert p.answer(s)[2] == b"A"


def share_test_stops_when_left_alone(sh, root, out):
    put(root + "/.share_idle", b"200")
    start = len(sh.log)
    sh.keys("share" + EOL, re.compile(rb"sharing stopped"))
    sh.wait(PROMPT, start)


def share_test_esc_and_ctrl_c_stop_it(sh, root, out):
    for key in ("\x1b", "\x03"):
        sh.keys("share" + EOL, re.compile(rb"q stops\r?\n"))
        sh.keys(key, re.compile(rb"sharing stopped(.|\n)*" + PROMPT.pattern))


def share_test_upload_without_a_length(sh, root, out):
    with sharing(sh, root) as p:
        assert p.ask("PUT", "/x")[0] == 411
    assert files(root) == []


def share_test_broken_heads(sh, root, out):
    import random
    rng = random.Random(1)
    put(root + "/a", b"A")
    with sharing(sh, root) as p:
        good = [p.head("GET", "/a"), p.head("PUT", "/n", b"body") + b"body", p.head("GET", "/", cookie="a=1; " + p.cookie)]
        for i in range(300):
            data = bytearray(rng.choice(good))
            for _ in range(rng.randint(1, 8)):
                at = rng.randrange(len(data))
                what = rng.randrange(4)
                if what == 0:
                    data[at] = rng.choice(b" \r\n:%/.=;\x00\xff0123456789")
                elif what == 1:
                    del data[at:at + rng.randint(1, 30)]
                elif what == 2:
                    data[at:at] = data[at:at + rng.randint(1, 40)] * rng.randint(1, 80)
                else:
                    del data[at:]
                data = data or bytearray(b"x")
            with p.socket() as s:
                try:
                    s.sendall(data)
                    s.shutdown(socket.SHUT_WR)
                    while s.recv(65536):
                        pass
                except OSError:  # it may hang up on us
                    pass
        assert p.ask("GET", "/a")[2] == b"A"


def share_test_journey(sh, root, out):
    sh.cmd("echo gate 4 > ticket.txt")
    with sharing(sh, root) as p:
        assert b"ticket.txt" in p.ask("GET", "/")[2]
        assert p.ask("GET", "/ticket.txt")[2] == b"gate 4\n"
        assert p.ask("PUT", "/scan.pdf", b"%PDF-1")[0] == 200
    assert "sharing stopped" in sh.log.decode("utf-8", "replace")
    assert sh.cmd("cat scan.pdf") == "%PDF-1"


def check_ram(binary):
    """data + bss of the portable OS objects, against the budget and `mem`."""
    total = 0
    for name in ("main", "shell", "edit", "fs", "term", "keys", "net", "ssh", "clock", "lang", "web", "http", "pipe", "ask", "link", "roots", "mail", "tg", "inflate", "find", "share", "swap", "update", "nl"):
        text = subprocess.check_output(["size", "-m", "build/%s.o" % name], text=True)
        total += sum(int(n) for n in re.findall(r"\(__DATA, __(?:data|bss|common)\): (\d+)", text))
    with tempfile.TemporaryDirectory() as tmp:
        sh = OS(binary, tmp)
        reported = int(re.search(r"total\s+(\d+)", sh.cmd("mem")).group(1))
        sh.close()
    print("static RAM: %d bytes measured, %d reported by mem, budget %d" % (total, reported, 120 * 1024))
    assert 64 * 1024 < total <= 120 * 1024
    assert abs(total - reported) <= 256, "mem is missing a static buffer"


BINARY = []
def chip(root, running=b"old picoos " * 900):
    """The pretend flash: a picoos and the Wi-Fi firmware."""
    flash = bytearray(b"\xff" * 0x400000)
    flash[0x1000:0x1000 + len(running)] = running
    flash[0xC0000:0xC0000 + len(FW)] = FW
    put(root + "/.flash", bytes(flash))


def flash_at(root, at, n):
    return get(root + "/.flash")[at:at + n]


def release(new=b"new picoos " * 1000, kind=0, fw=None, load=0x10001000):
    return update_files.pack(kind, "2026-12-25 abc", new, fw or FW, load)


def published(root, **files):
    web = serve({"/u/%s.bin" % name: data for name, data in files.items()})
    put(root + "/.update", web.url.encode() + b"/u/\n")
    return web


FW, NEW = b"radio " * 500, b"new picoos " * 1000
INSTALL = re.compile(rb"install\? y/n ")


def update(sh, root, answer="y"):
    sh.keys("update" + EOL, INSTALL)
    os.write(sh.fd, answer.encode())


def gone(sh):
    """picoos restarted: the program ended on its own. A new one takes its place."""
    while sh.read(10):
        pass
    assert os.waitpid(sh.pid, 0)[1] == 0
    os.close(sh.fd)


def trial(sh, root):
    """Installs NEW and starts again: -> the new start's screen, at the question."""
    chip(root)
    with published(root, picoos=release()):
        update(sh, root)
        gone(sh)
    sh.__init__(BINARY[0], root, expect=re.compile(rb"n to go back"))


def update_test_new_version_is_swapped_in_and_kept(sh, root, out):
    trial(sh, root)
    assert b"New version 2026-12-25 abc." in sh.log and flash_at(root, 0x1000, len(NEW)) == NEW
    sh.keys("y", PROMPT)
    sh.close()
    sh.__init__(BINARY[0], root)
    assert flash_at(root, 0x1000, len(NEW)) == NEW and b"New version" not in sh.log


def update_test_n_brings_the_old_one_back(sh, root, out):
    trial(sh, root)
    os.write(sh.fd, b"n")
    gone(sh)
    sh.__init__(BINARY[0], root)
    assert flash_at(root, 0x1000, 11) == b"old picoos " and b"did not work out" in sh.log


def update_test_no_answer_brings_the_old_one_back(sh, root, out):
    trial(sh, root)
    os.kill(sh.pid, 9)  # our own child: the power is cut
    os.waitpid(sh.pid, 0)
    os.close(sh.fd)
    sh.__init__(BINARY[0], root)
    assert flash_at(root, 0x1000, 11) == b"old picoos " and b"did not work out" in sh.log


def refused(sh, root, why, **files):
    chip(root)
    before = flash_at(root, 0, 0xC0000)
    with published(root, **files):
        assert why in sh.cmd("update")
    assert flash_at(root, 0, 0xC0000) == before and flash_at(root, 0x308000, 4) == b"\xff" * 4


def update_test_installed_version_is_nothing_new(sh, root, out):
    refused(sh, root, "nothing new", picoos=release(b"old picoos " * 900))


def update_test_other_wifi_firmware_is_refused(sh, root, out):
    refused(sh, root, "from a computer", picoos=release(fw=b"other radio"))


def update_test_damaged_header_is_refused(sh, root, out):
    data = bytearray(release())
    data[20] ^= 1
    refused(sh, root, "not an update file", picoos=bytes(data))


def update_test_web_error_changes_nothing(sh, root, out):
    refused(sh, root, "not on the server")


def broken(sh, root, data, why):
    chip(root)
    with published(root, picoos=data):
        sh.keys("update" + EOL, INSTALL)
        assert why in sh.keys("y", PROMPT)
    assert flash_at(root, 0x308000, 4) == b"\xff" * 4 and flash_at(root, 0x1000, 11) == b"old picoos "


def update_test_short_file_is_not_installed(sh, root, out):
    broken(sh, root, release()[:-100], "the file is short")


def update_test_damaged_program_is_not_installed(sh, root, out):
    broken(sh, root, release()[:-1] + b"?", "the file is damaged")


def update_test_n_to_install_writes_nothing(sh, root, out):
    chip(root)
    before = get(root + "/.flash")
    with published(root, picoos=release()):
        sh.keys("update" + EOL, INSTALL)
        sh.keys("n", PROMPT)
    assert get(root + "/.flash") == before


def update_test_from_a_file(sh, root, out):
    chip(root)
    put(root + "/p.bin", release())
    sh.keys("update p.bin" + EOL, INSTALL)
    os.write(sh.fd, b"y")
    gone(sh)
    sh.__init__(BINARY[0], root, expect=re.compile(rb"n to go back"))
    sh.keys("y", PROMPT)
    assert flash_at(root, 0x1000, len(NEW)) == NEW


PLAY = dict(new=b"play " * 2000, kind=1, load=0x10310000)


def update_test_play_goes_into_its_slot(sh, root, out):
    chip(root)
    with published(root, picoos=release(b"old picoos " * 900), play=release(**PLAY)):
        sh.keys("update" + EOL, INSTALL)
        sh.keys("y", PROMPT)
    assert flash_at(root, 0x310000, len(PLAY["new"])) == PLAY["new"]


def update_test_broken_play_is_not_there(sh, root, out):
    chip(root)
    with published(root, picoos=release(), play=release(**PLAY)[:-100]):
        sh.keys("update" + EOL, INSTALL)
        assert "run update again" in sh.keys("y", PROMPT)
    assert flash_at(root, 0x310000, 4096) == b"\xff" * 4096
    assert flash_at(root, 0x308000, 4) == b"\xff" * 4  # and picoos was not touched


def run(job):
    """One test, in a process of its own: its name and what went wrong"""
    binary, name = job
    BINARY[:] = [binary]
    out = tempfile.mkdtemp(prefix="picoos-")
    root = os.path.join(out, "root")
    os.mkdir(root)
    put(os.path.join(out, "secret"), b"TOPSECRET\n")
    sh = None
    try:
        sh = OS(binary, root, 100 if name == "test_disk_full_keeps_data" else None)
        globals()[name](sh, root, out)
        sh.close()
    except Exception as e:
        if sh:
            os.kill(sh.pid, 9)  # our own child
        return name, repr(e)
    finally:
        shutil.rmtree(out)
    return name, ""


def main():
    failed = 0
    certs = tempfile.TemporaryDirectory()
    CERT[:] = certs.name + "/cert.pem", certs.name + "/key.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost", "-days", "2",
                    "-keyout", CERT[1], "-out", CERT[0]], check=True, capture_output=True)
    with concurrent.futures.ProcessPoolExecutor(6, multiprocessing.get_context("fork")) as pool:
        for binary in sys.argv[1:]:
            binary = os.path.abspath(binary)
            kinds = ("test_", "ask_test_", "mail_test_", "tg_test_", "share_test_", "update_test_") if "asan" in binary else ("test_",)  # only that build takes a pretend Claude, mail server or Telegram
            names = [k for k in globals() if k.startswith(kinds)]
            for name, wrong in pool.map(run, [(binary, name) for name in names]):
                if wrong:
                    failed += 1
                    print("FAIL %s %s: %s" % (os.path.basename(binary), name, wrong))
            print("%s: %d tests run" % (os.path.basename(binary), len(names)))
    check_ram(os.path.abspath(sys.argv[1]))
    print("FAILED: %d" % failed if failed else "OK")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
