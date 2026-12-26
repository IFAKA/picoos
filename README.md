# picoos: a small computer on a Raspberry Pi Pico 2 W that plays YouTube

A text-only operating system for the **Raspberry Pi Pico 2 W** (RP2350, 520 KB RAM) with a 2.4" **ILI9341** 320x240 SPI
screen: shell, files, editor, Wi-Fi, an SSH client, and `play`: **YouTube videos, songs and Pinterest pictures**. The Pico downloads the video over
Wi-Fi and decodes **H.264** itself, at the stock 150 MHz. No overclock.

Hobby project, not connected to or approved by YouTube or Google. Playing videos this way may break YouTube's
Terms of Service; use it at your own risk.

```
yt "https://youtu.be/aqz-KE-bpKQ"
music daft punk
```

## What `play` does

- Plays the whole video while it downloads. Nothing is saved.
- 144p H.264. Test videos on the board ran at about 24 and 30 pictures per second.
- The Pico finds the video's address itself. A computer on the USB cable is still needed for the keyboard and the
  video sound: it fetches the sound with [yt-dlp](https://github.com/yt-dlp/yt-dlp) and plays it with [mpv](https://mpv.io),
  in step with the Pico's picture. It plays while `picoos` is open;
  `picoos sound` makes it play with no terminal open too (`picoos sound off` ends that).
- `music` plays songs on Bluetooth headphones (`bt sound` pairs them). Video sound on headphones does not work.
- YouTube may refuse some videos (HTTP 403).
- Measured: 371 seconds of one video with 0 decoder errors.

## Find

`find WORDS` shows the 3 best files with the matching line. A word of 4 or more letters may have one typo. Names that start with `.` are not read. Plain words work too: `where did i write about the dentist`.

## Fit in 520 KB

| Trick | Why |
|---|---|
| 8 KB ring buffer, only read bytes are acknowledged | the whole video never has to fit in memory |
| One core decodes, the other does Wi-Fi and the screen (DMA) | neither waits for the other |
| Decoder tables cut down | every KB goes to the pictures |
| Songs and videos share one block of RAM; `play` borrows what the shell leaves idle | they never run at the same time |

## Hardware

- Raspberry Pi Pico 2 W and a USB data cable
- 2.4" ILI9341 320x240 SPI screen: SCK GP18, MOSI GP19, CS GP17, DC GP20, RST GP21, backlight GP22, plus power and ground
- 2.4 GHz Wi-Fi

## Install without building

1. Download `picoos.uf2` from the [latest release](https://github.com/IFAKA/picoos/releases/latest).
2. Hold BOOTSEL, plug in the Pico, and drag the file onto the `RP2350` drive.
3. On the computer (macOS): install [uv](https://github.com/astral-sh/uv) and [mpv](https://mpv.io), then

```bash
git clone https://github.com/IFAKA/picoos
cd picoos
./kbd.py
```

Type `wifi NAME`, then `yt cats`. The keyboard and the sound are the computer's, over the USB cable.

## Build and install

Tested on macOS only. You need the [Pico SDK](https://github.com/raspberrypi/pico-sdk) 2.2.0, the Arm GNU toolchain,
CMake, Ninja, mpv (for sound), [picotool](https://github.com/raspberrypi/picotool), Python 3, [uv](https://github.com/astral-sh/uv) and
the release file `mbedtls-4.1.2.tar.bz2` of [Mbed TLS](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-4.1.2),
unpacked (a git clone lacks files that the release has).

```bash
git clone https://github.com/IFAKA/picoos
git clone https://github.com/IFAKA/pico-player player   # `play`, next to picoos
git clone https://github.com/IFAKA/pico-nl nl           # typed sentences, next to picoos
cd picoos
make pico PICO_SDK_PATH=~/pico-sdk PICO_TC=/path/to/toolchain/bin PICO_MBEDTLS_PATH=/path/to/mbedtls
```

`./kbd.py install` puts it on the board (it builds with the Makefile's paths, so export the three variables first).
Then run `./kbd.py`, type `wifi NAME`, and `yt "LINK"`. `q` stops a video, `help` lists the commands.

Try the OS without a board: `make run`. Tests: `make check`.

## Code

| Folder | Content |
|---|---|
| `src/` | the OS: shell, editor, files, console, network, SSH |
| [pico-player](https://github.com/IFAKA/pico-player) (`../player`) | `play`: HTTPS stream, MP4 reader, H.264 decoder, screen. `make pico` builds it from there |
| `kbd.py` | the computer side: keyboard over USB, video sound |

## License

MIT for this project's own code.

Not affiliated with or endorsed by YouTube or Google. Follow YouTube's terms where you live.

## Support

If this project helps you, you can support it on Ko-fi: https://ko-fi.com/zfaka
