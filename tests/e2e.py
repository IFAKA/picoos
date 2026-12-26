#!/usr/bin/env python3
"""User journeys on the simulated Pico, a picture of the screen after each step.
Usage: e2e.py picoos-e2e [JOURNEY...]   (make e2e, make e2e J="files web")

The real shell, console, screen driver and flash store; the radio is faked and TCP reaches only this Mac, where the
pretend servers of check.py listen. Not covered: yt, music, pins (the player), the browser, Bluetooth audio, ssh, TLS to
real sites, how long anything takes on the board.

build/e2e/JOURNEY/report.txt   every step: the keys and the screen as text ('>' marks a row with highlighted cells)
build/e2e/JOURNEY/NN-label.png the same screen as a picture
A journey fails only when an expected text does not come; what is confusing is for the reader of the screens."""
import concurrent.futures, multiprocessing, os, re, select, shutil, signal, socket, struct, subprocess, sys, tempfile, threading, time

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import check  # the pretend web, mail, Claude and Telegram servers

OUT = os.path.join("build", "e2e")
UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
BACK, ON = "\x1b[1;2A", "\x1b[1;2B"  # Shift+Up, Shift+Down (PageUp, PageDown too)
ESC, ENTER, BS, CC, CO, CQ, CS = "\x1b", "\r", "\x7f", "\x03", "\x0f", "\x11", "\x13"
NET = {"SIM_WIFI": "home:secret-1"}
GLYPHS = "ñÑáéíóúü¿¡─│┌┐└┘├┤┬┴┼█░·…←↑→↓"


def png(ppm, path):
    import zlib
    _, size, _, raw = ppm.split(b"\n", 3)
    w, h = map(int, size.split())
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + raw[y * w * 3:(y + 1) * w * 3] for y in range(h))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


class Pico:
    """One simulated Pico: a flash file that stays over boots, and the running program."""
    def __init__(self, binary, name):
        self.binary, self.dir, self.n, self.proc = binary, os.path.join(OUT, name), 0, None
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.tmp = tempfile.mkdtemp(prefix="picoos-e2e-")
        self.flash, self.shots = os.path.join(self.tmp, "flash"), os.path.join(self.tmp, "shot")
        self.report = open(os.path.join(self.dir, "report.txt"), "w")
        self.screen = []

    def boot(self, **env):
        self.stop()
        self.log = b""
        self.proc = subprocess.Popen([self.binary, self.flash, os.path.join(self.tmp, "end.ppm")], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=open(os.path.join(self.tmp, "err"), "w"), bufsize=0,
                                     env={**os.environ, "SIM_SHOTS": self.shots, **env})
        self.report.write("\n######## boot %s\n" % (" ".join("%s=%s" % i for i in env.items()) or "(nothing set up)"))
        assert select.select([self.proc.stdout], [], [], 20)[0], "no sign of life"
        self.settle()

    def settle(self, quiet=0.25, most=8.0):
        """Reads until nothing more comes."""
        end = time.time() + most
        while time.time() < end and select.select([self.proc.stdout], [], [], quiet)[0]:
            data = os.read(self.proc.stdout.fileno(), 65536)
            if not data:
                break
            self.log += data

    def send(self, keys, expect=None):
        start = len(self.log)
        # a line, then what it asks for; a lone Esc stays alone, or it would make Alt+letter of the next key
        for part in re.split("(?<=\r)|(?=\x1b)|(?<=\x1b)(?![\\[\x1b])", keys):
            if part:
                self.proc.stdin.write(part.encode())
                self.settle(0.08 if len(part) < len(keys) else 0.25)
        if expect:
            end = time.time() + 15
            while not re.search(expect.encode(), self.log[start:]):
                assert time.time() < end and self.proc.poll() is None, "no %r in %r; see %s" % (
                    expect, self.log[start:][-400:], self.dir)
                self.settle()

    def step(self, label, keys="", expect=None):
        """Types the keys and keeps the screen that follows. Returns it as text."""
        if keys:
            self.send(keys, expect)
        self.n += 1
        self.report.write("\n== %02d %s | typed %r\n" % (self.n, label, keys))
        if self.proc.poll() is not None:
            self.report.write("(the program ended, status %s)\n" % self.proc.returncode)
            return ""
        for f in (".ppm", ".txt"):
            if os.path.exists(self.shots + f):
                os.remove(self.shots + f)
        try:
            self.proc.wait(0.3 if keys.endswith("exit\r") else 0)  # it may be on its way out
            self.report.write("(the program ended, status %s)\n" % self.proc.returncode)
            return ""
        except subprocess.TimeoutExpired:
            pass
        os.kill(self.proc.pid, signal.SIGUSR1)  # our own child
        end = time.time() + 5
        while not os.path.exists(self.shots + ".txt"):
            assert time.time() < end, "no picture: " + self.dir
            time.sleep(0.01)
        cells = open(self.shots + ".txt", "rb").read()
        rows = [cells[r * 53:(r + 1) * 53] for r in range(30)]
        self.screen = ["".join(GLYPHS[(b & 127) - 1] if 0 < (b & 127) <= len(GLYPHS) else chr(b & 127) if b & 127 >= 32 else " "
                               for b in row).rstrip() for row in rows]
        for row, text in zip(rows, self.screen):
            self.report.write("%s|%s\n" % (">" if any(b & 128 for b in row) else " ", text))
        png(open(self.shots + ".ppm", "rb").read(), os.path.join(self.dir, "%02d-%s.png" % (self.n, re.sub(r"\W+", "-", label))))
        return "\n".join(self.screen)

    def note(self, text):
        self.report.write("NOTE %s\n" % text)

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.stdin.close()
            try:
                self.settle(0.5, 3)
                self.proc.wait(3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        if self.proc:
            err = open(os.path.join(self.tmp, "err")).read()
            assert "Sanitizer" not in err and "runtime error" not in err, err[:2000]

    def put(self, name, text):
        """Writes a file by typing it in the editor: any length, no newline added."""
        self.send("edit %s\r" % name)
        for at in range(0, len(text), 200):
            self.send(text[at:at + 200].replace("\n", "\r"))
        self.send(CS)
        self.send(CQ)

    def ready(self):
        """Boots and takes the keyboard search out of the way, without that in the report."""
        self.boot()
        self.send("x", "bt: stopped")
        self.send(BS + "clear\r")

    def online(self):
        """Wi-Fi saved and joined, without the steps in the report."""
        self.boot(**NET)
        self.send("wifi home\r")
        self.send("secret-1\r", "connected")
        self.send("clear\r")


# ---------------------------------------------------------------- journeys

def first_start(p):
    p.boot()
    p.step("power on, no keyboard saved")
    p.step("a key over USB", "x", "bt: stopped")
    p.step("erase it, ask for help", BS + "help\r")
    p.step("help all", "help all\r")
    p.step("help all, scrolled back", BACK * 5)
    p.step("help for one word", "clear\rhelp edit\r")
    p.step("help wifi", "help wifi\r")
    p.step("help unknown", "help frobnicate\r")
    p.step("question mark", "clear\r?\r")
    p.step("man", "man ls\r")
    p.step("mem and apps", "clear\rmem\rapps\r")
    p.step("exit at the prompt", "clear\rexit\r")


def wifi(p):
    env = {"SIM_WIFI": "my home:secret-pass-1"}
    p.boot(**env, SIM_BT="1", SIM_BT_SAVED="1")
    p.step("boot")
    p.step("wifi, nothing saved", "wifi\r")
    p.step("online command before wifi", "web example.com\r")
    p.step("leave whatever that was", "q")
    p.step("name with a space, no quotes", "clear\rwifi my home\r")
    p.step("escape it", ESC)
    p.step("quoted name, password prompt", 'clear\rwifi "my home"\r')
    p.step("half a password shows nothing", "secr")
    p.step("short password", ENTER)
    p.step("wrong password", 'wifi "my home"\rwrong-pass-1\r')
    p.step("unknown network", "clear\rwifi nope\rsecret-pass-1\r")
    p.step("right password", 'clear\rwifi "my home"\rsecret-pass-1\r')
    p.step("state", "wifi\r")
    p.step("ping", "clear\rping mac\rping nowhere\rping dead\rping\r")
    p.step("forget", "clear\rwifi off\rwifi\r")
    p.boot(**env, SIM_WIFI_FROM="999000000")
    p.step("boot, saved network not there")


def shell_typos(p):
    p.ready()
    p.step("typos", "sl\rLS\rEcho hi\rcd..\rls -l\r")
    p.step("missing things", "clear\rcat\rcat nope\rcd nope\rrm\rmkdir\rcp a\r")
    p.step("open quote and bare pipe", "clear\recho \"abc\r| wc\recho >\r")
    p.step("plain words online", "clear\ram i online\r")
    p.step("plain words remove", "clear\rdelete the file notes\r")
    p.step("plain words nonsense", "clear\rplease make me a sandwich\r")
    p.step("one unknown word", "clear\rfrobnicate\r")
    p.step("an apostrophe in a sentence", "clear\rask what's the time\rnote don't forget\rsearch what's new\r")
    p.step("a long question", "clear\rask " + "and then " * 17 + "why\r")
    p.step("history up", "clear\recho one\recho two\r" + UP + UP)
    p.step("ctrl-c drops the line", CC)
    p.step("tab completes", "clear\recho x > notes\recho y > news\rcat no\t")
    p.step("tab, two begin so: listed", CC + "clear\rcat n\t")
    p.step("escape at the prompt", CC + "clear\rhalf typed" + ESC)
    p.step("ctrl-l", CC + "clear\recho a\r\x0c")
    p.step("ctrl-d with text and without", CC + "clear\rab\x04")
    p.step("very long line", CC + "clear\recho " + "word " * 60)
    p.step("run it", ENTER)


def files(p):
    p.ready()
    p.step("make and list", "mkdir docs\recho hello > docs/a\recho world >> docs/a\rls\rls docs\r")
    p.step("read and copy", "clear\rcat docs/a\rcd docs\rcp a b\rmv b c\rls\rpwd\r")
    p.step("remove a full directory", "clear\rcd /\rrm docs\r")
    p.step("remove has no question", "clear\rrm docs/a\rls docs\r")
    p.step("copy over an existing file", "clear\recho keep > k\recho new > n\rcp n k\rcat k\r")
    p.step("move over an existing file", "clear\rmv n k\rls\r")
    p.step("redirect over a directory", "clear\recho x > docs\r")
    p.step("find", "clear\rfind hello\rfind world\rfind zzz\rfind\r")
    p.step("wildcard", "clear\rls *\rrm docs/*\r")
    for i in range(40):
        p.send("echo %d > f%02d\r" % (i, i))
    p.step("a long listing", "clear\rls\r")
    p.put("long", "\n".join("line %d" % i for i in range(1, 61)))
    p.step("a long file", "clear\rcat long\r")
    p.step("that file again, scrolled back", BACK)
    p.step("further", BACK + BACK)
    p.step("forward again", ON + ON + ON)
    p.step("a note", "clear\rnote buy milk\rnote\r")


def editor(p):
    p.ready()
    p.step("edit without a name", "edit\r")
    p.step("new file", "clear\redit todo\r")
    p.step("type", "milk\rbread\reggs")
    p.step("escape", ESC)
    p.step("q types a letter", "q")
    p.step("ctrl-c", CC)
    p.step("quit unsaved", BS + CQ)
    p.step("save", CS)
    p.step("quit", CQ)
    p.step("a long line", "clear\redit long\r" + "abcdefghij " * 8)
    p.step("help inside the editor", "\x08")
    p.step("leave unsaved", CQ + CQ)
    p.step("edit a directory", "clear\rmkdir d\redit d\r")
    for i in range(1, 61):
        p.send("echo line %d >> long2\r" % i)
    p.step("a long file opened", "clear\redit long2\r")
    p.step("many downs", DOWN * 45)


def pipes(p):
    p.ready()
    p.put("f", "\n".join("row %d" % i for i in range(1, 81)))
    p.step("filters", "clear\rgrep 7 f | head 3\rcat f | wc\rwc f\rgrep -v row f | wc\r")
    p.step("grep finds nothing", "clear\rgrep zzz f\r")
    p.step("more", "clear\rcat f | more\r")
    p.step("more: space", " ")
    p.step("more: b", "b")
    p.step("more: escape", ESC)
    p.step("two pipes", "clear\rcat f | grep 1 | wc\r")
    p.step("pipe into something else", "clear\rls | sort\rcat f | tail\r")
    p.step("help through more", "clear\rhelp all | more\r")
    p.step("leave", "q")


def web(p):
    page = (b"<html><head><title>News</title></head><body><h1>Today</h1><p>Rain tomorrow. <a href=\"two\">Read more</a> or "
            b"<a href=\"/missing\">the old one</a>.</p>" + b"".join(b"<p>paragraph %d of the page, with some words in it.</p>" % i
                                                               for i in range(60)))
    with check.serve({"/": page, "/two": b"<title>Two</title><p>second page</p>"}) as server:
        p.online()
        p.step("open", "web %s/\r" % server.url, "q quit")
        p.step("help key inside", "?")
        p.step("space", " ")
        p.step("end and top", "G")
        p.step("top", "g")
        p.step("follow link 1", "1\r", "second page")
        p.step("back", "b", "Today")
        p.step("a missing page", "2\r")
        p.step("back from it", "b")
        p.step("link that is not there", "9\r")
        p.step("search inside page", "/")
        p.step("escape the prompt", ESC)
        p.step("o address", "o")
        p.step("escape again", ESC)
        p.step("escape leaves?", ESC)
        url = server.url
    p.step("server gone", "clear\rweb %s/\r" % url)
    p.step("after it", "q")
    p.step("unknown host", "clear\rweb no.such.host\r")
    p.step("after it 2", "q")
    p.step("web alone", "clear\rweb\r")
    p.step("cancel", ESC)
    p.step("search alone", "clear\rsearch\r")
    p.step("cancel 2", ESC)
    p.step("search words, no internet", "clear\rsearch pico weather\r")
    p.step("after it 3", "q")
    p.step("get a file", "clear\rget %s/\r" % url)
    silent = socket.create_server(("127.0.0.1", 0))  # takes the call, never answers
    p.step("slow server, loading", "clear\rweb http://127.0.0.1:%d/\r" % silent.getsockname()[1])
    p.step("slow: q stops", "q")
    p.step("leave", "q")
    p.step("slow again", "clear\rweb http://127.0.0.1:%d/\r" % silent.getsockname()[1])
    p.step("an arrow does not stop", UP)
    p.step("slow: escape stops", ESC)
    p.step("leave 2", "q")
    silent.close()


def mail(p):
    check.CERT[:] = certificate(p)
    with tempfile.TemporaryDirectory() as root:
        messages = [check.letter("See you at eight.\n\nAna", subject="Dinner"),
                    check.letter("Line %d of a long letter.\n" * 40 % tuple(range(40)), sender="Bo <bo@z.org>",
                                 subject="A much longer subject that will not fit on one row of the screen")]
        with check.mailbox(root, *messages) as box:
            imap, smtp = box.account.split("\n")[2:4]
            p.online()
            p.step("no account yet", "mail\r")
            p.step("login asks the address", "clear\rmail login\r")
            p.step("cancel it", ESC)
            p.step("login, wrong password", "clear\rmail login\rme@x.org\r%s\r%s\rbad\r" % (imap, smtp))
            p.step("login", "clear\rmail login\rme@x.org\r%s\r%s\rgood pass\r" % (imap, smtp), "signed in")
            p.step("list", "clear\rmail\r")
            p.step("open 2", "clear\rmail 2\r")
            p.step("leave the message", "q")
            p.step("open 9", "clear\rmail 9\r")
            p.step("a wrong word", "clear\rmail inbox\r")
            p.step("reply opens the editor", "clear\rmail reply 1\r")
            p.step("type and save and quit", "ok, eight\r" + CS + CQ)
            p.step("scroll back at the question", BACK)
            p.step("say no", "n")
            p.step("new", "clear\rmail new ana@y.org\r")
            p.step("quit without typing", CQ)
            p.step("send later", "n")
    p.step("server gone", "clear\rmail\r")
    p.send("clear\rwifi off\r")
    p.step("mail with no wifi", "mail\r")


def tg(p):
    with tempfile.TemporaryDirectory() as root:
        server = check.telegram(root, signed=False)
        server.talks, server.people = check.family(), [check.Talk("user", 31, "Beto")]
        p.boot(SIM_TIME=str(int(time.time())), **NET)  # the pretend server wants a set clock
        p.send("wifi home\r")
        p.send("secret-1\r", "connected")
        p.send("clear\r")
        p.put(".tg_server", open(root + "/.tg_server").read())
        p.step("tg before login", "clear\rtg\r")
        p.step("login asks", "clear\rtg login\r")
        p.step("cancel", ESC)
        p.send("clear\rtg login\r")
        p.send("%d\r" % check.API_ID)
        p.send(check.API_HASH + "\r")
        p.step("phone typed", "+34 600-111 222\r", "code")
        p.step("wrong code", "11111\r")
        p.step("right code", check.CODE + "\r", "signed in")
        p.step("list", "clear\rtg\r", "q quit")
        p.step("list: ?", "?")
        p.step("list: j", "j")
        p.step("open with enter", ENTER)
        p.step("type a line", "on my way")
        p.step("sent", ENTER)
        p.step("q is a letter here", "q")
        p.step("escape", BS + ESC)
        p.step("leave the list", "q")
        p.step("open by number", "clear\rtg 2\r")
        p.step("escape to where", ESC)
        p.step("search nothing", "clear\rtg zzzz\r")
        p.step("leave search", "q")
        p.step("tg 99", "clear\rtg 99\r")
        p.step("logout asks?", "clear\rtg logout\r")
        p.stop()
        server.__exit__(AssertionError, None, None)


def ask(p):
    p.online()
    p.step("no key yet", "clear\rask what time is it\r")
    p.step("ask key prompt", "clear\rask key\r")
    p.step("key saved", "test-key\r")
    answers = [check.says("It is noon. " + "This is a long answer that wraps over several rows of the small screen. " * 4),
               check.says("Yes."), check.runs("echo hi > made"), check.says("I did not write it."),
               check.says("\n".join("line %d" % i for i in range(1, 51)))]
    server = check.serve({}, answers=[check.json.dumps(a).encode() for a in answers])
    with server:
        p.put(".ask_url", server.url + "/v1/messages")
        p.step("first answer", "clear\rask what time is it\r", "ask> ")
        p.step("next question", "really?\r", "ask> ")
        p.step("wants to write", "write a file\r", r"run it\? ")
        p.step("say no", "n", "ask> ")
        p.step("a long answer", "fifty lines\r")
        p.step("its start", BACK + BACK)
        p.step("leave with q?", "q")
        p.step("leave with escape", BS + ESC)
    p.step("server gone", "clear\rask hello\r")
    p.step("after it", ESC)


def hints(p):
    p.ready()
    p.step("nothing to hint", CO)
    p.step("some targets", ESC + "clear\rmkdir d\recho see 10.0.0.1 and me@host http://a.b/c > f\rcat f\rls\r" + CO)
    p.step("escape", ESC)
    p.step("a label", CO + "a")
    p.step("a wrong key", CC + "clear\rls\r" + CO + "9")


def share(p):
    p.ready()
    p.step("share with no wifi", "share\r")
    p.online()
    p.put("list", "milk")
    p.step("share", "clear\rshare\r", "q stops")
    shown = p.log.decode("latin1")
    port, code = int(re.findall(r"http://127\.0\.0\.1:(\d+)", shown)[-1]), re.findall(r"code (\d{6})", shown)[-1]

    def request(text):
        with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
            s.sendall(text.encode())
            data = b""
            while chunk := s.recv(65536):
                data += chunk
        p.settle()
        return data

    def post(c):
        return request("POST / HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nOrigin: http://127.0.0.1:%d\r\nContent-Length: %d\r\n\r\nc=%s"
                       % (port, port, len(c) + 2, c))

    post("%06d" % ((int(code) + 1) % 1000000))
    p.step("a wrong code on the phone")
    post(code)
    p.step("signed in from the phone")
    p.step("other keys", "lx")
    p.step("stop", "q")
    p.step("share a missing path", "clear\rshare nope\r")


def clock(p):
    p.ready()
    p.step("date never set", "date\rcal\r")
    p.step("set it", "clear\rdate 2026-12-26 10:00\rtz 1 eu\rdate\r")
    p.step("wrong forms", "clear\rdate tomorrow\rtimer\rtimer abc\ralarm 25:00\rtz x\r")
    p.step("timer and alarm", "clear\rtimer 10m tea\ralarm 7:30\rtimer\ralarm\r")
    p.step("how to remove them", "clear\rtimer off\ralarm off\rtimer\ralarm\r")
    p.step("what help says about timers", "clear\rhelp timer\r")
    p.step("stopwatch", "clear\rstopwatch\r")
    p.step("stopwatch keys", " ")
    p.step("stopwatch leave", "q")
    p.step("calc", "clear\rcalc 2+2\rcalc 1/0\rcalc (2\rcalc two plus two\rcalc\r")
    p.step("leave calc", CC)
    p.step("brightness", "clear\rbrightness\rbrightness 500\rbrightness 0\r")
    p.send("clear\recho sleep 1 > p\recho print 1/ >> p\r")
    p.step("a program with a mistake", "run p\r")
    p.send("clear\recho while 1 > loop\recho sleep 1 >> loop\recho end >> loop\r")
    p.step("an endless program", "run loop\r")
    p.step("ctrl-c stops it", CC)
    p.boot(SIM_BT="1", SIM_BT_SAVED="1")
    p.send("date 2026-12-26 10:00\rtimer 2s tea\rclear\r")
    time.sleep(2.5)
    p.settle()
    p.step("a timer rings at the prompt")
    p.step("a key closes it", "l")


def devices(p):
    p.ready()
    p.step("bt, nothing near", "bt\r")
    p.step("stop with q", "q")
    p.step("stop with escape", ESC)
    p.step("bt sound, nothing near", "clear\rbt sound\r")
    p.step("stop", "q")
    p.boot(SIM_BT="1", SIM_BT_SOUND="1")
    p.send("x")
    p.step("pairing works", CC + "clear\rbt\r")
    p.step("headphones", "clear\rbt sound\r..")
    p.boot(SIM_BT="1", SIM_BT_SAVED="1")
    p.step("yt with nothing", "clear\ryt\r")
    p.step("music", "clear\rmusic daft punk\r")
    p.step("pins", "clear\rpins cats\r")
    p.step("ssh alone", "clear\rssh\r")
    p.step("ssh no wifi", "clear\rssh me@host\r")
    p.step("update no wifi", "clear\rupdate\r")


def certificate(p):
    names = os.path.join(p.tmp, "cert.pem"), os.path.join(p.tmp, "key.pem")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost", "-days", "2",
                    "-keyout", names[1], "-out", names[0]], check=True, capture_output=True)
    return names


JOURNEYS = (first_start, wifi, shell_typos, files, editor, pipes, web, mail, tg, ask, hints, share, clock, devices)


def run(job):
    binary, name = job
    p = Pico(binary, name)
    try:
        globals()[name](p)
        p.stop()
    except Exception as e:
        p.report.write("\nFAILED %r\n" % e)
        if p.proc and p.proc.poll() is None:
            p.proc.kill()  # our own child
        return name, repr(e)[:600]
    finally:
        p.report.close()
        shutil.rmtree(p.tmp, ignore_errors=True)
    return name, ""


def main():
    binary = os.path.abspath(sys.argv[1])
    names = sys.argv[2:] or [f.__name__ for f in JOURNEYS]
    os.chdir(os.path.dirname(HERE))  # the pretend Telegram reads src/tg.c
    with concurrent.futures.ProcessPoolExecutor(6, multiprocessing.get_context("fork")) as pool:
        results = list(pool.map(run, [(binary, n) for n in names]))
    for name, wrong in results:
        print("%-12s %s" % (name, "FAILED " + wrong if wrong else "ok"))
    print("screens: %s/JOURNEY/report.txt and *.png" % OUT)
    sys.exit(any(w for _, w in results))


if __name__ == "__main__":
    main()
