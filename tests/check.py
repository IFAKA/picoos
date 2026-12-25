#!/usr/bin/env python3
"""Drives the real binaries through a pseudo-terminal. Usage: check.py BIN..."""
import base64, ctypes, email, email.policy, email.utils, fcntl, hashlib, http.server, json, os, pty, re, resource, select, shutil, socket, ssl, struct, subprocess, sys, tempfile, termios, threading, time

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
        if self.log.endswith(b"ask> \x1b[K") or self.log.endswith(b"ask> "):
            self.keys(EOL, PROMPT)
        os.write(self.fd, ("exit" + EOL).encode())
        while True:
            data = self.read(10)
            if not data:
                break
            self.log += data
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
    with serve({"/": page, "/two": b"<p>second page</p>"}) as web:
        shown = sh.keys("web %s/%s" % (web.url, EOL), re.compile(rb"q quit"))
        assert "Cafe & te" in shown and "next[1]" in shown and "menu" not in shown and "var no" not in shown, shown
        sh.keys("1" + EOL, re.compile(rb"second page(.|\n)*q quit"))
        sh.keys("b", re.compile(rb"Cafe(.|\n)*q quit"))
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
        assert 'Hola - "senor"\r\nbye' in sh.keys("ask hi there" + EOL, ASK)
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
        assert "Jose           manana si" in sh.cmd("mail")  # the screen has only ASCII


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
PRIMES = []


class telegram:
    """A pretend Telegram server, also strict with what picoos sends. spoil: what it does wrong."""
    def __init__(self, root, spoil=""):
        while len(PRIMES) < 2:
            p = int(subprocess.check_output(["openssl", "prime", "-generate", "-bits", "1024"]))
            if p % 65537 != 1:
                PRIMES.append(p)
        self.spoil, self.pings, self.wrong, self.n = spoil, 0, [], PRIMES[0] * PRIMES[1]
        self.prime = int.from_bytes(bytes(int(b, 16) for b in re.findall(
            r"0x(\w\w)", re.search(r"dh_prime\[256\] = \{(.*?)\}", open("src/tg.c").read(), re.S)[1])), "big")
        self.server = socket.create_server(("127.0.0.1", 0))
        shown = self.n + 2 if spoil == "key" else self.n
        put(root + "/.tg_server", b"127.0.0.1 %d 10002 %0512x" % (self.server.getsockname()[1], shown))
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        c = self.server.accept()[0]
        c.settimeout(10)
        try:
            with c, c.makefile("rb") as self.f:
                self.c = c
                self.talk()
        except (OSError, EOFError):
            pass
        except Exception as e:
            self.wrong.append("line %d: %r" % (e.__traceback__.tb_next.tb_lineno, e))

    def packet(self, data):
        self.c.sendall(struct.pack("<I", len(data)) + data)

    def receive(self):
        head = self.f.read(4)
        if len(head) < 4:
            raise EOFError
        return self.f.read(struct.unpack("<I", head)[0])

    def plain(self, data):
        self.packet(struct.pack("<QQI", 0, int(time.time()) << 32 | 1, len(data)) + data)

    def ask(self, kind):
        data = self.receive()
        key, number, n = struct.unpack("<QQI", data[:20])
        assert not key and n == len(data) - 20 and number % 4 == 0 and number > getattr(self, "last", 0)
        assert abs((number >> 32) - time.time()) < 15 * 3600  # picoos sends its local time
        self.last = number
        assert data[20:24] == struct.pack("<I", kind)
        return data[24:]

    def secret(self, body, number=None, session=None, spoil=""):
        self.count = getattr(self, "count", 0) + 1
        number = number or int(time.time()) << 32 | self.count * 4 + 1
        size = len(body) + (4096 if spoil == "length" else 0)
        data = self.salt + (session or self.session) + struct.pack("<QII", number, 1, size) + body
        data += os.urandom(12 + -(len(data) + 12) % 16)
        name = sha256(self.key[96:128] + data)[8:24]
        data = self.key_id + name + ige(True, *self.keys(name, 8), data)
        if spoil == "tampered":
            data = data[:-1] + bytes([data[-1] ^ 1])
        self.packet(data)
        return data

    def keys(self, name, x):
        a, b = sha256(name + self.key[x:x + 36]), sha256(self.key[40 + x:76 + x] + name)
        return a[:8] + b[8:24] + a[24:], b[:8] + a[8:24] + b[24:]

    def talk(self):
        spoil = self.spoil
        assert self.f.read(4) == b"\xee" * 4
        nonce, mine = self.ask(0xbe7e8ef1), os.urandom(16)
        if spoil == "closed":
            return
        if spoil == "refused":
            return self.packet(struct.pack("<i", -404))
        if spoil == "huge":
            return self.c.sendall(b"\xff\xff\xff\x7f")
        if spoil == "short":
            return self.plain(struct.pack("<I", 0x05162463) + nonce)
        p, q = 1229739323, 1402015859
        rsa = tl(self.n.to_bytes(256, "big")) + tl(b"\1\0\1")
        said = bytes(16) if spoil == "nonce" else nonce
        self.plain(struct.pack("<I", 0x05162463) + said + mine + tl((p * q).to_bytes(8, "big")) +
                   struct.pack("<IIQ", 0x1cb5c415, 2, 7) + sha1(rsa)[-8:])

        data = self.ask(0xd712e4be)
        assert data[:32] == nonce + mine
        pp, data = untl(data[32:])
        qq, data = untl(data)
        assert (pp, qq) == (p.to_bytes(4, "big"), q.to_bytes(4, "big")) and data[:8] == sha1(rsa)[-8:]
        d = pow(65537, -1, (PRIMES[0] - 1) * (PRIMES[1] - 1))
        box = pow(int.from_bytes(untl(data[8:])[0], "big"), d, self.n).to_bytes(256, "big")
        key = bytes(x ^ y for x, y in zip(box[:32], sha256(box[32:])))
        box = ige(False, key, bytes(32), box[32:])
        inner = box[:192][::-1]
        assert sha256(key + inner) == box[192:] and inner[:4] == struct.pack("<I", 0xa9f55f95)
        a, inner = untl(inner[4:])
        b, inner = untl(inner)
        e, inner = untl(inner)
        assert a == (p * q).to_bytes(8, "big") and (b, e) == (pp, qq) and inner[:32] == nonce + mine
        new = inner[32:64]
        assert inner[64:68] == struct.pack("<I", 10002)

        prime = self.prime - 2 if spoil == "prime" else self.prime
        secret = int.from_bytes(os.urandom(256), "big")
        half = {"small": 1, "big": self.prime - 1}.get(spoil) or pow(3, secret, self.prime)
        k1, k2, k3 = sha1(new + mine), sha1(mine + new), sha1(new + new)
        aes = k1 + k2[:12], k2[12:] + k3 + new[:4]
        answer = struct.pack("<I", 0xb5890dba) + nonce + mine + struct.pack("<I", 5 if spoil == "g" else 3)
        answer += tl(prime.to_bytes(256, "big")) + tl(half.to_bytes(256, "big")) + struct.pack("<I", int(time.time()))
        answer = (bytes(20) if spoil == "hash" else sha1(answer)) + answer
        answer += os.urandom(-len(answer) % 16)
        self.plain(struct.pack("<I", 0xd0e8075c) + nonce + mine + tl(ige(True, *aes, answer)))

        before, halves, self.last = 0, set(), 0  # from here on picoos goes by our clock, which may be behind its own
        while True:
            data = self.ask(0xf5045f1f)
            assert data[:32] == nonce + mine
            box = ige(False, *aes, untl(data[32:])[0])
            inner = box[20:]
            assert inner[:36] == struct.pack("<I", 0x6643b654) + nonce + mine
            assert struct.unpack("<Q", inner[36:44])[0] == before
            theirs, rest = untl(inner[44:])
            assert box[:20] == sha1(inner[:len(inner) - len(rest)]) and len(rest) < 16 and theirs not in halves
            halves.add(theirs)
            self.key = pow(int.from_bytes(theirs, "big"), secret, self.prime).to_bytes(256, "big")
            name = sha1(self.key)
            again = spoil == "retry" and len(halves) == 1
            proof = sha1(new + (b"\2" if again else b"\1") + name[:8])[-16:]
            self.plain(struct.pack("<I", 0x46dc1fb9 if again else 0x3bcbf734) + nonce + mine +
                       (bytes(16) if spoil == "proof" else proof))
            if not again:
                break
            before = struct.unpack("<Q", name[:8])[0]
        self.key_id, self.salt = name[-8:], bytes(x ^ y for x, y in zip(new, mine[:8]))
        while True:
            self.ping()

    def ping(self):
        spoil, data = self.spoil, self.receive()
        assert data[:8] == self.key_id
        data, name = ige(False, *self.keys(data[8:24], 0), data[24:]), data[8:24]
        assert sha256(self.key[88:120] + data)[8:24] == name and data[:8] == self.salt
        self.session = data[8:16]
        number, count, n = struct.unpack("<QII", data[16:32])
        assert number > self.last and number % 4 == 0 and count == self.pings * 2 + 1 and 12 <= len(data) - 32 - n < 28
        self.last = number
        self.pings += 1
        assert n == 12 and data[32:36] == struct.pack("<I", 0x7abe77ec)
        pong = struct.pack("<IQ", 0x347773c5, number) + data[36:44]
        salt = os.urandom(8)
        other = struct.pack("<IQIi", 0xedab447b, number, count, 48) + salt
        if spoil == "salt" and self.pings == 1:
            first = self.secret(other)
            self.salt = salt
            self.packet(first)
            return
        if spoil == "old":
            self.secret(other, int(time.time()) - 400 << 32 | 1)
            self.secret(other, int(time.time()) + 400 << 32 | 1)
        if spoil == "container":
            made = struct.pack("<IQQ", 0x9ec20908, number, 1) + self.salt
            both = b"".join(struct.pack("<QII", int(time.time()) << 32 | i, 1, len(m)) + m for i, m in ((1, made), (5, pong)))
            return self.secret(struct.pack("<II", 0x73f1f8dc, 2) + both)
        if spoil == "clock":
            return self.secret(struct.pack("<IQIi", 0xa7eff811, number, count, 17))
        self.secret(pong, session=bytes(8) if spoil == "session" else None, spoil=spoil)


def tg(sh, root, spoil=""):
    server = telegram(root, spoil)
    said = sh.cmd("tg")
    server.thread.join(5)
    server.server.close()
    assert not server.wrong, (spoil, server.wrong, said)
    return said, server.pings


def tg_test_connects(sh, root, out):
    for spoil, pings in ("", 1), ("container", 1), ("retry", 1), ("salt", 2), ("old", 1):
        said = tg(sh, root, spoil)
        assert "secure connection made" in said[0] and said[1] == pings, (spoil, said)


def tg_test_pretenders(sh, root, out):
    for spoil, why in (("key", "does not know"), ("nonce", "strange answer"), ("prime", "new numbers"), ("g", "new numbers"),
                       ("small", "unsafe"), ("big", "unsafe"), ("hash", "strange answer"), ("proof", "strange answer")):
        said = tg(sh, root, spoil)
        assert why in said[0] and "secure" not in said[0] and not said[1], (spoil, said)


def tg_test_broken_answers(sh, root, out):
    for spoil, why in (("closed", "closed the connection"), ("refused", "error 404"), ("huge", "strange answer"),
                       ("short", "strange answer"), ("tampered", "strange answer"), ("session", "strange answer"),
                       ("length", "strange answer"), ("clock", "error 17")):
        said = tg(sh, root, spoil)
        assert why in said[0] and "secure" not in said[0], (spoil, said)


def check_ram(binary):
    """data + bss of the portable OS objects, against the budget and `mem`."""
    total = 0
    for name in ("main", "shell", "edit", "fs", "term", "keys", "net", "ssh", "clock", "lang", "web", "http", "pipe", "ask", "link", "roots", "mail", "tg", "find", "nl"):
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
    failed = 0
    certs = tempfile.TemporaryDirectory()
    CERT[:] = certs.name + "/cert.pem", certs.name + "/key.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost", "-days", "2",
                    "-keyout", CERT[1], "-out", CERT[0]], check=True, capture_output=True)
    for binary in sys.argv[1:]:
        binary = os.path.abspath(binary)
        kinds = ("test_", "ask_test_", "mail_test_", "tg_test_") if "asan" in binary else ("test_",)  # only that build takes a pretend Claude, mail server or Telegram
        tests = [v for k, v in globals().items() if k.startswith(kinds)]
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
