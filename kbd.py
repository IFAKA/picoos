#!/usr/bin/env python3
"""Mac terminal <-> picoos over USB serial. Usage: ./kbd.py [PORT]. Ctrl-] quits."""
import glob, os, select, sys, termios, tty


def write_all(fd, data):
    while data:
        data = data[os.write(fd, data):]


def main():
    ports = sys.argv[1:] or sorted(glob.glob("/dev/cu.usbmodem*"))
    if len(ports) != 1:
        sys.exit("no /dev/cu.usbmodem* port" if not ports else "pick one: ./kbd.py " + " | ".join(ports))
    port = os.open(ports[0], os.O_RDWR | os.O_NOCTTY)
    tty.setraw(port, termios.TCSANOW)
    saved = termios.tcgetattr(0) if os.isatty(0) else None
    print("connected to %s, Ctrl-] quits (make this window at least 53x30)" % ports[0])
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
    main()
