#!/usr/bin/env python3
"""picoos: use the Pico from this Mac. Plug it in with a USB data cable, then:

  picoos           type on the Pico, here in this terminal (waits for the board; Ctrl-] quits)
  picoos install   put the OS on the board (replaces the program on it, e.g. a game)
  picoos update    get the newest code of the OS and the player from GitHub, then install it
  picoos help      this text

Once connected, type `help` to see what the Pico itself can do.
The sound of a video plays on this computer (needs mpv)."""
import glob, json, os, re, select, shutil, signal, socket, subprocess, sys, tempfile, termios, time, tty

import music

HERE = os.path.dirname(os.path.realpath(__file__))
PORTS = "/dev/cu.usbmodem*"
YT = os.path.join(HERE, "../yt")
STATE = os.path.expanduser("~/.cache/picoos/state.json")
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


def install():
    subprocess.run(["make", "-C", HERE, "pico"], check=True)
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
    subprocess.run(["picotool", "load", "-v", os.environ.get("YT_ELF") or os.path.join(HERE, "../yt/build/ytplay.elf")], check=True)
    subprocess.run(["picotool", "load", "-v", "-x", os.path.join(HERE, "build/pico/picoos.uf2")], check=True)
    if not os.environ.get("YT_ELF"):  # remember what is on the board now
        save_state(installed=heads())
    print("Installed. Now run: picoos")


class Sound:
    """A video's sound, played here by mpv and held to the moment the Pico says it is showing."""

    def __init__(self):
        self.mpv = self.fetch = self.sock = None

    def load(self, info):
        """`info` is what yt-dlp said about the sound, one line of JSON."""
        self.stop()
        self.speed = 1.0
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
            ["mpv", "--no-config", "--no-terminal", "--no-video", "--ytdl=no", "--pause", "--cache=yes", "--force-seekable=yes",
             "--input-ipc-server=" + self.path, "-"], stdin=self.fetch.stdout, start_new_session=True)
        self.fetch.stdout.close()

    def stream(self, info):
        """A song: curl gets the address, seconds sooner than a second yt-dlp."""
        self.stop()
        if not shutil.which("mpv"):
            print("\r\npicoos: no sound (mpv is not installed)", end="\r\n")
            return
        info = json.loads(info)
        self.dir = tempfile.mkdtemp(prefix="picoos-")
        self.path = os.path.join(self.dir, "mpv")
        # curl, not mpv itself: YouTube answers mpv's way of asking with 403
        wait = min(max((info.get("available_at") or 0) - time.time(), 0), 15)  # YouTube answers 403 before that
        # -r 0-: without a range the server sends at a crawl
        self.fetch = subprocess.Popen(["sh", "-c", 'sleep "$1"; shift; exec curl -sfL -4 -r 0- "$@"', "sh", "%.1f" % wait,
                                       "-A", info["http_headers"]["User-Agent"], "--", info["url"]],
                                      stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, start_new_session=True)
        self.mpv = subprocess.Popen(
            ["mpv", "--no-config", "--no-terminal", "--no-video", "--ytdl=no", "--pause", "--cache=yes",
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
        where = self.ask("get_property", "time-pos")
        if where is None:
            return  # still loading: the next report will find it
        drift = where["data"] - seconds  # > 0: the sound is ahead of the picture
        if not self.playing or abs(drift) > 1.0:
            if now - self.moved > 1.5:
                self.ask("set_property", "time-pos", seconds)  # a jump is heard: only to start, or for a big gap
                self.moved = now
                self.drift = 0.0
        else:
            # reports land on picture frames (+-80 ms of noise) and both clocks are quartz: smooth it, and leave it alone unless it is really off
            self.drift += (drift - self.drift) * 0.2
            speed = 1.0 if abs(self.drift) < 0.1 else 0.98 if self.drift > 0.25 else 1.02 if self.drift < -0.25 else self.speed
            if speed != self.speed:
                self.speed = speed
                self.ask("set_property", "speed", speed)
        if not self.playing:
            self.ask("set_property", "pause", False)
            self.playing = True
        self.heard = now

    def pause(self):
        if self.mpv and self.playing:
            self.ask("set_property", "pause", True)
            self.playing = False

    def tick(self):
        """No report for a while: the picture is waiting, so the sound waits too."""
        if self.fetch and self.fetch.poll() and not self.told:
            print("\r\npicoos: no sound (the download of it failed)", end="\r\n")
            self.told = True
        if self.playing and time.monotonic() - self.heard > 1.5:
            self.ask("set_property", "pause", True)
            self.playing = False

    playing = told = False
    speed = 1.0
    drift = 0.0
    heard = moved = 0.0

    def stop(self):
        if self.sock:
            self.sock.close()
        if self.mpv:
            for program in filter(None, (self.mpv, self.fetch)):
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
    SND = re.compile(rb"\x1b\]7777;snd;([^\x07]{1,300})\x07")  # the Pico plays this video by itself: this Mac only plays the sound
    FIND = re.compile(rb"\x1b\]7777;find;(\d);([^\x07]{1,300})\x07")
    TIME = re.compile(rb"\x1b\]7777;t;(\d{1,9})\x07")
    PAUSE = b"\x1b]7777;p\x07"
    MUSIC = re.compile(rb"\x1b\]7777;music;([^\x07]{0,300})\x07")
    LINK = re.compile(rb"https://(www\.|m\.)?(youtube\.com|youtu\.be)/[A-Za-z0-9_\-/?=&.%]+")

    def __init__(self):
        self.run, self.seen, self.sound = None, b"", Sound()
        self.music = None  # while it is on, the keys are its own and the Pico only shows

    def watch(self, data, port):
        self.seen += data
        if self.PAUSE in self.seen:
            self.sound.pause()
            self.seen = self.seen.split(self.PAUSE)[-1]
        if times := list(self.TIME.finditer(self.seen)):
            self.sound.at(int(times[-1][1]) / 1000)
            self.seen = self.seen[times[-1].end():]
        if found := self.MUSIC.search(self.seen):
            self.seen = b""
            self.stop()

            def show(data):
                write_all(port, data)
                if not data.startswith(b"\x01"):  # pixels are for the Pico only
                    write_all(1, data)

            def leave():
                write_all(port, b"\x04")
                write_all(1, b"\x1b[?25h\x1b[H\x1b[2J")
                self.music = None

            self.music = music.Music(self.sound, show, leave)
            self.music.start(found[1].decode(errors="replace"))
        while found := self.FIND.search(self.seen):
            self.seen = self.seen[found.end():]
            write_all(port, self.search(found[2].decode(errors="replace"), int(found[1])))
        while found := self.SND.search(self.seen):
            self.seen = self.seen[found.end():]
            self.stop()
            if self.LINK.fullmatch(found[1]):
                self.launch("139/140", found[1].decode(), audio=True)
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
                 "%(duration)s\t%(title).48s\t%(id)s", "--", "ytsearch%d:%s" % (8 * page + 8, words)],
                stdin=subprocess.DEVNULL, capture_output=True, timeout=25).stdout.decode(errors="replace").encode("ascii", "ignore").decode()  # the screen has no emoji
        except (OSError, subprocess.TimeoutExpired):
            out = ""
        lines = []
        for line in out.splitlines()[8 * page:]:
            parts = line.split("\t")
            if len(parts) < 3 or not re.fullmatch(r"[A-Za-z0-9_\-]{11}", parts[-1]):
                continue
            try:
                t = int(float(parts[0]))
                length = "%d:%02d:%02d" % (t // 3600, t // 60 % 60, t % 60) if t >= 3600 else "%d:%02d" % (t // 60, t % 60)
            except ValueError:
                continue  # no length: a live stream, which the player cannot play yet
            title = " ".join(parts[1:-1]).strip()[:40]
            lines.append("%8s %s\thttps://www.youtube.com/watch?v=%s\n" % (length, title, parts[-1]))
        return ("".join(lines) + "\n").encode()

    def check(self, port):
        """Send the address to the Pico once yt-dlp has it."""
        if self.music:
            return self.music.tick()
        self.sound.tick()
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
        if self.music:
            self.music.close()
            self.music = None
        if self.sound.heard:
            self.sound.stop()

    def stop(self):
        if self.music:
            self.music.close()
            self.music = None
        self.sound.stop()
        if self.run and self.run.poll() is None:
            os.killpg(self.run.pid, signal.SIGINT)
            self.run.wait()
        self.run = None


def open_port(name):
    port = os.open(name, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(port, termios.TCSANOW)
    write_all(port, b"\x1b[99~")  # an unused key: makes picoos redraw its line
    return port


def update():
    for folder in (os.path.join(HERE, "../yt"), HERE):
        print("updating " + os.path.basename(os.path.realpath(folder)))
        subprocess.run(["git", "-C", folder, "pull", "--ff-only"], check=True)
    install()


def main():
    args = sys.argv[1:]
    if args == ["install"]:
        return install()
    if args == ["update"]:
        return update()
    if args and not args[0].startswith("/dev/"):
        print(__doc__)
        return
    offer_install()
    ports = args or find_ports()
    if len(ports) != 1:
        sys.exit("More than one board. Pick one: " + " or ".join("picoos " + p for p in ports))
    port = open_port(ports[0])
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
                ready = select.select([0, port], [], [], 0.2)[0]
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
                    if video.music:
                        video.music.key(data)
                    else:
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
