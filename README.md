# picoos: a small computer on a Raspberry Pi Pico 2 W that plays YouTube

A text-only operating system for the **Raspberry Pi Pico 2 W** (RP2350, 520 KB RAM) with a 2.4" **ILI9341** 320x240 SPI
screen: shell, files, editor, Wi-Fi, an SSH client, and a **YouTube video player**. The Pico downloads the video over
Wi-Fi and decodes **H.264** itself, at the stock 150 MHz. No overclock.

```
yt "https://youtu.be/aqz-KE-bpKQ"
music daft punk
```

## What the video player does

- Plays the whole video while it downloads. Nothing is saved.
- 144p H.264, drawn at 288x162. B pictures that nothing else needs are skipped, so motion is less fluid than the
  original.
- A computer on the USB cable is still needed: it turns the YouTube link into the video's address with
  [yt-dlp](https://github.com/yt-dlp/yt-dlp). The Pico then fetches and decodes the video.
- The sound plays on the computer with [mpv](https://mpv.io), in step with the Pico's picture. The Pico has no sound.
- YouTube may refuse some videos (HTTP 403).
- Measured: 371 seconds of one video with 0 decoder errors.

## Find

`find WORDS` shows the 3 best files with the matching line. A word of 4 or more letters may have one typo. Names that start with `.` are not read. Plain words work too: `where did i write about the dentist`.

## Fit in 520 KB

| Trick | Why |
|---|---|
| 24 KB ring buffer, only read bytes are acknowledged | the whole video never has to fit in memory |
| One core decodes, the other does Wi-Fi and the screen (DMA) | neither waits for the other |
| Decoder tables cut down, picture memory reserved before Wi-Fi starts | free memory is in pieces after TLS |
| The player is a second program in flash | it needs almost all the RAM, so picoos restarts into it |

## Hardware

- Raspberry Pi Pico 2 W and a USB data cable
- 2.4" ILI9341 320x240 SPI screen: SCK GP18, MOSI GP19, CS GP17, DC GP20, RST GP21, backlight GP22, plus power and ground
- 2.4 GHz Wi-Fi

## Build and install

Tested on macOS only. You need the [Pico SDK](https://github.com/raspberrypi/pico-sdk) 2.2.0, the Arm GNU toolchain,
CMake, Ninja, mpv (for sound), [picotool](https://github.com/raspberrypi/picotool), Python 3, [uv](https://github.com/astral-sh/uv) and
mbedTLS 3.6.

```bash
git clone https://github.com/IFAKA/picoos && cd picoos
make pico PICO_SDK_PATH=~/pico-sdk PICO_TC=/path/to/toolchain/bin PICO_MBEDTLS_PATH=/path/to/mbedtls
```

`./kbd.py install` puts it on the board (it builds with the Makefile's paths, so export the three variables first).
Then run `./kbd.py`, type `wifi NAME`, and `yt "LINK"`. `q` stops a video, `help` lists the commands.

Try the OS without a board: `make run`. Tests: `make check`.

## Code

| Folder | Content |
|---|---|
| `src/` | the OS: shell, editor, files, console, network, SSH |
| [pico-player](https://github.com/IFAKA/pico-player) (`../player`) | the player: HTTPS stream, MP4 reader, H.264 decoder, screen. `make pico` builds it from there |
| `kbd.py` | the computer side: keyboard over USB, video address |

## License

MIT for this project's own code.

Not affiliated with or endorsed by YouTube or Google. Follow YouTube's terms where you live.

## Support

If this project helps you, you can support it on Ko-fi: https://ko-fi.com/zfaka
