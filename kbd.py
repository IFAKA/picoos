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
    # the player first, as an .elf: its .uf2 would carry an extra block for the end of flash
    subprocess.run(["picotool", "load", "-v", os.path.join(HERE, "build/video/ytplay.elf")], check=True)
    subprocess.run(["picotool", "load", "-v", "-x", os.path.join(HERE, "build/pico/picoos.uf2")], check=True)
    print("Installed. Now run: picoos")


class Video:
    """`yt LINK` on the Pico asks, in an invisible sequence, where the video itself is.
    This Mac finds that address; the Pico downloads and plays it."""
    ASK = re.compile(rb"\x1b\]7777;get;([^\x07]{1,300})\x07")
    LINK = re.compile(rb"https://(www\.|m\.)?(youtube\.com|youtu\.be)/[A-Za-z0-9_\-/?=&.%]+")

    def __init__(self):
        self.run, self.seen = None, b""

    def watch(self, data, port):
        self.seen += data
        while found := self.ASK.search(self.seen):
            self.seen = self.seen[found.end():]
            self.stop()
            if not self.LINK.fullmatch(found[1]):  # a file shown by `cat` must not run anything else
                print("picoos: not a YouTube link", end="\r\n")
                write_all(port, b"q\n")
                continue
            # itag 160 is 144p H.264, what the player decodes; -4: the Pico uses the same kind of address
            self.run = subprocess.Popen(
                ["uvx", "yt-dlp[default]@latest", "--no-playlist", "-q", "--no-warnings", "-4", "-f", "160", "-g",
                 "--", found[1].decode()], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, start_new_session=True)
        self.seen = self.seen[-400:]

    def check(self, port):
        """Send the address to the Pico once yt-dlp has it."""
        if not self.run or self.run.poll() is None:
            return
        out, err = self.run.communicate()
        if self.run.returncode or not out.startswith(b"https://"):
            why = err.decode(errors="replace").strip().splitlines()
            print("\r\npicoos: no video: %s" % (why[-1] if why else "?"), end="\r\n")
            write_all(port, b"q\n")
        else:
            write_all(port, out.split(b"\n")[0] + b"\n")
        self.run = None

    def stop(self):
        if self.run and self.run.poll() is None:
            os.killpg(self.run.pid, signal.SIGINT)
            self.run.wait()
        self.run = None


def open_port(name):
    port = os.open(name, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(port, termios.TCSANOW)
    write_all(port, b"\x1b[99~")  # an unused key: makes picoos redraw its line
    return port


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
        while True:
            try:
                ready = select.select([0, port], [], [], 0.2)[0]
                video.check(port)
                if port in ready:
                    data = os.read(port, 4096)
                    if not data:
                        raise OSError("the port closed")
                    write_all(1, data)
                    video.watch(data, port)
                if 0 in ready:
                    data = os.read(0, 256)
                    if not data or b"\x1d" in data:
                        break
                    write_all(port, data)
            except OSError:  # the Pico restarts between the OS and the video player
                os.close(port)
                port = None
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
