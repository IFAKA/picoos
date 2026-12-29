# picoos
Small text-only computer OS for the Raspberry Pi Pico 2 W (RP2350, 520 KB RAM, no MMU): shell, files,
editor. No window manager. Runs in a macOS terminal and on the Pico 2 W with a 2.4" ILI9341 SPI screen.

On screen `help` is one page (`help_short` in `shell.c`); `help NAME` and `help all` (also pipes and `ask`) read `shell_help`. Keep lines
under 54 characters.

Run: `make run` (files live in `./disk`, or `./picoos-mac --root DIR`). Check: `make check` (< 20 s).
Put it on the board: `picoos install` (builds, restarts the Pico and loads it). Give the owner that command, never a
`cp` of the `.uf2`. `make pico` only builds. From the Mac: `picoos` (`~/.local/bin/picoos` -> `kbd.py`; `picoos help`).
Wiring: GP18 SCK, GP19 MOSI, GP17 CS, GP20 DC, GP21 RST, GP22 backlight.
Wi-Fi (2.4 GHz only): `wifi NAME`, `wifi`, `wifi off`, `ping HOST`; logic in `net.c`.
Joining: `pico/wifi_fast.h` tries the last router, channel and address
(flash 0x30F000) first; picoos writes them.
Corner of the Pico's screen (`corner()` in `net.c`, looked at while waiting for a key): `wifi`/`bt` connected, `..` on its way, `!`
failed; it hides 3 s after all is connected.
Bluetooth keyboard (Classic, one remembered, US layout): `bt` pairs or reconnects, `bt pair` another one, `bt off` forgets.
`src/bt_pico.c` (BTstack; pairing is refused unless `bt` asked for it) and `src/hidkeys.c` (reports -> terminal bytes, tested
on the Mac by `tests/hidkeys.c`). The pairing is at 0x30C000 (8 KB). It works in picoos and in the apps inside it. The
No other keyboard is needed: with none saved and nothing typed, picoos runs `bt pair` by itself at the start until one connects (a key over USB stops it
and stays for the prompt). Holding the board's white button (BOOTSEL) 3 s, at the prompt or while `bt` waits, pairs a new one (the old one stays saved until
then); a saved one that has not come 20 s after the start gets a line saying so. The button is read with the flash let go, from RAM (`plat_button()`). The
Wi-Fi firmware must be the `wb` one (with Bluetooth); its size stands in `pico/wifi_fw.h`.
SSH: `ssh NAME@HOST [PORT]` (`~.` on a new line ends it), `ssh key` prints the Pico's public key. Own small client in
`ssh.c` (curve25519, ECDSA P-256 host keys, aes128-ctr, hmac-sha2-256; primitives of Mbed TLS 4.1, settings in `ssh_mbedtls.h`, its files in `pico/mbedtls.txt`). Known
servers: `/.ssh_hosts`; private key, not encrypted: `/.ssh_key`.
Over SSH the Pico's screen is the terminal: TERM `vt220` (in every Linux terminfo base, no colours, so highlights come as inverse; it has
no alternate screen, `?1049` still works for programs that send it). `console.c` does its sequences and the usual xterm ones; `?` answers (`6n`, `c`) go
back to the server only during ssh (`plat_screen_reply`). `picoos-sim --term` runs the console alone (tests `test_term_*` in `tests/sim.py`, with a fuzz one).
Sound over Bluetooth: `bt sound` (`off`) pairs headphones or a speaker (nearest audio device; saved in BTstack's flash bank, tag `PSND`; the keyboard's key
and theirs never replace each other). `play` plays songs and videos' sound on them: `src/sound.h` is its door, `src/sound.c` (no BTstack; SBC ring, volume, pacing;
tests `tests/sound.py`, decoded with ffmpeg) and `src/sound_pico.c` (A2DP source; needs `pico_btstack_sbc_encoder`). `-`/`=` set the headphones' own volume (AVRCP; SBC is made quieter only if they refuse). No play or volume keys from
the headphones. A video's sound goes to them as the AAC it is (A2DP, `sound_aac()`; no decoding), by itself; songs, and headphones without AAC,
get SBC (`bt aac off` turns it off until the next start). While a video plays the processor runs at 200 MHz (rated 150) and the video's download
takes 16 KB of the decoder's idle memory (`film.h`). Itag 139's 22 kHz core sent as it is played at double speed on the earbuds: do not retry.
`may_connect()` (`bt_pico.c`): only a saved device, or the one being paired, gets a connection. Debug lines on USB start with `sound:`.
Speech: `say TEXT` speaks Spanish (`say.c`; `tts.c` + `voice.h` are copied from github.com/IFAKA/tiny-spanish-tts, 16 kHz, integers only; do not
change their sound). The whole rest of the line is the text (no quotes, pipes or `>`). It plays on the `bt sound` headphones, else the Mac on the
cable plays it (`ESC ]7777;say;BASE64 BEL` parts, then `said`; `kbd.py`, also `listen`). Its buffers are in the lent RAM. Test: `test_say` in `tests/sim.py`.
Letters: the font also has ñ Ñ á é í ó ú ü ¿ ¡, box lines, █ ░ · … and arrows (`src/glyphs.h`: codes 1-29 in a cell, pictures in
`font5x7.h`). Text is UTF-8 everywhere; the console turns it into cells (`text()` in `console.c`: wide characters take 2 cells, marks 0,
other lines become the plain ones, the rest `term_ascii()`). Alt+n a e i o u y / 1 (Shift+n: Ñ) types them in the prompt, the editor, `play`'s search box and the browser's address and find lines (`keys.c`, `KEY_LETTER`); inside `ssh` Alt stays Alt.
One character = one column in the prompt, editor, pager and `mail`
(`term_next`, `term_back`, `term_columns` in `term.c`).

Video, songs, pictures: one app, `play` (repo pico-player, `../player`: `play.c`, `video.h`, `music.h`, `pins.h`), inside picoos, in flash at 0x310000 (608 KB,
`src/layout.h`); `make play`, built by `make pico`. `yt`, `music` and `pins` are short ways into it. Nothing restarts or reconnects. Its RAM starts at 0x2002D800
(`PLAY_RAM`); it borrows the RAM of nl, run, find, ssh (`lend`) and core 1 (`core1_start`; flash writes hold it, `get_flash_safety_helper()`). Songs and videos
never play together, so they share one block of it (`mem` in `play.c`).
Video: `play` or `yt` asks what to search (or with WORDS; a number picks one, n and p turn pages, / a new search), `play "LINK"` plays a link (as a phone shares
them: `ytlink.h`); Esc while loading gives the words back; q stops, b goes back to the list, space pauses, left/right jump 10 s, up/down 60 s. Typed through
`picoos`. The Pico itself downloads and plays it (144p H.264, whole video; sound on the headphones `bt sound` saved, else on the Mac with mpv, held to the time `play` reports twice a second) as it
arrives: nothing is saved, core 0 fetches into an 8 KB ring, core 1 decodes; a Mac on the cable adds only the sound.
Sound with no terminal: `picoos sound` (`off`) = a launchd agent running `kbd.py listen`; it leaves the port to a `picoos` in a terminal (`~/.cache/picoos/lock`) and restarts itself when `kbd.py` changes.

Music: `music [WORDS]` = YouTube Music songs, no account: the same 3x3 picture grid as `yt` (covers; moving redraws only the two cells). Its query is marked with
a leading \x02 (kinds and albums: `ytsearch.h`). With headphones saved (`bt sound`) the song plays on them, its cover over the title and artist; else it plays as a
video does, its sound on the Mac, with no queue, album, artist or radio.
In the grid: `s a r t` songs/albums/artists/playlists, a number opens, `n`/`p` page, `b` back, `q` out, `o`/`i` = the `>` song's album/artist, `e`/`w` = queue it /
play it next (a new `music` empties the queue). `hjkl` (or arrows) move, Enter opens or plays. While a song plays: `n` next, `p` previous, `r` repeat, `s`
shuffle, `-`/`=` volume, `a`/`i` album/artist, `b` back to the list (the sound stops). When an album or playlist ends, its radio plays on, then the last song's
(`radio()` in `music.h`).
Pictures: `pins [WORDS]` = Pinterest, no account (`pins.h`): a 3x2 grid (hjkl, f open, a/; page, / new search, q out), then one picture (hjkl pan, f/d zoom, a/;
previous/next, b back). Pinterest sends progressive JPEG: `pjpeg.h` notes where each row starts, then decodes only the rows on screen, off the screen, and shows
the view at once. A picture's file may be 136 KB at most. `pins` marks its words with \x03.

Plain language: any line that is not a command (`copy todo.txt to work and delete the old one`) becomes command lines, offline; each is shown as `> LINE` and run. Several orders in one
sentence, pipes and files (`save the list of files to list.txt`), "it" (the last file, folder, song), typing slips, a question for a missing detail; y/n before a delete, a move, or when unsure.
`src/words.c` (only text in, lines out: `words_plan()`) splits the sentence, picks the action and finds the details; `../nl` (`NL=PATH` to override) is the table that knows the
actions (`data/ACTIONS.md`, sentences in `data/train_*.txt`, `make model` there). `settle()` holds what words alone decide. `shell.c` ("plain language") runs the lines; `is_sentence()` tells a command from
a sentence that starts with a command's name (`play WORDS` is always a sentence). `ask` is not reachable by a sentence. Examples: `tests/sentences.txt`, run by `tests/words.c`: add a sentence there first. Blind exams and scores: `../nl/README.md`.
Voice (`talk`: earbud microphone, words from Groq) was taken out because the owner wants no API for now; it is whole on the branch `keep/talk-groq`.

Scroll back (Pico screen only; `console.c`, `term_key_or`): Shift+Up/Down (or PageUp/PageDown) half a screen, over the last 120 lines that left the top (6 KB); the corner says
`back N`; any other key or new text returns. At every place that waits for a key in the normal screen (prompt, `ask>`, a y/n question, `more`); not while a command runs, in
full-screen apps or in ssh; `clear` forgets the lines.

Tab at the prompt (`complete()` in `shell.c`): a command for the first word (also after `|`), else a file or directory, escaped or quoted as needed; when several share nothing
more, they are listed. While `web`, `get`, `mail`, `tg` or a search loads, q or Esc stops it (`term_stop_key`; `ask` takes Esc, a mail being sent only ^C).

Hints (`hints.c`, Pico screen only): Ctrl-O at the prompt puts a letter on each file, directory (under the current one), URL, IP and `name@host` on screen; small letter types it, Shift opens/pings/cds (`name@host` is only typed).

Look, wording and keys: `DESIGN.md` (colours `src/ui.h`, the bottom bar `term_bar`); a new screen follows it.

Keys, the same in every full-screen app (picoos, browser, `play`; the editor only types): `hjkl` or arrows move, `n`/`p` next/previous, `b` back, `/` search,
`f`/`d` zoom a picture or map, `q` quit, Esc cancels or leaves. In a page: `space` a page, `g` top (`gg` in the browser), `G` end, `o` address.

Pipes (`pipe.c`): the output of any command that does not need the whole screen goes to `> FILE`, `>> FILE` or `| grep [-v] WORD`, `head [N]`, `wc`,
`more`, `ask WORDS`; the filters also take a FILE (`grep WORD FILE`). A command that fails keeps the old file. One pipe at a time, no buffer of its own:
text is passed on as it is printed (`term_pipe`). `web` in a pipe prints the page and its links as plain text.
One HTTP client (`http.c`) for `web`, `get ADDRESS [FILE]` (keeps every byte; a cut download keeps the old file), `date sync` and `ask`.

Claude: `ask WORDS`, then more questions at `ask> ` (empty line or Esc leaves); `cat FILE | ask WORDS`. `ask.c` calls the Claude API directly; the shell is its
only tool. Commands that only read run at once; web pages, and all that write, delete, connect or touch a dot file, ask y/n first (`shell_check()`); screen
commands are refused. `ask key` saves the API key in `/.ask_key` (plain bytes, not encrypted). The talk is JSON in the lent RAM, 48 KB up, above the text `web`, so Claude can
read a page and keep its talk; it is gone when `ask` ends. Certificates are checked (`roots.c`: the first 3 are for `ask`, all 6 for `mail`). `-DASK_TEST` (only the asan build) lets
`/.ask_url` name a pretend server for the tests.

Mail (`mail.c`, IMAP and SMTP over TLS from the Pico): `mail` lists the newest 15, `mail N` opens one as plain text (no files, cut at 24 KB; it
counts as read then), `mail reply N`, `mail new [ADDRESS]`, `mail login` once. `mail`, `mail N` and `mail thread N` work in pipes (`mail 3 | ask summarize`).
`mail thread N` shows the whole talk of message N, oldest first, with your own answers: inbox and Sent, the newest 24 of each, read from the newest on, so
what does not fit in 24 KB is the oldest (it says so). Gmail finds it by its thread number, other servers by the id of the first message. The copy of older
text under an answer is hidden (`copy_starts()`: `>` lines at the end, Outlook's block, "On ... wrote:" in HTML); `mail N` still shows all of a message. A message is written in
`/mail.txt` (To, Cc, Subject lines, an empty line, the text); after the editor, or with `mail send`, it is shown whole and goes only after `y`; with 10 quoted lines or more, the Subject and the other lines stand once more by the question.
`ask` can read mail (it asks y/n each time, and web pages ask again after it) but `shell_check()` refuses every form that sends or signs in, so it can only
write `/mail.txt`. Account: `/.mail`, 4 lines (address, password, IMAP server, SMTP server), plain bytes, not encrypted; certificates are checked before the
password goes out. Its data sits in the lent RAM above the text `web` (`LENT_MAIL`, 40 KB up) and below the talk of `ask` (`LENT_ASK`, 48 KB up).
Sign-in (checked December 2026): Gmail, iCloud, Yahoo and Fastmail take an app password (made on their site; Gmail needs 2-Step Verification), not the
normal one. Outlook.com, Hotmail and Live take only OAuth, a web sign-in, so they cannot work: `mail login` says so. Other providers: type the servers;
the certificate must end in one of the roots in `roots.c`. SMTP port 587, or `+` after another port, = STARTTLS. Only in the asan build the certificate of 127.0.0.1 is not checked, for the tests.

Telegram (`tg.c`, MTProto 2.0 straight to Telegram's servers, no TLS): `tg login` signs in once (your own api id and hash from my.telegram.org, phone, code, the
2-step password if there is one: it never leaves the Pico, only a proof does), `tg logout` ends it.
`tg` lists the chats (`tg WORDS` searches; n/p older/newer, / search). Enter or `tg N` (Nth chat of the list last shown) opens one: its text is a `web` page,
the line typed stands under it (Enter sends, Esc leaves, Up/Down scroll and load older/newer, Ctrl-U/W erase). A line sent again after no answer keeps its random id, so it arrives once. A message's own second and later lines stand two columns in, so nobody can write a line that looks like another person's; what went wrong stays on the status row until a key. New messages appear by themselves (`term_key_or`, `news()`: a push is only a hint to ask again; with none, a chat at its end is
asked every 30 s, the list every 60 s) and what was shown is marked read. No typing notice and no online status yet. `src/tg_table.h`, made by `tools/tl.py` from the public
schema, says what every object in an answer holds, so all of it can be stepped over; a newer layer needs a new table and new ids. `tg`'s data stands at `LENT_MAIL`.
`/.tg` keeps the server, the api id and the account's key: plain bytes, not encrypted. The servers prove themselves with the RSA key in `tg.c`; the one prime it accepts was
checked on the Mac. If Telegram changes either, `tg` says so and the tables need an update. Time comes from the server, so a wrong clock does not matter. All its data
sits in the lent RAM and is wiped at the end. Packed (gzip) answers go through `inflate.c`, own code, the only unpacker in picoos.
Only in the asan build `/.tg_server` (a line per server: `HOST PORT DC KEY`) names other servers, for the pretend ones in `tests/check.py`; the sign-in was tested only with those.

Update (`update.c`, `swap.c`, `pico/stage0.c`): `update [FILE]` installs a new picoos, `play` and browser with no computer. Flash: stage0 in the first 4 KB
(an update never writes it), picoos from 0x1000, the record, marks and spare sector of a swap at 0x308000-0x30AFFF. picoos is staged in the file snapshot not in use;
stage0 swaps it in, sector by sector, safe against a power cut; at the first start `y` keeps it, anything else (also a power cut) brings the old one back. No file
is saved before the answer. `play` and browser go straight into their slots, first sector last. Files: from the address in `/.update` (https), else the branch
`builds` of this repo (`.github/workflows/build.yml`, never run yet; `make update-files` makes them). The Wi-Fi firmware is never updated: a build for another one is
refused. On the Mac the flash is the file `/.flash`. Tests: `tests/swap.c` (power cuts), `update_test_*`. A board with the old layout needs one `picoos install`.

Desktop apps (all run on the Pico alone): `date`, `tz`, `brightness`, `timer`, `alarm`, `cal`, `stopwatch` (`clock.c`; alerts in
`/.alarms` ring over any picoos app, not in `play`); `note`; `calc`, `run FILE` (`lang.c`: print, input,
if/else/end, while/end, func/end, run "cmd", sleep, clear, stop); `web ADDRESS`, `search WORDS` (`web.c`: text pager, no
JavaScript, certificates not checked, page cut at 24 KB). With the browser installed (repo `../browser`, flash 0x3A8000)
both open it instead, inside picoos. The clock is lost at power off and sets itself once Wi-Fi is up (NTP, `time.cloudflare.com`, at each start and once a day, `plat_net_time()`), in the zone `tz N`
gave (hours from UTC); `tz N eu` adds the hour of Europe's summer time by itself. A date typed by hand stays until the next start. `date sync` asks a web server instead.

Apps inside picoos (`src/core.h`, example `apps/hello/hello.c`, `make hello`, linked by `apps/app.ld`): picoos stays, so keyboard, Wi-Fi and
screen keep working; the app calls them through `struct core` (calls are only added at the end), runs from flash at 0xFA000 (24 KB, one app) or at their own slots (`play` 0x310000, the browser 0x3A8000, 348 KB; `SLOT` in `app.ld`), with its data
in the top 256 KB of RAM (the editor and the text `web` borrow the same RAM while open, `plat_lent()`; the heap stops below it), on picoos's 4 KB stack. HTTPS for an app is `link.c` (the app brings the
certificate roots). A video link in the browser leaves it, runs `play` and opens the same page again (`browse_video` in `core.c`). The browser keeps `/.bookmarks` and `/.web_history` (`load`, `save` in `struct core`).

Share (`share.c`): `share [PATH]` (one file or directory) serves a small web page on port 80 to a phone on the same Wi-Fi: download, upload (several files), a text
box (`/shared.txt`). A fresh 6-digit code, then a cookie; 5 wrong codes, q/Esc/^C or 10 minutes without a request end it. **Plain http: others on that Wi-Fi with a
sniffer could read it.** Dot names are never listed, sent or written; a taken name gets `-2`; Host and Origin must be the Pico's address. The backup: "All files as one zip" on the page (`/.zip`, not packed, no dot names,
nothing kept on the Pico). Its list stands behind `struct share`: about 1,000 short names, more is an error, never a zip with files missing. The way back: "Unpack a zip" (`PUT /.zip`) writes
the files while they arrive, stored or packed, also from other programs; a file that is there stays as it is, so one cut off can be sent again. Not: locked or zip64. One connection at a time:
`plat_tcp_listen/accept` hand out only a caller that has sent something. The Mac build listens on 127.0.0.1. Tests: `share_test_*` (asan; `/.share_idle` = ms).

Code: `src/plat.h` is the only door to the machine; `src/plat_posix.c` is the only file with POSIX headers,
the `src/*_pico.c` files the only ones with Pico SDK headers. Pico screen: `console.c` (53x30 cells, only changed cells are
sent) over `lcd.c`; files: `flashfs.c`. `tests/sim.c` + `tests/sim.py` run those on the Mac with fake screen and flash
(screen picture: `build/sim/screen.png`).
User journeys: `make e2e` (`J="web mail"` for some; 30 s all) types them into the same sim, with real keys and pretend servers, and keeps every screen in
`build/e2e/JOURNEY/` (`report.txt`, a picture per step). `tests/e2e.py`; not part of `check`. It fails only when an expected text does not come: read the screens.

Pico files: 2 MB of flash at 1 MB, two 1 MB slots (how and why: the top of `flashfs.c`). The slot in use holds a snapshot of all files and a journal behind
it: a change appends its new data and the whole directory (header page last), so power loss leaves the old or the new files. Only when an entry does not fit,
or a cut or a given-up file left the tail unerased, all files are copied into the other slot (slow: the whole files). Limits: 1,048,320 bytes for data + 12
bytes + path per entry; one file written at a time. A picoos from before the journal shows only the last full copy: going back to it is safe at the trial
(nothing is saved before `y`), but `update` to such an old build later shows old files. Flashing a new program keeps the files.
`tests/flashfs.c` runs `flashfs.c` alone with 16 KB slots (`FFS_SLOT`): the power goes in every single flash operation, 10,000 times in 2 s.
The saved Wi-Fi name + password are plain bytes in their own 4 KB sector at 3 MB (no command shows them).
No heap and no host headers elsewhere, buffers are static, stack frames stay under 1 KB.

## Perf plan
RAM budget: 120 KB static for the OS, of the Pico's 520 KB (the rest is for stacks, screen, USB, WiFi).
Guard: `tests/check.py` sums data + bss of the OS object files (not `plat_posix.o`), fails above 120 KB,
and fails if `mem` disagrees with that sum. `-Wframe-larger-than=1024` guards the stack.
The 64 KB editor buffer and the 39 KB of the text `web` are not in it: they are borrowed while open.
The data of network packets is on the heap, taken when needed, 64 KB at most (`net_malloc()` in `plat_pico.c`); lwIP's small pools (timers, connections)
stay fixed. The radio's interrupt uses the heap too, so the C library's heap lock turns interrupts off (`__malloc_lock()`).

Stack: 4 KB in scratch Y, running on into scratch X (4 KB, kept empty: core 1 is not used; `pico/report.py` fails if something lands there). A command
stays under `run_line`'s frame, twice for `ask` > `web` > TLS: keep big buffers out of the frames on that way.

`mem` after `yt`, `music` or `pins` also shows the most heap it used, of what was free below it.

## Checklist
- [x] 1 shell + files + editor (host)
- [x] 2 own small Claude agent (`ask`; tested on the Mac with a pretend Claude, and up to "key not accepted" on the real one; not on the board yet)
- [x] 2b `mail` (tested with a pretend server; the real servers only up to the certificate; not with a real account, not on the board yet)
- [ ] 3 Telegram (`tg`): connection (Mac: pretend and real servers) and sign-in, chats, reading and writing (pretend server only) done, not on the board yet; new messages and read marks too. After that Teams
- [x] Pico port code: SPI screen, keys over USB serial, files in flash (builds; tested on the Mac sim only)
- [ ] Pico port on the board: flash it, check screen, keys, save + power off
- [ ] keyboard plugged into the Pico

Standalone computer:
- [x] 1 Wi-Fi (joins and pings on the board)
- [x] 2 SSH client (board: connects up to the password; shell and key login checked on the Mac only)
- [ ] 3 80-column font + full-screen program support
- [ ] 4 cloud server
- [x] 5 Bluetooth keyboard (`bt`: pairs, types and reconnects on the board)
- [ ] 6 battery
- [ ] 7 OS updates over Wi-Fi: `update` done and tested on the Mac, not on the board yet
- [ ] 8 one week without the Mac

## Flash and speed
picoos is built `-Os` (SDK, lwIP, BTstack, mbedTLS too); only the files in `pico/hot.txt` are faster. `tests/armbench.sh` counts the instructions of
the heavy work (crypto, inflate, web text, console, crc, find) on a Cortex-M33 in qemu, 5 s, same numbers each run; `tests/armbench.sh check`
fails when a scene is more than 5% slower than with all at `-O3`. A new hot file goes into `hot.txt` only if a scene needs it. It does not count
waiting for the flash, and has no scene for lwIP, cyw43 or the SDK.

## Optimize
- measure: `tests/flashsize.sh`
- prove: `tests/armbench.sh check && make -s -j3 check`
- protect: tests/armbench.c tests/armbench.ld tests/armbench.sh tests/flashsize.sh tests/check.py tests/sim.py
- unit: bytes
- repeats: 1

## Speed of find (for `opt`, give this the heading "Optimize" instead of the one above)
- measure: `tests/findbench.sh`
- prove: `tests/findbench.sh prove`
- protect: tests/findbench.c tests/findbench.sh tests/findbench.out tests/check.py
- unit: us
- repeats: 5
