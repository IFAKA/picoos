#!/usr/bin/env python3
"""picoos: use the Pico from this Mac. Plug it in with a USB data cable, then:

  picoos           type on the Pico, here in this terminal (waits for the board; Ctrl-] quits)
  picoos install   put the OS on the board (replaces the program on it, e.g. a game)
  picoos update    get the newest code of the OS, the player and the words model from GitHub, then install it
  picoos sound     play the Pico's sound also with no terminal open, from every login on (`picoos sound off` ends that)
  picoos help      this text

Once connected, type `help` to see what the Pico itself can do.
The sound of a video plays on this computer (needs mpv)."""
import errno, fcntl, glob, json, os, plistlib, re, select, shutil, signal, socket, subprocess, sys, tempfile, termios, time, tty

HERE = os.path.dirname(os.path.realpath(__file__))
PORTS = "/dev/cu.usbmodem*"
YT = os.path.join(HERE, "../player")
STATE = os.path.expanduser("~/.cache/picoos/state.json")
LOCK = os.path.expanduser("~/.cache/picoos/lock")  # held by the picoos someone types in: `listen` leaves the port to it
AGENT = "com.picoos.sound"
PLIST = os.path.expanduser("~/Library/LaunchAgents/%s.plist" % AGENT)
DAY = 86400


def write_all(fd, data):
    while data:
        data = data[os.write(fd, data):]


def find_ports():
    ports = sorted(glob.glob(PORTS))
    if not ports:
        print("Waiting for the Pico: plug it in with a USB data cable (Ctrl-C stops).")
        while not ports:
            time.sleep(0.5)
            ports = sorted(glob.glob(PORTS))
        time.sleep(0.5)  # the port appears a moment before it opens
    return ports


def load_state():
    try:
        with open(STATE) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def save_state(**changes):
    state = {**load_state(), **changes}
    os.makedirs(os.path.dirname(STATE), exist_ok=True)
    with open(STATE, "w") as f:
        json.dump(state, f)


def git(folder, *args):
    """The output of one git command, or None if it fails (no git, not a repo, no network)."""
    try:
        done = subprocess.run(["git", "-C", folder, *args], capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return None
    return done.stdout.strip() if done.returncode == 0 else None


def heads():
    """The version of the code here: the newest commit of the player and of the OS."""
    return " ".join(git(folder, "rev-parse", "HEAD") or "?" for folder in (YT, HERE))


def behind():
    """True if GitHub has newer code than this computer."""
    for folder in (YT, HERE):
        if git(folder, "fetch", "--quiet") is not None and int(git(folder, "rev-list", "--count", "HEAD..@{u}") or 0):
            return True
    return False


def offer_install():
    """Once a day, and only when someone is typing: say when the Pico is behind, and ask before flashing."""
    if os.environ.get("PICOOS_NO_UPDATE") or not os.isatty(0) or heads() == "? ?":
        return
    state, now = load_state(), time.time()
    if not state.get("installed"):
        return  # never built here: the board has the downloaded file, and there may be no tools to build
    if now - state.get("asked", 0) < DAY:
        return
    if state.get("installed") != heads():
        question, action = "The Pico may not have the newest code from this computer. Install it now (about 3 minutes)?", install
    elif now - state.get("checked", 0) > DAY and behind():
        question, action = "A newer version is on GitHub. Update the Pico now (about 3 minutes)?", update
    else:
        save_state(checked=now)
        return
    save_state(asked=now, checked=now)
    print(question + " (y/n) ", end="", flush=True)
    if sys.stdin.readline().strip().lower().startswith("y"):
        action()


held = None


def hold(seconds=4):
    """Tell `listen` to leave the port. False: another picoos is open."""
    global held
    if held:
        return True
    os.makedirs(os.path.dirname(LOCK), exist_ok=True)
    lock, end = open(LOCK, "w"), time.monotonic() + seconds
    while True:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            held = lock
            return True
        except BlockingIOError:
            if time.monotonic() > end:
                return False
            time.sleep(0.1)


def wanted():
    """Is a picoos open that someone types in?"""
    with open(LOCK, "w") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
        except BlockingIOError:
            return True
    return False


def pico_ports():
    """The ports of Picos only: `listen` opens them unasked, so never another board's."""
    found = []

    def walk(node, pico):
        if "idVendor" in node:
            pico = node["idVendor"] == 0x2E8A and node.get("idProduct") == 9
        if pico and "IOCalloutDevice" in node:
            found.append(node["IOCalloutDevice"])
        for child in node.get("IORegistryEntryChildren", []):
            walk(child, pico)

    out = subprocess.run(["ioreg", "-a", "-l", "-r", "-c", "IOUSBHostDevice"], capture_output=True).stdout
    for node in plistlib.loads(out) if out else []:
        walk(node, False)
    return sorted(set(found))


def listen():
    """`picoos sound` keeps this running: the Pico's sound while no terminal is open."""
    os.makedirs(os.path.dirname(LOCK), exist_ok=True)
    code = os.stat(__file__).st_mtime
    video, port = Video(), None
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))  # so that `finally` stops mpv
    try:
        while os.path.exists(__file__) and os.stat(__file__).st_mtime == code:  # new code: end, and launchd starts it again
            try:
                if wanted():
                    if port is not None:
                        os.close(port)
                        port = None
                        video.stop()
                        video.links = frozenset()
                elif port is None:
                    ports = pico_ports() if glob.glob(PORTS) else []
                    if len(ports) == 1:
                        port = open_port(ports[0])
                if port is None:
                    video.check(None) if video.sound.mpv else None
                    time.sleep(1)
                    continue
                video.check(port)
                if select.select([port], [], [], 0.05 if video.waiting else 0.2 if video.run or video.sound.mpv else 1)[0]:
                    data = os.read(port, 4096)
                    if not data:
                        raise OSError("the port closed")
                    video.watch(data, port)
            except OSError:  # the cable, or a restart between the OS and the player
                if port is not None:
                    os.close(port)
                    port = None
                    video.gone()
                time.sleep(0.2)
    finally:
        video.stop()


def sound(on):
    subprocess.run(["launchctl", "bootout", "gui/%d/%s" % (os.getuid(), AGENT)], capture_output=True)
    if not on:
        if os.path.exists(PLIST):
            os.remove(PLIST)
        print("Off: the Pico's sound plays only while picoos is open.")
        return
    missing = [name for name in ("mpv", "uvx") if not shutil.which(name)]
    if missing:
        sys.exit("Install first: " + ", ".join(missing))
    path = ":".join(dict.fromkeys([os.path.dirname(shutil.which(n)) for n in ("uvx", "mpv")] + ["/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin"]))
    os.makedirs(os.path.dirname(PLIST), exist_ok=True)
    with open(PLIST, "wb") as f:
        plistlib.dump({"Label": AGENT, "ProgramArguments": [shutil.which("python3") or sys.executable, os.path.join(HERE, "kbd.py"), "listen"],
                       "EnvironmentVariables": {"PATH": path}, "RunAtLoad": True, "KeepAlive": True, "ProcessType": "Interactive"}, f)
    for _ in range(20):  # the old one may need a moment to end
        done = subprocess.run(["launchctl", "bootstrap", "gui/%d" % os.getuid(), PLIST], capture_output=True, text=True)
        if not done.returncode:
            print("On: the Pico's sound plays with no terminal open. Off again: picoos sound off")
            return
        time.sleep(0.25)
    sys.exit("Could not start it: " + done.stderr.strip())


def install():
    hold()
    subprocess.run(["make", "-C", HERE, "pico", "hello"], check=True)
    browser = os.path.join(HERE, "../browser")
    if os.path.isdir(browser):  # always built now: an old one could sit where the files are
        subprocess.run(["make", "-C", browser, "pico", "OS=" + HERE], check=True)
        browser = os.path.join(browser, "build/pico/browser.elf")
    else:
        browser = None
    if not os.path.isdir("/Volumes/RP2350"):  # ask the running program to restart for flashing
        try:
            subprocess.run(["picotool", "reboot", "-f", "-u"], timeout=10)
        except subprocess.TimeoutExpired:
            pass  # it can hang although the board did restart
        for _ in range(30):
            if os.path.isdir("/Volumes/RP2350"):
                break
            time.sleep(0.5)
        else:
            sys.exit("Unplug the Pico, hold BOOTSEL, plug it in, then run: picoos install")
    # the player first, as an .elf: its .uf2 would carry an extra block for the end of flash
    subprocess.run(["picotool", "load", "-u", "-v", os.environ.get("YT_ELF") or os.path.join(HERE, "../player/build/ytplay.elf")], check=True)
    if browser:
        subprocess.run(["picotool", "load", "-u", "-v", browser], check=True)
    subprocess.run(["picotool", "load", "-u", "-v", os.path.join(HERE, "build/hello.elf")], check=True)
    subprocess.run(["picotool", "load", "-u", "-v", "-x", os.path.join(HERE, "build/pico/picoos.uf2")], check=True)
    if not os.environ.get("YT_ELF"):  # remember what is on the board now
        save_state(installed=heads())
    print("Installed. Now run: picoos")


class Sound:
    """A video's sound, played here by mpv and held to the moment the Pico says it is showing."""

    def __init__(self):
        self.mpv = self.fetch = self.sock = None

    def load(self, info):
        """`info` is what yt-dlp said about the sound, one line of JSON."""
        kept = self.kept
        self.stop()
        self.kept = kept  # Tab can come before the sound is found
        if not shutil.which("mpv"):
            print("\r\npicoos: no sound (mpv is not installed)", end="\r\n")
            return
        self.dir = tempfile.mkdtemp(prefix="picoos-")
        self.path = os.path.join(self.dir, "mpv")
        with open(os.path.join(self.dir, "info.json"), "wb") as f:
            f.write(info)
        # yt-dlp fetches it: it made the link and knows how to ask for it (YouTube often refuses other ways)
        self.fetch = subprocess.Popen(
            ["uvx", "yt-dlp[default]@latest", "-q", "--no-warnings", "-4", "--load-info-json", f.name, "-o", "-"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, start_new_session=True)
        self.mpv = subprocess.Popen(
            ["mpv", "--no-config", "--no-terminal", "--no-video", "--ytdl=no", "--pause", "--cache=yes", "--force-seekable=yes", "--volume=%d" % self.volume,
             "--input-ipc-server=" + self.path, "-"], stdin=self.fetch.stdout, start_new_session=True)
        self.fetch.stdout.close()

    def ask(self, *command):
        """One mpv command. None if mpv is not ready or says no."""
        try:
            if not self.sock:
                self.sock = socket.socket(socket.AF_UNIX)
                self.sock.settimeout(0.2)
                self.sock.connect(self.path)
                self.answers = self.sock.makefile("rb")
            self.sock.sendall(json.dumps({"command": command, "request_id": 1}).encode() + b"\n")
            while line := self.answers.readline():
                answer = json.loads(line)
                if answer.get("request_id") == 1:
                    return answer if answer.get("error") == "success" else None
        except (OSError, ValueError):
            pass
        if self.sock:
            self.sock.close()
        self.sock = None

    def at(self, seconds):
        """The Pico shows this moment now."""
        if not self.mpv:
            return
        now = time.monotonic()
        where = self.ask("get_property", "audio-pts")  # what is heard now; time-pos moves in 0.25 s steps
        if where is None:
            return  # still loading: the next report will find it
        if self.join is not None:  # the Pico starts the song again and has to catch up first
            if seconds < self.join - 12:
                return
            self.join, self.kept = None, False
        drift = where["data"] - seconds  # > 0: the sound is ahead of the picture
        # smoothed, so one late report does not count. Jump, never change mpv's speed: that moves its position by up to seconds
        self.drift = self.drift + (drift - self.drift) * 0.5 if self.playing else drift
        if (not self.playing or abs(self.drift) > 0.1) and now - self.moved > 1.5:
            self.ask("set_property", "time-pos", seconds)
            self.moved = now
            self.drift = 0.0
        if not self.playing:
            self.ask("set_property", "pause", False)
            self.playing = True
        self.heard = now

    def loading(self):
        """Is it on its way, with nothing to hear yet?"""
        return bool(self.mpv) and self.mpv.poll() is None and not self.fetch.poll() and self.ask("get_property", "audio-pts") is None

    def louder(self, by):
        """Kept for the next songs too: each one is a new mpv."""
        self.volume = min(max(self.volume + by, 0), 130)
        if self.mpv:
            self.ask("set_property", "volume", self.volume)

    def pause(self):
        if self.mpv and self.playing:
            self.ask("set_property", "pause", True)
            self.playing = False

    def tick(self):
        """No report for a while: the picture is waiting, so the sound waits too."""
        if self.fetch and self.fetch.poll() and not self.told:
            print("\r\npicoos: no sound (the download of it failed)", end="\r\n")
            self.told = True
        if self.playing and not self.kept and time.monotonic() - self.heard > 1.5:
            self.ask("set_property", "pause", True)
            self.playing = False

    volume = 100
    kept = False  # the Pico shows a list: play on without it
    join = None  # where the sound was when the Pico came back
    playing = told = False
    drift = 0.0
    heard = moved = 0.0

    def stop(self):
        if self.sock:
            self.sock.close()
        if self.mpv:
            for program in (self.mpv, self.fetch):
                try:
                    os.killpg(program.pid, signal.SIGKILL)  # uvx starts yt-dlp as a second process
                except (ProcessLookupError, PermissionError):
                    pass  # already ended
                program.wait()
            shutil.rmtree(self.dir, ignore_errors=True)
        self.mpv = self.fetch = self.sock = None
        self.playing, self.told, self.heard, self.moved = False, False, 0.0, 0.0


class Video:
    """`yt LINK` on the Pico asks, in an invisible sequence, where the video itself is.
    This Mac finds that address; the Pico downloads and plays it."""
    ASK = re.compile(rb"\x1b\]7777;get;([^\x07]{1,300})\x07")
    SND = re.compile(rb"\x1b\]7777;(snd|alt);([^\x07]{1,300})\x07")  # the Pico plays this video by itself: this Mac only plays the sound
    FIND = re.compile(rb"\x1b\]7777;find;(\d);([^\x07]{1,300})\x07")
    TIME = re.compile(rb"\x1b\]7777;t;(\d{1,9})\x07")
    PAUSE = b"\x1b]7777;p\x07"
    KEEP = b"\x1b]7777;keep\x07"  # Tab: the Pico goes to its list, the music plays on
    STOP = b"\x1b]7777;stop\x07"  # the list was left
    WAIT = b"\x1b]7777;wait\x07"  # the first picture is ready: may it start?
    waiting = False  # told it to hold the picture until the sound is ready
    back = False
    VOLUME = re.compile(rb"\x1b\]7777;v;([+-])\x07")
    LINK = re.compile(rb"https://(www\.|m\.|music\.)?(youtube\.com|youtu\.be)/[A-Za-z0-9_\-/?=&.%]+")

    def __init__(self):
        self.run, self.seen, self.sound = None, b"", Sound()

    def watch(self, data, port):
        self.seen += data
        if self.PAUSE in self.seen:
            self.sound.pause()
            self.seen = self.seen.split(self.PAUSE)[-1]
        if times := list(self.TIME.finditer(self.seen)):
            if not self.back:
                self.sound.at(int(times[-1][1]) / 1000)
            self.seen = self.seen[times[-1].end():]
            if self.back:  # the player is up again on the same song: tell it where the sound is
                self.back = False
                where = self.sound.ask("get_property", "time-pos")
                if where:
                    self.sound.join = int(where["data"])
                    write_all(port, b"@%d\n" % self.sound.join)
                else:
                    self.sound.kept = False  # it ended meanwhile
                    self.sound.stop()
        while found := self.VOLUME.search(self.seen):
            self.seen = self.seen[:found.start()] + self.seen[found.end():]
            self.sound.louder(5 if found[1] == b"+" else -5)
        while found := self.FIND.search(self.seen):
            self.seen = self.seen[found.end():]
            write_all(port, self.search(found[2].decode(errors="replace"), int(found[1])))
        if self.KEEP in self.seen:
            self.seen = self.seen.split(self.KEEP)[-1]
            self.sound.kept = True
        if self.STOP in self.seen:
            self.seen = self.seen.split(self.STOP)[-1]
            if self.sound.kept:
                self.stop()
        while found := self.SND.search(self.seen):
            self.seen = self.seen[found.end():]
            kind, link = found[1], found[2]
            if kind == b"alt" and any(link[-11:] in known for known in self.links):  # the video's id: we have it
                continue
            if link in self.links and self.sound.kept:  # the song that is playing: do not start it over
                self.back = True
                continue
            self.stop()
            self.back = False
            if self.LINK.fullmatch(link):
                self.links = (self.links if kind == b"alt" else frozenset()) | {link}
                self.launch("139/ba[ext=m4a][abr<80]/140/ba", link.decode(), audio=True)  # dubbed videos name them 139-0, 139-1: take the original
        if self.WAIT in self.seen:
            self.seen = self.seen.split(self.WAIT)[-1]
            self.waiting = True
            write_all(port, b"\x1b[98~")
            self.go(port)
        while found := self.ASK.search(self.seen):
            self.seen = self.seen[found.end():]
            self.stop()
            if not self.LINK.fullmatch(found[1]):  # a file shown by `cat` must not run anything else
                print("picoos: not a YouTube link", end="\r\n")
                write_all(port, b"q\n")
                continue
            # itag 160 is 144p H.264, what the player decodes; 139 or 140 the sound, for this computer;
            self.launch("160,139/140", found[1].decode())
        self.seen = self.seen[-400:]

    def launch(self, formats, link, audio=False):
        """yt-dlp asks YouTube about the link. -4: the Pico uses the same kind of address."""
        self.audio = audio
        self.out = tempfile.TemporaryFile()  # more than a pipe holds, and it is read only at the end
        self.run = subprocess.Popen(
            ["uvx", "yt-dlp[default]@latest", "--no-playlist", "-q", "--no-warnings", "-4", "-f", formats, "-j", "--", link],
            stdin=subprocess.DEVNULL, stdout=self.out, stderr=subprocess.PIPE, start_new_session=True)

    audio = False

    @staticmethod
    def search(words, page=0):
        """Up to 8 lines `title TAB link`, then an empty line: what the Pico shows for `yt WORDS`."""
        try:
            out = subprocess.run(
                ["uvx", "yt-dlp[default]@latest", "-q", "--no-warnings", "-4", "--flat-playlist", "--print",
                 "%(duration)s\t%(title).48s\t%(channel).24s\t%(id)s", "--", "ytsearch%d:%s" % (8 * page + 8, words)],
                stdin=subprocess.DEVNULL, capture_output=True, timeout=25).stdout.decode(errors="replace").encode("ascii", "ignore").decode()  # the screen has no emoji
        except (OSError, subprocess.TimeoutExpired):
            out = ""
        lines = []
        for line in out.splitlines()[8 * page:]:
            parts = line.split("\t")
            if len(parts) < 4 or not re.fullmatch(r"[A-Za-z0-9_\-]{11}", parts[-1]):
                continue
            try:
                t = int(float(parts[0]))
                length = "%d:%02d:%02d" % (t // 3600, t // 60 % 60, t % 60) if t >= 3600 else "%d:%02d" % (t // 60, t % 60)
            except ValueError:
                continue  # no length: a live stream, which the player cannot play yet
            title, channel = " ".join(parts[1:-2]).strip()[:40], parts[-2].strip()
            lines.append("%8s %s\x1f%s\thttps://www.youtube.com/watch?v=%s\n" % (length, title, channel, parts[-1]))
        return ("".join(lines) + "\n").encode()

    def go(self, port):
        """The picture waits for the sound: start it once that is ready, or will not come."""
        if self.waiting and port is not None and (self.back or not self.run and not self.sound.loading()):
            self.waiting = False
            write_all(port, b"\x1b[97~")

    def check(self, port):
        """Send the address to the Pico once yt-dlp has it."""
        self.sound.tick()
        self.go(port)
        if not self.run or self.run.poll() is None:
            return
        err = self.run.communicate()[1]
        self.out.seek(0)
        out = self.out.read()
        links = [line for line in out.splitlines() if line.startswith(b"{")]  # one per format
        if self.audio:  # the Pico has the video address already: this is only the sound
            failed = self.run.returncode or not links
            self.run = None
            if failed:
                print("\r\npicoos: no sound", end="\r\n")
            else:
                self.sound.load(links[0])
            return
        if self.run.returncode or not links:
            why = err.decode(errors="replace").strip().splitlines()
            print("\r\npicoos: no video: %s" % (why[-1] if why else "?"), end="\r\n")
            write_all(port, b"q\n")
        else:
            if len(links) > 1:
                self.sound.load(links[1])
            write_all(port, json.loads(links[0])["url"].encode() + b"\n")
        self.run = None

    def gone(self):
        """The board restarted. Once a video has started, that means it is over."""
        self.waiting = False
        if self.sound.heard and not self.sound.kept:
            self.sound.stop()
            self.links = frozenset()  # if it was only the cable, the player names the song again

    links = frozenset()  # the links that mean the song now playing

    def stop(self):
        self.sound.kept, self.sound.join = False, None
        self.sound.stop()
        if self.run and self.run.poll() is None:
            os.killpg(self.run.pid, signal.SIGINT)
            self.run.wait()
        self.run = None


def open_port(name):
    port = os.open(name, os.O_RDWR | os.O_NOCTTY)
    fcntl.ioctl(port, termios.TIOCEXCL)  # two readers would take each other's replies
    tty.setraw(port, termios.TCSANOW)
    write_all(port, b"\x1b[99~")  # an unused key: makes picoos redraw its line
    return port


def update():
    if not os.path.isdir(YT):  # the player moved to its own repo
        subprocess.run(["git", "clone", "https://github.com/IFAKA/pico-player.git", YT], check=True)
    for folder in (YT, os.path.join(HERE, "../nl"), HERE):
        print("updating " + os.path.basename(os.path.realpath(folder)))
        subprocess.run(["git", "-C", folder, "pull", "--ff-only"], check=True)
    install()


def main():
    args = sys.argv[1:]
    if args == ["install"]:
        return install()
    if args == ["update"]:
        return update()
    if args == ["listen"]:
        return listen()
    if args in (["sound"], ["sound", "on"], ["sound", "off"]):
        return sound(args[-1] != "off")
    if args and not args[0].startswith("/dev/"):
        print(__doc__)
        return
    offer_install()
    ports = args or find_ports()
    if len(ports) != 1:
        sys.exit("More than one board. Pick one: " + " or ".join("picoos " + p for p in ports))
    busy = "picoos is already open in another window. Close that one first."
    if not hold():
        sys.exit(busy)
    for wait in range(20, -1, -1):  # `listen` lets go within about a second
        try:
            port = open_port(ports[0])
            break
        except OSError as e:
            if e.errno != errno.EBUSY:
                raise
            if not wait:
                sys.exit(busy)
            time.sleep(0.2)
    saved = termios.tcgetattr(0) if os.isatty(0) else None
    print("Connected. Type help. Ctrl-] quits. Nothing answers? Run: picoos install")
    size = shutil.get_terminal_size()
    if size.columns < 53 or size.lines < 30:
        print("Make this window bigger: at least 53 wide and 30 tall.")
    video = Video()
    try:
        if saved:
            tty.setraw(0)
        log = open(os.environ["PICOOS_LOG"], "ab") if os.environ.get("PICOOS_LOG") else None
        while True:
            try:
                ready = select.select([0, port], [], [], 0.05 if video.waiting else 0.2)[0]
                video.check(port)
                if port in ready:
                    data = os.read(port, 4096)
                    if not data:
                        raise OSError("the port closed")
                    write_all(1, data)
                    if log:
                        log.write(data)
                        log.flush()
                    video.watch(data, port)
                if 0 in ready:
                    data = os.read(0, 256)
                    if not data or b"\x1d" in data:
                        break
                    write_all(port, data)
            except OSError:  # the Pico restarts between the OS and the video player
                os.close(port)
                port = None
                video.gone()
                while port is None:
                    if select.select([0], [], [], 0.2)[0] and b"\x1d" in os.read(0, 256):
                        return
                    try:
                        port = open_port(ports[0])
                    except OSError:
                        pass
    except OSError as e:
        print("\r\nlost the port: %s" % e, end="\r\n")
    finally:
        video.stop()
        if saved:
            termios.tcsetattr(0, termios.TCSADRAIN, saved)
        print()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(1)
