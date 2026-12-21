#!/usr/bin/env python3
"""picoos: use the Pico from this Mac. Plug it in with a USB data cable, then:

  picoos           type on the Pico, here in this terminal (waits for the board; Ctrl-] quits)
  picoos install   put the OS on the board (replaces the program on it, e.g. a game)
  picoos help      this text

Once connected, type `help` to see what the Pico itself can do."""
import glob, os, re, select, shutil, signal, subprocess, sys, termios, time, tty

HERE = os.path.dirname(os.path.realpath(__file__))
PORTS = "/dev/cu.usbmodem*"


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
    subprocess.run(["picotool", "load", "-v", "-x", os.path.join(HERE, "build/pico/picoos.uf2")], check=True)
    print("Installed. Now run: picoos")


class Video:
    """`yt LINK` on the Pico asks, in an invisible sequence, for yt.py to run here."""
    ASK = re.compile(rb"\x1b\]7777;(?:play;([0-9.]{7,15});([^\x07]{1,300})|(stop))\x07")
    LINK = re.compile(rb"https://(www\.|m\.)?(youtube\.com|youtu\.be)/[A-Za-z0-9_\-/?=&.%]+")
    LOG = os.path.join(HERE, "build", "yt.log")

    def __init__(self):
        self.run, self.seen = None, b""

    def watch(self, data, port):
        self.seen += data
        while found := self.ASK.search(self.seen):
            self.seen = self.seen[found.end():]
            self.stop()
            if found[3]:
                continue
            if not self.LINK.fullmatch(found[2]):  # a file shown by `cat` must not run anything else
                print("picoos: not a YouTube link", end="\r\n")
                write_all(port, b"q")
                continue
            os.makedirs(os.path.dirname(self.LOG), exist_ok=True)
            with open(self.LOG, "wb") as log:
                self.run = subprocess.Popen(
                    [sys.executable, os.path.join(HERE, "yt.py"), "--ip", found[1].decode(), "--", found[2].decode()],
                    stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=True)
        self.seen = self.seen[-400:]

    def check(self, port):
        """If yt.py failed, say why and let the Pico stop waiting."""
        if self.run and self.run.poll() not in (None, 0):
            self.run = None
            lines = open(self.LOG, errors="replace").read().strip().splitlines()
            print("\r\npicoos: the video failed: %s\r\nAll of it: %s" % (lines[-1] if lines else "?", self.LOG), end="\r\n")
            write_all(port, b"q")

    def stop(self):
        if self.run and self.run.poll() is None:
            os.killpg(self.run.pid, signal.SIGINT)
            self.run.wait()
        self.run = None


def main():
    args = sys.argv[1:]
    if args == ["install"]:
        return install()
    if args and not args[0].startswith("/dev/"):
        print(__doc__)
        return
    ports = args or find_ports()
    if len(ports) != 1:
        sys.exit("More than one board. Pick one: " + " or ".join("picoos " + p for p in ports))
    port = os.open(ports[0], os.O_RDWR | os.O_NOCTTY)
    tty.setraw(port, termios.TCSANOW)
    saved = termios.tcgetattr(0) if os.isatty(0) else None
    print("Connected. Type help. Ctrl-] quits. Nothing answers? Run: picoos install")
    size = shutil.get_terminal_size()
    if size.columns < 53 or size.lines < 30:
        print("Make this window bigger: at least 53 wide and 30 tall.")
    video = Video()
    try:
        if saved:
            tty.setraw(0)
        write_all(port, b"\x1b[99~")  # an unused key: makes picoos redraw its line
        while True:
            ready = select.select([0, port], [], [], 0.5)[0]
            video.check(port)
            if port in ready:
                data = os.read(port, 4096)
                if not data:
                    break
                write_all(1, data)
                video.watch(data, port)
            if 0 in ready:
                data = os.read(0, 256)
                if not data or b"\x1d" in data:
                    break
                write_all(port, data)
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
