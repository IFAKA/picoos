#!/usr/bin/env python3
"""picoos: use the Pico from this Mac. Plug it in with a USB data cable, then:

  picoos           type on the Pico, here in this terminal (waits for the board; Ctrl-] quits)
  picoos install   put the OS on the board (replaces the program on it, e.g. a game)
  picoos help      this text

Once connected, type `help` to see what the Pico itself can do."""
import glob, os, select, shutil, subprocess, sys, termios, time, tty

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
    try:
        if saved:
            tty.setraw(0)
        write_all(port, b"\x1b[99~")  # an unused key: makes picoos redraw its line
        while True:
            ready = select.select([0, port], [], [])[0]
            if port in ready:
                data = os.read(port, 4096)
                if not data:
                    break
                write_all(1, data)
            if 0 in ready:
                data = os.read(0, 256)
                if not data or b"\x1d" in data:
                    break
                write_all(port, data)
    except OSError as e:
        print("\r\nlost the port: %s" % e, end="\r\n")
    finally:
        if saved:
            termios.tcsetattr(0, termios.TCSADRAIN, saved)
        print()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(1)
