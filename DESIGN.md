# picoos design system

One look for picoos, its apps, the browser and the player. If a screen needs something not here, change this file first.

## The idea
The screen is the content. All the rest is one bar.

## Look
| | rule |
|---|---|
| colours | ink, paper, grey (`src/ui.h`). Nothing else. Photos and video keep theirs. |
| grey | only for what can be skipped: second lines, addresses, times |
| highlight | inverse (ink and paper swapped): the selected row or cell, and the bar. Nothing else. |
| links | underlined (pixel apps) or numbered (text apps), never coloured |
| chrome | no header, border, icon or logo |
| motion | none. Every action here is a key press, used all day: the new state appears at once. |
| font | `src/font5x7.h`, the one copy |

## The bar
Last row, inverse, full width. `what is going on` on the left, `keys` on the right.

    Chats                     enter open  / find  q quit

- A key is `key word`; two spaces between keys. Key names in lower case: `enter`, `esc`, `space`, `^s`.
- 4 keys at most, and only those nobody can guess. Never `hjkl` or arrows.
- The way out is always the last one.
- A message takes the left side. There is no second place for messages.

## Words
Lower case, short, no full stop, no `!`, no CAPITALS. Names (Wi-Fi, Telegram, Claude) keep their capitals.

| state | form | example |
|---|---|---|
| waiting | `doing...  esc stops` | `loading...  esc stops` |
| done | what happened | `saved` |
| failed | `command: why`, then the way out | `not saved: no space` |
| empty | what is missing, then how to fill it | `no alarms: alarm 7:30 sets one` |
| confirm | `verb? y/n` (anything but `y` is no) | `install? y/n` |

Waiting and failing show within 100 ms of the key. A key never does nothing in silence.

## Keys
Same meaning in every screen.

| key | does |
|---|---|
| `hjkl`, arrows | move |
| `enter` | open |
| `b` | back one step |
| `esc` | cancel what is being typed or loaded; with nothing to cancel, `b`; at the first screen, `q` |
| `q` | quit the app |
| `/` | search |
| `o` | go to an address |
| `n` `p` | next, previous |
| `space` | page down |
| `g` `G` | top, end |
| `f` `d` | zoom (pictures, maps) |

The editor types, so it has `^s` and `^q`.

## Why
- One place to look (the bar): status and way out are seen, not remembered.
- Few keys shown: fewer to choose from (Hick), and the ones learned in one app work in all.
- No motion, no decoration: with a keyboard, both only add delay.
