# filedeck

English | [日本語](README.ja.md)

A file manager for the terminal, driven by single keys, with a live preview. The command is `fd`.
The screen and the keys are modelled on the file picker of the [Helix](https://helix-editor.com/) editor.

![A list on the left, a preview on the right, and the Goto menu opened with g](docs/filedeck.png)

- **List and preview side by side.** Text files show their first lines, folders their contents.
- **Pictures too.** JPEG, PNG, GIF, BMP, PSD and PPM files appear in the preview: real pictures in terminals with Sixel
  (such as Windows Terminal), coarse colored blocks elsewhere.
- **Fuzzy search.** Press `/` and type: the list narrows with every key, best match first.
- **One key, one action.** `c` copy, `x` cut, `p` paste, `d` delete, `r` rename. Mark several items with `Space`,
  even across folders.
- **Shell commands.** `!` runs a command on the selected files and lists the ones you ran before.
- **Mouse too.** Click to select, double-click to open, right-click to go up, wheel to scroll.
- **Keeps itself up to date.** Changes made by other programs appear within about a second. If the current folder is renamed
  or deleted, filedeck follows it or moves to the nearest parent.
- **Full-width names** (Japanese and so on) line up correctly, and keys work even with the Japanese input method on.
- Plain C and ncurses, nothing else to install. (Pictures are read with [stb_image](https://github.com/nothings/stb), which is
  included; public domain or MIT.)

![With a picture selected, the preview shows it](docs/pictures.png)

> Prompts, the help screen (`?`) and the comments in the source are in Japanese.

## Build

You need gcc, make and ncurses (wide-character version). On Debian, Ubuntu and Raspberry Pi OS:

```sh
sudo apt install build-essential libncurses-dev
make
./fd
```

To use it from anywhere, copy it to a directory in your PATH, such as `~/.local/bin`.

**The name is also used by another tool:** [fd](https://github.com/sharkdp/fd), the file finder. If you use that one too, build this
under another name with `make TARGET=filedeck`.

It runs on Linux, and unchanged on [Monocs](https://github.com/wildflare/monocs), a small operating system for the
Raspberry Pi Zero 2 W.

## Start

```sh
fd          # the current folder
fd /path    # that folder
fd '!'      # the folder where you last quit
```

## Keys

### Moving

| Key | Action |
|---|---|
| `j` `k`, `↓` `↑` | Down / up (`5j` moves 5) |
| `l`, `Enter`, `→` | Enter the folder / view the file with `less` |
| `h`, `Backspace`, `←` | Parent folder |
| `Ctrl-d` `Ctrl-u`, `PgDn` `PgUp` | Half a page, a page |
| `gg` `ge`, `gh`, `g/` | First / last item, home folder, root folder |
| `/` or `f` | Fuzzy search. `Enter` opens, `Ctrl-f` keeps the narrowed list, `ESC` cancels |
| `b` / `B` | Bookmarks / bookmark this folder |
| `?` or `F1` | Help |
| `q` | Quit |

### Files

| Key | Action |
|---|---|
| `Space` / `%` | Mark or unmark / mark all |
| `c` / `x` / `p` | Copy / cut / paste here |
| `r` / `d` | Rename / delete (asks first; folders are deleted with their contents) |
| `e` | Edit with `mi` ([miniedit](https://github.com/wildflare/miniedit)) |
| `y` | Copy the full path to the clipboard (OSC 52; works over SSH if your terminal supports it) |
| `!` | Run a shell command. `%f` becomes the selected or marked file names, safely quoted. Commands you ran before are listed; pick one with `↑` / `↓`, or type to filter. The last 100 are kept (start with a space to leave one out) |

The marked items are used if there are any, otherwise the selected one. If a name already exists when you paste, filedeck
shows the size and date of both files and asks: overwrite, skip, or cancel. Long copies show their progress, and `ESC` stops them.
There is no trash: deleted files are gone.

### View

| Key | Action |
|---|---|
| `n` / `s` / `t` | Sort by name / size / time |
| `.` | Show or hide dot files |
| `v` | Preview on or off |
| `a` / `R` | Automatic reload on or off / reload now |
| `m` | Mouse on or off (turn it off to select text with your terminal) |

### Pictures

Select a picture and it appears in the preview, with its size in pixels above it.

- JPEG, PNG, GIF (first frame), BMP, PSD and PPM work. WebP, SVG, HEIC and pictures over 36 megapixels do not.
- filedeck asks the terminal whether it can show Sixel graphics the first time you select a picture. If it guesses wrong, set the
  environment variable `FD_GRAPHICS` to `sixel` or `blocks`.
- A picture is read once you stop for 0.15 seconds, so moving through a folder stays quick, and any key interrupts the reading
  of a large photo. Phone photos are turned the right way up.

### Commands

Press `:` and type: `:cd PATH`, `:mkdir NAME`, `:touch NAME`, `:rename NAME`, `:sh COMMAND`, `:sort name|size|time`, `:q` and
others. The [Japanese manual](README.ja.md) lists them all.

## Notes

- A folder is shown up to 4096 items; filedeck tells you if there are more.
- `gr` runs a command called `gt` on the selected folder. That is the author's own Git tool, which is not published; put your own script
  with that name in your PATH if you like.
- Bookmarks, the command history and the last folder are kept in `~/.local/share/filedeck`.
- [HACKING.md](HACKING.md) describes the design and how to test (in Japanese).

## License

[MIT](LICENSE). `stb_image.h` is by Sean Barrett, public domain or MIT (see the end of the file).
