# filedeck

English | [日本語](README.ja.md)

A file manager that runs in the terminal, driven by single keys. The command is `fd`.

![A list on the left, and the selected picture on the right](docs/pictures.png)

- List on the left, preview on the right: text, folders and pictures
- Press `/` and type to narrow the list
- Copy, move, delete and rename, one item or many
- Mouse support and full-width (Japanese) file names
- Picks up changes made by other programs

Messages and the help screen are in English, or in Japanese when your locale (`LANG`) is Japanese.

## Getting started

```sh
sudo apt install build-essential libncurses-dev   # Debian, Ubuntu, Raspberry Pi OS
make
./fd          # ./fd /path opens that folder, ./fd '!' the one you last quit in
```

If you also use the file finder [fd](https://github.com/sharkdp/fd), build under another name: `make TARGET=filedeck`.

## Keys

| Key | Action |
|---|---|
| `↑` `↓` / `j` `k` | Select |
| `Enter` / `Backspace` | Open / parent folder |
| `/` | Narrow the list |
| `Space` | Mark several items |
| `c` `x` `p` | Copy, cut, paste |
| `r` `d` | Rename, delete |
| `e` | Edit with `mi` ([miniedit](https://github.com/wildflare/miniedit)) |
| `!` | Shell command (`%f` is the selected file) |
| `g` | Menu of places to go |
| `b` `B` | List bookmarks, add one |
| `v` | Preview on or off |
| `?` `q` | Help with every key, quit |

![A source file in the preview, and the menu opened with g](docs/list.png)

## Good to know

- There is no trash. Deleted files are gone (filedeck asks first).
- Pictures: JPEG, PNG, GIF, BMP, PSD and PPM. Terminals with Sixel (such as Windows Terminal) show them as they are, others as coarse
  colored blocks.
- To select text with the mouse, turn filedeck's mouse support off with `m`.
- Settings and history are in `~/.local/share/filedeck`.
- Runs on Linux and [Monocs](https://github.com/wildflare/monocs). [HACKING.md](HACKING.md) describes the internals (in Japanese).

## License

[MIT](LICENSE). The included [stb_image](https://github.com/nothings/stb) is public domain or MIT.
