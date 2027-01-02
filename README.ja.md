# filedeck

[English](README.md) | 日本語

ターミナルで動くファイルマネージャーです。キー 1 つで操作できます。起動のコマンドは `fd`。

![左に一覧、右に選んだ画像](docs/pictures.png)

- 左に一覧、右にプレビュー（文字・フォルダの中身・画像）
- `/` で打つたびに絞り込み
- コピー・移動・削除・名前の変更。まとめて選ぶこともできます
- マウスと、全角のファイル名・キーに対応
- ほかのプログラムが変えたファイルも、自動で反映
- 表示は日本語と英語（環境の言語 `LANG` に合わせます）

## 使い始める

```sh
sudo apt install build-essential libncurses-dev   # Debian・Ubuntu・Raspberry Pi OS
make
./fd          # ./fd /path でそのフォルダ、./fd '!' で前に終わったフォルダ
```

ファイルを探す [fd](https://github.com/sharkdp/fd) も使うなら、`make TARGET=filedeck` で別の名前にできます。

## キー

| キー | 動き |
|---|---|
| `↑` `↓` / `j` `k` | 選ぶ |
| `Enter` / `Backspace` | 開く / 上のフォルダへ |
| `/` | 絞り込む |
| `Space` | まとめて選ぶ（マーク） |
| `c` `x` `p` | コピー・切り取り・貼り付け |
| `r` `d` | 名前の変更・削除 |
| `e` | エディタ `mi`（[miniedit](https://github.com/wildflare/miniedit)）で開く |
| `!` | シェルのコマンド（`%f` は選んだファイル） |
| `g` | 移動のメニュー |
| `b` `B` | ブックマークの一覧・登録 |
| `v` | プレビューの切り替え |
| `?` `q` | すべてのキーの説明・終わる |

![ソースのプレビューと、g の移動メニュー](docs/list.png)

## 知っておくこと

- ごみ箱はありません。削除したものは戻せません（消す前に確かめます）。
- 画像は JPEG・PNG・GIF・BMP・PSD・PPM。Sixel の出る端末（Windows Terminal など）ではそのまま、ほかの端末では粗い色の点で出ます。
- 文字をマウスで選んでコピーしたいときは、`m` でマウスの操作を切ります。
- 設定と履歴は `~/.local/share/filedeck` にあります。
- Linux と [Monocs](https://github.com/wildflare/monocs) で動きます。中の作りは [HACKING.md](HACKING.md)。

## ライセンス

[MIT](LICENSE)。同梱の [stb_image](https://github.com/nothings/stb) はパブリックドメインか MIT。
