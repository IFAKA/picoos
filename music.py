"""`music WORDS` on the Pico: songs from YouTube Music, without an account. This computer does the work and plays
the sound; the Pico only shows what is sent to it (text, and the cover as pixels)."""
import json, os, re, shutil, signal, subprocess, tempfile, time, unicodedata, urllib.request

ART = 120  # the cover's side in pixels, the same number as in plat_pico.c
YTDLP = ["uvx", "yt-dlp[default]@latest", "-q", "--no-warnings", "-4"]


def plain(text, width):
    """The screen has ASCII only."""
    text = unicodedata.normalize("NFKD", text).encode("ascii", "ignore").decode()
    return "".join(c for c in text if c.isprintable()).strip()[:width]


def clock(seconds):
    return "%d:%02d" % (seconds // 60, seconds % 60)


def walk(node, key):
    """Every value of `key`, anywhere in the answer, in order."""
    if isinstance(node, dict):
        if key in node:
            yield node[key]
        node = list(node.values())
    if isinstance(node, list):
        for child in node:
            yield from walk(child, key)


def search(words):
    """Up to 8 songs: (id, title, "artist - album - length")."""
    body = {"context": {"client": {"clientName": "WEB_REMIX", "clientVersion": "1.20240101.01.00", "hl": "en"}},
            "query": words, "params": "EgWKAQIIAWoKEAkQBRAKEAMQBA=="}  # params: songs only
    request = urllib.request.Request("https://music.youtube.com/youtubei/v1/search?prettyPrint=false",
                                     json.dumps(body).encode(), {"Content-Type": "application/json", "User-Agent": "Mozilla/5.0"})
    with urllib.request.urlopen(request, timeout=10) as answer:
        data = json.load(answer)
    songs = []
    for row in walk(data, "musicResponsiveListItemRenderer"):
        ident = next(walk(row.get("playlistItemData"), "videoId"), None)
        columns = ["".join(r["text"] for r in next(walk(c, "runs"), [])) for c in row.get("flexColumns", [])]
        if ident and len(columns) > 1:
            songs.append((ident, columns[0], columns[1].replace("\u2022", "-")))
    return songs[:8]


def cover(ident):
    """The cover as ART x ART pixels, RGB565 high byte first; black if it cannot be had."""
    try:
        with urllib.request.urlopen("https://i.ytimg.com/vi/%s/mqdefault.jpg" % ident, timeout=5) as answer:
            jpeg = answer.read()
        px = subprocess.run(["ffmpeg", "-v", "error", "-i", "-", "-vf", "crop=ih:ih,scale=%d:%d" % (ART, ART),
                             "-f", "rawvideo", "-pix_fmt", "rgb565be", "-"], input=jpeg, capture_output=True, timeout=10).stdout
    except (OSError, subprocess.TimeoutExpired):
        px = b""
    return px if len(px) == ART * ART * 2 else bytes(ART * ART * 2)


class Job:
    """yt-dlp running beside the keys."""

    def __init__(self, *args):
        self.out = tempfile.TemporaryFile()
        self.run = subprocess.Popen(YTDLP + list(args), stdin=subprocess.DEVNULL, stdout=self.out,
                                    stderr=subprocess.DEVNULL, start_new_session=True)

    def result(self):
        """None while running, then what it printed (b"" if it failed)."""
        if self.run.poll() is None:
            return None
        self.out.seek(0)
        return self.out.read() if not self.run.returncode else b""

    def stop(self):
        if self.run.poll() is None:
            os.killpg(self.run.pid, signal.SIGKILL)
            self.run.wait()


class Music:
    def __init__(self, sound, show, leave):
        """`sound` is kbd.py's mpv; `show(bytes)` draws on the Pico; `leave()` gives it back to the shell."""
        self.sound, self.show, self.leave = sound, show, leave
        self.songs, self.queue, self.song = [], [], None
        self.typed = self.job = self.radio = self.ahead = None
        self.paused = self.art = False
        self.drawn, self.failed = -1, 0

    def start(self, words):
        self.typed = None
        if words:
            self.find(words)
        else:
            self.ask()

    def page(self, lines, art=None):
        """Clear the text, then draw the cover over its top, or paint the old one black."""
        if art is None and self.art:
            art = bytes(ART * ART * 2)
            self.art = False
        elif art:
            self.art = True
        self.show(b"\x1b[?25l\x1b[H\x1b[2J")
        if art:
            self.show(b"\x01" + art)
        self.show("\r\n".join(lines).encode())

    def ask(self):
        self.typed = ""
        self.page(["", " search YouTube Music: "])

    def find(self, words):
        self.typed = None
        self.page(["", " searching..."])
        try:
            self.songs = search(words)
        except (OSError, ValueError, KeyError):
            self.songs = []
        self.list()

    def list(self):
        self.drawn = -1
        lines = [""]
        for number, (_, title, by) in enumerate(self.songs, 1):
            lines += [" %d %s" % (number, plain(title, 50)), "   %s" % plain(by, 49)]
        if not self.songs:
            lines.append(" nothing found")
        lines += ["", " 1-8 play   / new search   q quit" + ("   b player" if self.song else "")]
        self.viewing = False
        self.page(lines)

    def play(self, song):
        self.halt()
        self.song, self.paused, self.viewing = song, False, True
        self.drawn, self.started = -1, False
        self.pixels = cover(song[0])
        self.draw("loading...")
        if self.ahead and self.ahead[0] == song[0]:
            self.job, self.ahead = self.ahead[1], None
        else:
            self.job = self.address(song[0])

    @staticmethod
    def address(ident):
        return Job("-f", "140/139", "-j", "--", "https://music.youtube.com/watch?v=" + ident)

    def prepare(self):
        """Ask for the next song's address now, so that it starts at once."""
        if self.queue and (not self.ahead or self.ahead[0] != self.queue[0][0]):
            self.drop_ahead()
            self.ahead = (self.queue[0][0], self.address(self.queue[0][0]))

    def drop_ahead(self):
        if self.ahead:
            self.ahead[1].stop()
            self.ahead = None

    def draw(self, state):
        lines = [""] * 16
        lines += [" " + plain(self.song[1], 51), " " + plain(self.song[2], 51), "", " " + state, ""]
        if self.queue:
            lines.append(" next: " + plain(self.queue[0][1], 45))
        lines += ["", " space pause   n next   b list   / search   q quit"]
        self.page(lines, self.pixels)

    def more(self):
        """YouTube Music's own radio for this song: what plays after it."""
        if not self.radio:
            self.radio = Job("--flat-playlist", "-I", "2:25", "-J", "--",
                             "https://music.youtube.com/watch?v=%s&list=RDAMVM%s" % (self.song[0], self.song[0]))

    def next(self):
        if self.queue:
            self.play(self.queue.pop(0))
            if len(self.queue) < 2:
                self.more()
        else:
            self.draw("finding the next song...")
            self.halt()
            self.waiting = True
            self.more()

    def halt(self):
        self.waiting = False
        if self.job:
            self.job.stop()
            self.job = None
        self.sound.stop()

    def key(self, data):
        for c in data.decode("ascii", "ignore"):
            if self.typed is not None:
                if c == "\r":
                    if self.typed.strip():
                        self.find(self.typed.strip())
                elif c == "\x1b":
                    self.typed = None
                    self.list()
                elif c in "\x7f\b":
                    if self.typed:
                        self.typed = self.typed[:-1]
                        self.show(("\r search YouTube Music: %s\x1b[K" % self.typed).encode())
                elif c.isprintable() and len(self.typed) < 29:
                    self.typed += c
                    self.show(c.encode())
            elif c == "q":
                return self.quit()
            elif c == "/":
                self.ask()
            elif c in "12345678" and not self.viewing and int(c) <= len(self.songs):
                self.queue = []
                if self.radio:
                    self.radio.stop()
                    self.radio = None
                self.play(self.songs[int(c) - 1])
                self.more()
            elif c == "b" and self.song:
                if self.viewing:
                    self.list()
                else:
                    self.viewing, self.drawn = True, -1
                    self.draw("paused" if self.paused else "playing")
            elif c == " " and self.song and not self.job:
                self.paused = not self.paused
                self.sound.ask("set_property", "pause", self.paused)
                self.drawn = -1
            elif c == "n" and self.song:
                self.next()

    def tick(self):
        if self.radio and (out := self.radio.result()) is not None:
            self.radio = None
            try:
                entries = json.loads(out)["entries"]
            except (ValueError, KeyError):
                entries = []
            self.queue += [(e["id"], e.get("title") or "?", e.get("channel") or e.get("uploader") or "") for e in entries]
            if self.waiting:
                self.waiting = False
                if self.queue:
                    self.next()
                else:
                    self.list()
        if self.job and (out := self.job.result()) is not None:
            self.job = None
            if out.startswith(b"{"):
                self.sound.stream(out.splitlines()[0])
                self.started, self.drawn = False, -1
            else:
                self.skip()
        if not self.sound.mpv or self.job:
            return
        if self.sound.mpv.poll() is not None:  # the song ended, or it never played
            heard = self.started
            self.sound.stop()
            if heard:
                self.failed = 0
                self.next()
            else:
                self.skip()
            return
        where = self.sound.ask("get_property", "time-pos")
        if where is None:
            return
        if not self.started:
            self.sound.ask("set_property", "pause", self.paused)
            self.started = True
        self.prepare()
        second = max(int(where["data"]), 0)
        if self.viewing and self.typed is None and second != self.drawn:
            self.drawn = second
            self.show(("\x1b[20;1H %s %s\x1b[K" % ("paused " if self.paused else "playing", clock(second))).encode())

    def skip(self):
        """This song cannot be played. Not forever: three in a row is the network or yt-dlp."""
        self.failed += 1
        if self.failed < 3 and self.queue:
            self.next()
        else:
            self.failed = 0
            self.draw("cannot play it (n tries the next)")

    def quit(self):
        self.close()
        self.leave()

    def close(self):
        self.halt()
        if self.radio:
            self.radio.stop()
            self.radio = None
        self.drop_ahead()
        self.song = None

    viewing = waiting = started = False
