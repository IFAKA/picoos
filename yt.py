#!/usr/bin/env python3
"""The Mac half of the `yt` command of picoos (`picoos` starts it):
gets the video, sends pictures to the Pico over Wi-Fi, plays the sound here."""
import argparse, collections, os, pathlib, select, socket, struct, subprocess, sys, time

HERE = pathlib.Path(__file__).resolve().parent
WINDOW = 190 * 1024  # bytes unanswered; the Pico's ring holds 240 KB
MAX_FRAME = 32 * 1024


class Link:
    def __init__(self, ip):
        self.sock = socket.create_connection((ip, 5000), timeout=10)
        self.sock.setblocking(False)

    def send(self, data):
        data = memoryview(data)
        while data:
            if not select.select([], [self.sock], [], 15)[1]:
                sys.exit("The Pico stopped taking data.")
            data = data[self.sock.send(data):]

    def replies(self, wait):
        if not select.select([self.sock], [], [], wait)[0]:
            return b""
        got = self.sock.recv(256)
        if not got:
            sys.exit("The Pico closed the connection.")
        return got


def download(url):
    cache = HERE / "build" / "yt"
    cache.mkdir(parents=True, exist_ok=True)
    out = subprocess.run(["uvx", "yt-dlp[default]@latest", "--no-playlist", "-f", "bv*[height<=360]+ba/b[height<=360]/worst",
                          "--merge-output-format", "mp4", "-o", str(cache / "%(id)s.%(ext)s"),
                          "--no-simulate", "--print", "after_move:filepath", "--", url],
                         check=True, stdout=subprocess.PIPE, text=True).stdout.split("\n")
    return [line for line in out if line][-1]


def sound_player(audio):
    """sound.swift, built when needed: it can start a sound at an exact moment."""
    source, program = HERE / "sound.swift", HERE / "build" / "sound"
    if not program.exists() or program.stat().st_mtime < source.stat().st_mtime:
        program.parent.mkdir(exist_ok=True)
        subprocess.run(["swiftc", "-O", str(source), "-o", str(program)], check=True)
    player = subprocess.Popen([str(program), audio], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    player.stdout.readline()
    return player


def jpegs(stream):
    buf = b""
    while chunk := stream.read(65536):
        buf += chunk
        while (end := buf.find(b"\xff\xd9")) >= 0:
            yield buf[:end + 2]
            buf = buf[end + 2:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("url")
    ap.add_argument("--ip", required=True)
    ap.add_argument("--fps", type=int, default=20)
    a = ap.parse_args()
    cache = HERE / "build" / "yt"
    cache.mkdir(parents=True, exist_ok=True)
    video = a.url if os.path.isfile(a.url) else download(a.url)
    audio = str(cache / "sound.wav")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", video, "-vn", audio], check=True)
    link = Link(a.ip)
    ff = subprocess.Popen(["ffmpeg", "-v", "error", "-i", video, "-an", "-vf",
                           f"fps={a.fps},scale=160:120:force_original_aspect_ratio=decrease:force_divisible_by=2",
                           "-pix_fmt", "yuvj420p", "-q:v", "8", "-f", "mjpeg", "-"], stdout=subprocess.PIPE)
    sound = sound_player(audio) if audio else None
    pending, unanswered = collections.deque(), 0  # (size, seconds into the video)
    size = 0
    late = []  # seconds into the video of each picture too late
    zero, gaps = 0.0, []  # when the video's time 0 is due; picture minus sound, seconds

    def take(wait):
        nonlocal unanswered, zero
        got = link.replies(wait)
        for reply in got:
            if reply == ord("R"):  # the first picture comes in 1 s: the sound too
                zero = time.monotonic() + 1.0
                if sound:
                    sound.stdin.write("1.0\n")
                    sound.stdin.flush()
            if reply not in (6, 21) or not pending:
                continue
            length, at = pending.popleft()
            unanswered -= length
            if reply == 6:
                gaps.append(time.monotonic() - zero - at)
            else:
                late.append(at)
        return bool(got)

    try:
        for n, frame in enumerate(jpegs(ff.stdout)):
            if len(frame) > MAX_FRAME:
                continue
            take(0)
            while unanswered + len(frame) > WINDOW:
                if not take(15):
                    sys.exit("The Pico stopped answering.")
            link.send(struct.pack("<II", len(frame), n * 1000 // a.fps) + frame)
            pending.append((len(frame), n / a.fps))
            unanswered, size = unanswered + len(frame), size + len(frame)
        while pending:
            if not take(15):
                sys.exit("The Pico stopped answering.")
        took, shown = time.monotonic() - zero, len(gaps)
        gaps.sort()
        print(f"shown {shown} pictures in {took:.1f} s = {shown / took:.1f} per second, "
              f"too late {len(late)}, average {size / max(1, shown + len(late)) / 1024:.1f} KB")
        if gaps:
            print(f"picture after sound: usually {gaps[shown // 2] * 1000:.0f} ms, "
                  f"99 of 100 under {gaps[shown * 99 // 100] * 1000:.0f} ms")
        if sound:
            sound.wait()
    except KeyboardInterrupt:
        print(f"stopped: shown {len(gaps)}, too late {len(late)}")
    finally:
        if late:
            print("too late at second:", " ".join(f"{t:.1f}" for t in late))
        ff.kill()
        if sound:
            sound.kill()


if __name__ == "__main__":
    main()
