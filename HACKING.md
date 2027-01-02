# filedeck 開発の手引き

コードを触る人のための手引き。使い方は `README.md`（英語）と `README.ja.md`（日本語）にある。
起動のコマンドとバイナリの名前は `fd`。

## ビルド

```bash
make        # ビルド → バイナリ fd を生成
make clean  # バイナリ削除
```

依存: `libncursesw` (`-lncursesw`)、C11。`-Wall -Wextra` で警告ゼロを維持すること。
画像のプレビューの試験は `python3 tests/picture_test.py`（Sixel の端末のまねの中で動かす。約 30 秒。python3-numpy・python3-pil）、
表示の言葉の試験は `python3 tests/lang_test.py`（日本語と英語で同じ操作をする。約 10 秒。python3-pyte）。ほかの自動テストは無い。手動確認と pty ハーネスの手順は後ろの「動作確認の方法」と「pty ハーネス」。

## アーキテクチャ

TUI ファイルマネージャー。本体は `main.c`、画像を読んで端末に送る文字列にするのは `picture.c`（読み込みは `stb_image.h`。無改造）。ncurses で描画し、`main()` のループでキー入力を
処理する。画面は左に一覧・右にプレビューの2ペイン（
モード表示付きのステータスライン・`g` の which-key メニュー・`/` のファジー検索・`:` コマンド）。
`main.c` はコメントバナーで以下のセクションに区切られている:

| セクション | 主な関数 |
|------------|----------|
| 文字列ユーティリティ | `next_char` / `str_cols` / `utf8_truncate` / `utf8_prev` / `shell_escape` / `home_path` / `tilde_path` / `fit_name` |
| ファジー検索 | `read_lower` / `is_word_start` / `fuzzy_score` |
| 画面ユーティリティ | `visible_rows` / `frame_rows` / `preview_active` / `list_width` / `now_ms` / `mvaddstr_clip` / `path_for_display` / `draw_box` / `set_status` / `set_error` / `run_command` / `run_with_arg` / `run_tool` |
| マウス | `set_mouse` / `wheel_dir` / `is_left_click` / `is_right_click` / `is_double_click` |
| キー入力と確認 | `read_key` / `choose` / `confirm` |
| 入力フォーム | `draw_input` / `edit_input` / `input_string` |
| ブックマーク | `ensure_data_dir` / `load_bookmarks` / `save_bookmarks` |
| コマンドの履歴 | `load_history` / `add_history` |
| マーク | `entry_path` / `mark_index` / `is_marked` / `set_mark` / `prune_marks` / `target_paths` / `short_path` |
| ディレクトリ読み込み | `is_parent` / `same_time` / `compare_entries` / `clamp_list` / `clamp_view` / `wheel_move` / `load_entries` / `set_current_dir` / `change_dir` / `selected` / `selected_escaped` / `select_name` / `reload_select` / `reload_entries` / `move_cursor` / `jump_cursor` / `go_parent` / `set_filter` / `set_sort` / `sync_cwd` / `dir_changed` |
| 表示フォーマット | `format_size` / `format_mode` / `format_time` |
| ヘルプ | `draw_frame` / `show_help` |
| ブックマーク一覧 | `bookmark_menu` |
| プレビュー | `sanitize_line` / `preview_add` / `preview_message` / `preview_dir` / `preview_file` / `update_preview` / `list_hash` / `draw_preview` / `find_picture` / `show_picture` / `load_picture` |
| メイン描画 | `position_text` / `draw_key_hints` / `draw_name` / `entry_details` / `draw_list_pane` / `draw_statusline` / `draw_screen` / `draw_ui` |
| メニュー | `menu_popup` |
| 各コマンド | `open_with` / `expand_placeholders` / `run_shell` / `input_command` / `run_user_command` / `rename_to` / `rename_selected` / `create_entry` / ファイル操作（`progress_begin` / `draw_progress` / `progress_tick` / `scan_tree` / `remove_tree` / `copy_file` / `copy_tree`）/ `delete_selected` / `toggle_mark` / `mark_all` / `clear_marks` / `clip_set` / `copy_name` / `describe_for_conflict` / `paste_clipboard` / `add_bookmark_as` / `add_bookmark` / `open_selected` / `adjust_auto_interval` / `go_home` / `reload_command` / `auto_reload_tick` / `toggle_auto_reload` / `toggle_hidden` / `toggle_preview` / `toggle_mouse` / `handle_mouse` / `search_mode` / `goto_menu` / `is_cmd` / `execute_command` / `command_mode` |
| 起動・終了 | `load_last_dir` / `save_last_dir` / `init_start_dir` / `main` |

`main()` のループは「キーを読む →（数字なら回数として溜める）→ `switch` で対応する関数を1つ呼ぶ → `draw_ui()`」だけ。
**ファイル操作と表示の切り替えも1キーで直接動く**（`c` `x` `p` `r` `d` `!` `y` `e` `b` `B` `n` `s` `t` `.` `v` `R` `a` `m` `f`）。
マークは `Space` と `%`。新しいキーは既存の割り当てとぶつからないか必ず確認する。
新しいキーを足すときは `switch` に1行足し、処理本体は「各コマンド」セクションに関数として書く。
`g` は `goto_menu()` が `menu_popup()` で1キー読んで振り分ける。メニューに足すときは
`items[]` に1行と `switch` に1行。`:` コマンドは `execute_command()` の `is_cmd()` の連鎖に足す。
キーの一覧はヘルプ (`show_help`)・コマンド行のヒント (`draw_key_hints`)・README の3か所にあるので3つとも直す（ヘルプは日本語と英語の両方）。

### 状態管理

グローバル変数（すべて `static`）で全状態を保持する:

- `current_path` — 現在表示中のディレクトリ（プロセスの cwd と常に一致させる）
- `entries[]` / `entry_count` — 表示中のファイル一覧
- `current_selection` / `scroll_offset` — カーソル位置
- `filter_text` — 絞り込み（ファジー検索）の文字列。空でなければ一覧はスコア順
- `total_count` — 絞り込み前の件数（`..` を除く。検索欄の `一致数/全体`）
- `input_mode` — `MODE_NORMAL` (NOR) / `MODE_INSERT` (INS、`search_mode()` の間だけ)
- `search_query` — 検索モード中に打っている途中の文字列（UTF-8 の途中のバイトを含みうる）
- `pending_keys` — 入力途中のキー（回数・`g`）。ステータスラインの右に出す
- `show_preview` — 右ペインのプレビュー（既定 ON。`Ctrl-t`。60桁未満では自動で隠れる）
- `quit_requested` — `:q` で立てる。メインループの条件
- `marks[]` / `mark_count` — マーク（`Space` / `%`）。**絶対パス**で持つのでフォルダを移動しても残る
- `clip_paths[]` / `clip_count` / `clip_cut` — `c` / `x` で覚えたもの。`p` で貼り付け
- `current_sort` — ソートモード (`SORT_NAME` / `SORT_SIZE` / `SORT_TIME`)
- `bookmarks[]` / `bookmark_count` — ブックマーク
- `status_msg` / `status_error` — 次のキー入力まで表示する一時メッセージ（`status_error` なら赤）
- `show_hidden` — 隠しファイルを表示するか（既定 ON。`.` で切り替え）
- `mouse_enabled` — マウス購読の有無（`m` で切り替え）
- `auto_reload` / `auto_interval_ms` / `dir_mtime` — 自動再読み込み（既定 ON）の状態

### 守るべき不変条件

コードを変更するときは以下を壊さないこと。

1. **cwd と `current_path` は常に一致する。** ディレクトリ移動は `change_dir()`（移動＋読み込み）か
   `set_current_dir()`（移動のみ。起動時に読み込みを1回にまとめるため）を通す。
2. **`load_entries()` は cwd を読む。** エントリ名は cwd 相対なので、操作のたびにパスを組み立てない。
3. **`load_entries()` の直後は `clamp_view()` 済み。** 呼び出し側で範囲チェックを書き足さない。
4. **エントリ参照は `selected()` 経由。** 一覧が空なら `NULL`。`entries[current_selection]` を直接書かない。
5. **`system()` に渡す引数は必ず `shell_escape()` を通す。** 外部コマンドは `run_command()` に集約し、
   「コマンド + 引数1個」は `run_with_arg()`（引数だけエスケープ）か `run_tool()`（`$HOME` 配下のツール）を使う。
   コピー・移動・削除は外部コマンドを使わず `copy_tree()` / `rename()` / `remove_tree()` で自前で行う
   （進み具合を数えて ESC で中止できるようにするため）。
6. **画面出力は `mvaddstr_clip()` を使う。** 可変長文字列を `mvprintw` で直接書かない（折り返しで崩れる）。
7. **桁数は `str_cols()`。`strlen()` を桁数として使わない。** UTF-8 を1文字ずつ読むなら `next_char()`。
8. **`..` は常に一覧の先頭**（`compare_entries`）で、**名前変更・削除の対象外**（`is_parent()`）。
   外部ツールにも渡さない（`open_with()` は `..` の代わりに `.` を渡す。起動直後はカーソルが `..` にあるため）。
9. **通知はコマンド行（最下行）に出す。** 成功・情報は `set_status()`、失敗は `set_error()`（赤）。ブロッキングダイアログを増やさない
   （例外は削除などの確認 `confirm()` だけ）。
10. **マウス購読の切り替えは `set_mouse()` に集約。** `mousemask()` を直接呼ばない。
11. **`timeout()` はメインループの `read_key()` の直前だけ。** 直後に `timeout(-1)` で戻す。戻し忘れると
    `confirm()` が時間切れで N を返し、`input_string()` が勝手にキャンセルされる。
    例外は `progress_tick()` の `timeout(0)`（キーを覗くだけ）と `search_mode()`（画像を待つとき）で、これも読んだらすぐ `timeout(-1)` に戻す。
12. **再読み込みは `reload_entries()` / `reload_select()` 経由。** `load_entries()` 直呼びは
    カーソルがインデックス基準になり、行が増減すると別のファイルに飛ぶ。
13. **更新時刻の比較は `same_time()`（ナノ秒まで）。** `st_mtime`（秒）だけだと
    「同じ秒に起きた2回目の変更」を取りこぼす。
14. **絞り込みは `set_filter()` 経由。** 一致判定は `fuzzy_score()`（`load_entries()` が呼ぶ）で、
    並びは `compare_entries()` がスコア順にする。`set_filter()` は検索中なら一番の一致（`..` の次）に、
    解除なら直前の項目にカーソルを置く。
15. **プレビューは通常ファイルしか開かない。** FIFO を `open()` すると止まる。読むのは先頭
    `PREVIEW_READ_BYTES` だけで、`update_preview()` が場所・名前・mtime・サイズをキーにキャッシュする。
16. **画面上の行の位置は `LIST_TOP` / `visible_rows()` から求める。** 一覧は `LIST_TOP` (3) 行目から
    `visible_rows()` (= `LINES - 6`) 行。ヘルプ・ブックマーク一覧は別の枠なので `frame_rows()` (= `LINES - 4`) と `ev.y - 2`。
17. **操作の対象は `target_paths()` で決める。** マークがあればマーク全部、なければ選択中の1件（`..` は除く）。
    ファイルを消す・動かす操作の後は `prune_marks()` で無くなったマークを捨てる。
18. **長い処理は `progress_begin()` → 合間に `progress_tick()`。** `prog.cancelled` が立ったら止めて、
    途中まで作ったものは `remove_tree(..., false)` で消す。`nftw` のコールバックは引数を取れないので状態は `prog` に置く。
19. **画面に出すのは `refresh()` でなく `show_screen()`。** 画像は ncurses を通さずに端末へ直接送るので、ncurses は
    そこを空白だと思っている。`show_screen()` は、要らなくなった画像の行を書き直させて消す。画像を出すのは `draw_ui()`
    （`show_picture()`）だけで、メニューなどを重ねた後の `draw_ui()` が描き直す。一覧が動いたときも消して出し直す
    （ncurses が端末の画面を送ると、画像も一緒にずれるため）。全画面を使う画面を足したら `pic_want.on = false` にする。

### マウス

`main()` で `mouseinterval(0)` + `set_mouse(true)`。購読するのは**押下 (`BUTTON1/3_PRESSED`) とホイールだけ**。

**クリック合成 (`BUTTON1_CLICKED` / `BUTTON1_DOUBLE_CLICKED`) は使わない。** ncurses は
「クリックかダブルクリックか」を決めるためにボタンを離してから `mouseinterval`（既定 166ms）待つので、
全クリックに一律 166ms の遅延が乗る（実測済み）。押下を即処理し、ダブルクリックは
`is_double_click()` が「同じ行を `DOUBLE_CLICK_MS` (400ms) 以内に2回」で自前判定する。

| 操作 | 一覧画面 (`handle_mouse`) | ヘルプ | ブックマーク一覧 |
|------|---------------------------|--------|------------------|
| 左クリック | その行にカーソルを移動 | — | その行を選択 |
| ダブルクリック | `open_selected()` | — | そこへ移動 |
| 右クリック | 親ディレクトリへ | 閉じる | 閉じる |
| ホイール | `wheel_move(±3)` | 3行スクロール | 選択を3つ移動 |

- 行 → エントリの対応は `ev.y - LIST_TOP`（枠の上辺・検索欄・区切り線の3行ぶん）で、`x` が左ペインの内側のときだけ。
  ブックマーク一覧は `ev.y - 2`（`draw_frame()` のタイトル＋区切り線）。
  範囲外（枠・検索欄・プレビュー・ステータスライン・空行）のクリックは無視する。
- `menu_popup()`（`g`）は項目の左クリックでその項目を選び、それ以外のマウス操作では閉じる。
- 検索モード中もクリック・ホイールは `handle_mouse()` で効く。
- `wheel_move()` はカーソルとビューを同じ量だけ動かす（カーソルの画面上の行が変わらない）。
  スクロールしきった先ではカーソルだけが進み、`j`/`k` と違って端で回り込まない。
  一覧が1画面に収まっていてもカーソルは動くので、必ず反応が返る。
- ホイール下は ncurses のバージョンで定数が違うので `WHEEL_DOWN` マクロで吸収している。
- `m` でマウス購読を切り替えられる。押下を拾う方式なので端末のドラッグ選択は効かない。
- `choose()`（`confirm()` もこれで動く）のモーダルは左クリックでボタンを選び、右クリックで取り消し。
- `input_string()` はマウスを扱わない（`KEY_MOUSE` は無視される）。

### 再読み込み

- **手動**: `Ctrl-R` / `F5` / `R` → `reload_command()`。選択中の**名前**とスクロール位置を控えて
  読み直すので、行が増減してもカーソルが別のファイルに移らない。`!` / `:sh`（コマンド実行）後も同じ経路。
- **自動**: `auto_reload` は**既定 ON**。メインループが `timeout(auto_interval_ms)` 付きで `read_key()` し、
  `ERR`（時間切れ）のたびに `auto_reload_tick()` を回す。ステータスラインに `Auto` と出る。
  メニュー・検索モード・入力欄の間はキー待ちがブロッキングなので動かない。OFF のときは
  `timeout(-1)` のままなので待機コストはゼロ。
- `dir_changed()` は **ディレクトリの mtime**（＝ファイルの追加・削除）と、**表示中の行だけの
  mtime / サイズ**（＝内容の更新）を見る。全件 `stat` は件数が多いと重いので避ける。
  比較対象は `stat(".")`。`..` と `stat` に失敗する行（リンク切れ）は見ない
  （見ると毎秒リロードし続ける）。
- `sync_cwd()` が**表示中のフォルダ自体の削除・リネーム**に追従する。cwd は inode を掴んだままなので
  `getcwd()` で判別できる: 別のパスが返れば移動（`current_path` を更新するだけ）、`ENOENT` なら削除
  （辿れる一番近い親へ `change_dir`）。それ以外の失敗では何もしない。
- `adjust_auto_interval()` が確認1回の実測時間から次の間隔を決める。`AUTO_SLOW_MS` (50ms) 以上なら倍
  （上限 30秒）、速ければ半分ずつ 1秒に戻す。伸びている間はステータスラインが `Auto 8s` になる。
  `set_current_dir()` は基本値に戻す（別のマウントに移った可能性があるため）。

### 色表示

`use_default_colors()` で端末のデフォルト背景を使い、以下のカラーペアを定義:

| ペア | 色 | 対象 |
|------|----|------|
| 1 | `COLOR_BLUE` (bold) | ディレクトリ（末尾 `/`） |
| 2 | `COLOR_GREEN` (bold) | 実行ファイル（`S_IXUSR` で判定） |
| 3 | `COLOR_CYAN` (bold) | シンボリックリンク（末尾 `@`） |
| 4 | `COLOR_RED` | リンク切れ（bold）・`set_error()` のメッセージ |
| 5 | `COLOR_YELLOW` | 検索文字列・一致した文字（bold + 下線）・メニューのキー |
| 6 | 256色: 252 on 236 / 8色: 黒 on 白 | ステータスライン（色なし端末では反転） |
| 7 | 256色: 235 on 147 / 8色: 黒 on 青 | モード表示 `NOR` |
| 8 | 256色: 235 on 114 / 8色: 黒 on 緑 | モード表示 `INS` |
| 9 | `COLOR_MAGENTA` (bold) | マークした項目（名前の左に `*`） |

シンボリックリンクは `lstat()` で判定し、属性（サイズ・時刻・パーミッション）はリンク先を辿る `stat()` で
取得する。`FileEntry` に `is_link` を持ち、パーミッション欄の先頭は `l` を表示する。
リンク切れ（`is_broken`）は `stat()` が失敗するので属性は 0 埋めになり、日時・サイズ欄は `-` を表示する。

### 描画サイクル

`draw_ui()` = `draw_screen()` + `refresh()`。キー入力後に毎回呼ばれ全画面を再描画する（`erase()` + 再描画。
ちらつきは ncurses の差分更新に任せる）。`menu_popup()` は `draw_screen()` の上にポップアップを重ねてから
1回だけ `refresh()` する。自動再読み込みのティックでは、変化があったときとステータスラインの間隔表示が
変わったときだけ呼ぶ（何もなければ端末に1バイトも送らない）。

```
┌ ~/path ──────────────┐┌ 選択中の名前 ─────────────┐   0 行目: 枠の上辺（パスは長ければ先頭を …）
│ > 検索文字列     3/12 ││   1 プレビュー            │   1 行目: 検索欄（右端は 一致数/全体）
├──────────────────────┤│   2 ...                   │   2 行目: 区切り線
│> 選択行          12K  ││                           │   LIST_TOP (3) 行目から visible_rows() 行が一覧
└──────────────────────┘└───────────────────────────┘   LINES-3: 枠の下辺
 NOR  -rw-r--r--  2026-11-02 10:00  12K   g  Auto  Sort:Name  3/12    LINES-2: ステータスライン
 /:Search  Space:Mark  c/x/p ...                                     LINES-1: コマンド行（メッセージ・入力欄）
```

- 左ペインの幅は `list_width()`（プレビューがあれば `COLS / 2`、なければ全幅）。プレビューがあるときの一覧は
  名前とサイズだけ。プレビューがなく幅があれば権限・日時・サイズの列も出す。
- 一覧: 選択行は**行全体**を反転し、左端に `>` を出す（色なし端末でも分かる）。名前が入りきらなければ
  `fit_name()` が末尾を `…` にする（`/` `@` は残す。戻り値は名前をそのまま写したバイト数で、
  `draw_name()` の一致箇所の強調がこれより後ろを見ないようにする）。`..` しかないときは
  「空のディレクトリ」／「一致する項目はありません」を薄く出す。
- プレビュー: ファイルは先頭を行番号付きで（タブは4桁、制御文字・不正なバイトは `?`）、フォルダは中身を
  一覧と同じ順で。バイナリ（NUL を含む）・空・特殊ファイル・リンク切れ・読めないときは説明だけを薄く出す。
- ステータスライン: 左にモード (`NOR` / `INS`) と選択中の項目の属性（`entry_details()`。狭ければ日時を省く）、
  右に入力途中のキー・`NoDot`・`Auto`・`Sort`・`position_text()` の `位置/件数`（`..` は数えない）。
- コマンド行: `status_msg` があればそれ、なければ `draw_key_hints()` が**幅に収まる分だけ項目単位で**
  キーのヒントを並べる（モードで中身が変わる。絞り込み中は先頭に `ESC:ClearFilter`）。
  `input_string()` の入力欄もこの行に出る。
- ヘルプ・ブックマーク一覧は `draw_frame()` で別の枠（タイトル＋区切り線／区切り線＋フッタ）を使う。

### モードとキー

- **NOR**（メインループ）: キーがそのままコマンド。数字は回数として溜まり（`pending_keys` に表示）、
  `j` / `k` に効く。`Space` はマーク、`g` はメニュー、`/` は検索モード、`:` はコマンド行。
- **INS**（`search_mode()`）: 自前のループで `getch()` し、打つたびに `set_filter()`（UTF-8 の途中のバイトでは
  呼ばない）。`Enter` は開く: フォルダなら入って INS のまま続け、ファイルなら NOR に
  戻ってから `open_selected()`（絞り込みは残る）。`Ctrl-f` は開かずに絞り込んだまま NOR へ。`ESC` は同じフォルダに
  いれば入る前の絞り込みとカーソルに戻し、移動した後なら解除だけ。`Ctrl-t` はプレビュー切り替え。
- 主なキー: `q` は終了、`gh` はホームへ、`ESC` は絞り込み解除→マーク解除→終了、`Space` はマーク、`gr` は gt で開く。
- ファジー一致 (`fuzzy_score`): クエリの各文字が順番どおりに現れれば一致（大小文字無視）。最初の文字の
  出現位置ごとに前から貪欲に当て、最良のものを採る（開始位置は 32 か所まで）。1文字 16 点、単語の頭 +10、
  直前と連続 +12、離れていれば距離ぶん減点（最大 8）、先頭からの位置ぶん減点（最大 8）。同点は短い名前が先。

### 表示の言葉（日本語・英語）

画面に出す文は、必ず `T("日本語", "English")` と並べて書く（`init_language()` が環境変数から決める）。書式の `%d` などは両方で同じ順に（違えばコンパイラが警告）。
ヘルプは `show_help()` の `ja[]` と `en[]` の両方を直す（英語は 79 桁まで）。キーのヒント（`Enter:Open` など）と `[Y]es` はどちらでも英語。`T` はファイルの外の `static` の初期値には使えない。

### 日本語（マルチバイト）対応

`setlocale(LC_ALL, "")` + `ncursesw`。表示幅の計算はすべて `wcwidth()` ベースの `str_cols()` /
`utf8_truncate()` で行う。**`strlen()` を桁数として使わないこと。**
`input_string()` の Backspace は `utf8_prev()` で文字単位に遡る。

### 全角キー

キー操作の読み込みは `getch()` ではなく `read_key()`（メインループ・`confirm()`・ヘルプ・ブックマーク一覧）。
`get_wch()` で1文字読み、全角英数記号 (U+FF01–FF5E) と全角スペースを半角に読み替えるので、
IME が ON のままでも `ｊ` `ｙ` `ｑ` などが効く（メニューの `menu_popup()` も同じ）。それ以外の非 ASCII は 0 を返す（`KEY_*` と値が衝突するため）。
`input_string()` と `search_mode()` は全角をそのまま入力したいので `getch()` のまま。

### 確認モーダル

`choose(backdrop, msg, info, labels, keys, n, def, cancel)` が汎用の選択モーダル（貼り付けの上書き確認で
`[O]verwrite [S]kip [A]ll [N]one [C]ancel`）。`confirm()` はその Yes/No 版。
`confirm(backdrop, fmt, ...)` は画面中央に枠を重ねて描く（一覧はそのまま背景に残る）。`y` / `ｙ` / `[Y]es` クリックで true、
`n`・ESC・`q`・Enter・右クリック・`[N]o` クリックで false（既定は No）。**それ以外のキーは無視して待ち続ける**
（誤打で消えないように）。`KEY_RESIZE` では `backdrop`（一覧なら `draw_ui`、`NULL` なら消すだけ）で背景を描き直してから枠を置き直す。
閉じた後の再描画は呼び出し元のメインループに任せる。

### 入力フォーム

`input_string()` がコマンド行（最下行）に自前の行入力ループを持つ。`:`・名前変更・ブックマーク名で使う。
履歴の一覧が出る `!` は `input_command()`（描画と 1 キーの反映 `draw_input`・`edit_input` は共通）。
毎ループで行全体を消して描き直す方式なので、全角文字が混ざっても表示が崩れない。ESC で `false`（キャンセル）、
Enter で `true`（確定）を返す。呼び出し側は必ず戻り値で分岐すること。右端に `Enter:確定 ESC:取消` を薄く出す
（入力が伸びたら消す）。打つたびに絞り込むファジー検索は `input_string()` ではなく `search_mode()`。

### エラー通知

失敗は `set_error()` でコマンド行に赤で出す（次のキー入力で消える）。ブロッキングの
「Press any key」ダイアログは使わない。例外は `run_shell()` のみで、
外部コマンドの出力を読ませるため実行後に Enter 待ちにしている。
一覧が `MAX_FILES` (4096) で打ち切られたときも、黙って隠さずコマンド行で知らせる。
`e` / `gr` などのツールが失敗した（無い・Git リポジトリの外など）ときは `run_tool()` がコマンド行で知らせる。

### 永続化

`~/.local/share/filedeck/` 配下（`ensure_data_dir()` が `mkdir -p` 相当で作成。前の名前の
`~/.local/share/file-dir-manager/` があれば、起動時に `take_over_old_data()` が丸ごと移す）:

- `.fd_history` — `!`・`:sh` で実行したコマンド（1 行に 1 つ、古い順、100 個まで）。使う直前に毎回読み直す
- `.fd_bookmarks` — タブ区切り `名前\tパス`。`load_bookmarks` は行単位で読み、
  壊れた行（タブ無し・長すぎ）は捨てる。
- `.fd_lastdir` — 終了時に書き込み、`fd !` 起動時に読み込む。

### ESC キーの挙動

- NOR で回数の入力中 → 回数だけ取り消す
- NOR で絞り込みが有効 → 解除（カーソルは同じ項目に残る）
- NOR でマークがある → マーク解除
- NOR でどちらもなし → 終了（`q` と同じ）
- INS（検索モード） → 検索を取り消して NOR へ
- メニュー・入力欄・確認 → 閉じる / キャンセル

NOR の判定はメインループ先頭で行う（`switch` に入る前）。`set_escdelay(25)` で ESC の遅延を 25ms に短縮。

## 動作確認の方法

TUI なので手で触るのが基本。最低限見るところ:

```bash
make && ./fd
```

1. `j`/`k` で末尾↔先頭が回り込むか、画面端でスクロールするか
2. 日本語ファイル名がある場所で列がずれないか
3. 端末を 40 桁程度に狭めて、折り返さないか（詳細列が消える）
4. `/` で検索 → 打つたびに絞り込まれ、一致した文字が強調されるか → `Ctrl-f` で NOR に戻り `ESC` で解除
   （カーソルが同じファイルに残るか）。`/` → `ESC` で入る前の状態に戻るか。検索中の `Enter` でフォルダに入って
   続けて打てるか、ファイルなら less が開いて戻ると絞り込みが残っているか
4b. `y` → 手元の端末でパスが貼り付けられるか（OSC 52 非対応の端末では入らない）
4c. `Space` で複数マーク → 別のフォルダで `c` → さらに別のフォルダで `p`。同名があると1件ずつ確認が出て
    O / S / A / N / C がそれぞれ効くか、大きいフォルダで進み具合が出て ESC で止まり、途中のものが残らないか、
    `x` → `p` で元から消えるか、同じフォルダへのコピーが `_copy` になるか、別のディスク
    （USB など）への移動ができるか
5. `d` でファイル/ディレクトリ削除（`y` 以外で中止）、削除後にカーソルが飛ばないか
6. `B` → `b` → `Enter` でジャンプ、`E` で編集して戻ると反映されるか
7. `!` で `echo [%f] [%f] > out.txt` → 両方置換されているか（`:sh` / `:!` でも）
8. `./fd !` で前回位置に戻るか
9. 行をクリック → カーソルが移動、ダブルクリック → 開く、右クリック → 親へ、ホイール → カーソルが動く。
   **クリックの反応が一拍遅れないか**（遅れるなら `mouseinterval` 周りを疑う）
10. `m` でマウスを切ってから端末でドラッグ選択できるか、もう一度 `m` で戻るか
11. 別の端末で `touch`/`rm` → 1秒以内に反映されるか、カーソルが飛ばないか
12. 表示中のフォルダを別の端末から `mv` → 枠の上のパスが追従するか、`rm -rf` → 親へ退避するか
13. 自動再読み込みを ON にしたまま `d`（確認プロンプト）や `:`（入力欄）・`g`（メニュー）を出し、数秒放置しても勝手に閉じないか
14. 何も変えずに放置 → 端末に何も送られない（＝無駄な再描画をしていない）か
15. プレビュー: テキスト（タブ・日本語）・バイナリ・空・リンク切れ・フォルダを選んで表示が崩れないか。
    別の端末で選択中のファイルに追記 → 1秒以内にプレビューが更新されるか

## pty ハーネス（自動回帰）

pty 越しにキーとマウスイベントを流し込み、画面と内部状態を確認する。
テストの一式はリポジトリに入っていない。書き起こすときの骨子:

```python
import os, pty, time, select, fcntl, termios, struct
import pyte   # pip install pyte（venv 推奨）

class Fd:
    def __init__(self, cols=100, rows=30, args=(), cwd='.', home=None):
        self.cols, self.rows = cols, rows
        self.screen = pyte.Screen(cols, rows)
        self.stream = pyte.Stream(self.screen)
        self.raw = b''
        pid, fd = pty.fork()
        if pid == 0:
            os.chdir(cwd)
            os.environ.update({'TERM': 'xterm-256color', 'LC_ALL': 'C.UTF-8'})
            if home: os.environ['HOME'] = home      # 実ブックマークを壊さない
            os.execv('./fd', ['fd', *args])
        self.pid, self.fd = pid, fd
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))
        self.drain(0.4)

    def drain(self, t=0.25):
        end = time.time() + t
        while time.time() < end:
            if not select.select([self.fd], [], [], 0.05)[0]: continue
            c = os.read(self.fd, 65536)
            if not c: break
            self.raw += c
            self.stream.feed(c.decode('utf-8', 'replace'))

    def send(self, s, t=0.3):
        os.write(self.fd, s.encode()); self.drain(t)

    def click(self, x, y, btn=0, t=0.2):          # btn 0=左, 2=右
        os.write(self.fd, ('\x1b[<%d;%d;%dM' % (btn, x+1, y+1)).encode())
        os.write(self.fd, ('\x1b[<%d;%d;%dm' % (btn, x+1, y+1)).encode())
        self.drain(t)

    def dblclick(self, x, y):                     # 400ms 以内に2回
        self.click(x, y, t=0.05); self.click(x, y, t=0.5)

    def wheel(self, up, x=5, y=5, t=0.3):         # 64=上, 65=下
        os.write(self.fd, ('\x1b[<%d;%d;%dM' % (64 if up else 65, x+1, y+1)).encode())
        self.drain(t)

    def line(self, y):                            # 全角を潰さずに1行読む
        return ''.join(self.screen.buffer[y][x].data for x in range(self.cols))

    def cursor_line(self):                        # 反転表示されている行
        for y in range(2, self.rows - 2):
            row = self.screen.buffer[y]
            if any(row[x].reverse for x in range(self.cols)):
                return y, self.line(y)
        return None, None
```

キー: `'j'`、`'\n'`、`'\x1b'`(ESC)、`'\x1bOP'`(F1)、`'\x1b[15~'`(F5)、`'\x12'`(Ctrl-R)、`'\x7f'`(Backspace)。

### ハマりどころ（全部踏んだ）

- **ncurses は端末の `kmous` に合わせて SGR (`\E[<`) か X10 (`\E[M`) かを選ぶ。**
  最近の `xterm-256color` は `kmous=\E[<` で、起動時に `\E[?1006;1000h` を出す。
  この場合 X10 形式を送っても認識されず、**ESC 単体として読まれてアプリが終了する**。
  起動直後の出力に `1006` が含まれるかで送る形式を決めること。
- **デバッグで `getmouse()` を挟むとイベントを食う。** 「マスクは合っているのに何も起きない」と
  見えたら疑う。ログは `handle_mouse()` の中か、ループ末尾で状態を出す。
- **pyte の画面再現は当てにならない場面がある。** 3行まとめてスクロールしたとき、
  フィルターで行数が一気に減ったとき、長時間動かして反転属性が残ったときにずれる。
  ncurses の差分更新の結果であってアプリのバグではない。**判断は画面ではなく、
  `entry_count` / `current_selection` / `scroll_offset` / 選択中の名前を吐くデバッグビルドで行う**。
  画面を見たい場合は、その検査だけ新しいプロセスを起動してやり直すと安定する。
- **ダブルクリックのテストは「開く対象」に注意。** ファイルの行をダブルクリックすると `less` が起動し、
  以降のキーが全部 `less` に吸われてテストが無言で壊れる。行は名前で引くこと。
- **`!` / `:sh` のコマンド実行後は Enter 待ち**なので、キー列に `\n` を入れないとハングする。
- **一覧の行は `LIST_TOP` (3) 行目から**。クリックの y はそこから数える。右半分はプレビューなので、
  一覧をクリックするときは x を左ペインの内側にする。
- **`HOME` は絶対パスで渡す。** 相対パスだと起動したフォルダの中に `.local` が作られて一覧に混ざる。

### 回帰項目（57件の内訳）

移動・カーソル（回り込み含む）9 / マウス（クリック・ホイール・ダブルクリック・右クリック・`m`）8 /
再読み込み（`R`・`Ctrl-R`・`F5`・カーソル保持）5 / 自動再読み込み（追加・削除・OFF/ON）7 /
フォルダの移動・削除への追従 5 / ソートとフィルター 7 / 名前変更・削除・`x` 8 /
ヘルプとブックマーク 8。

## 既知の制限・今後やるなら

優先度が高そうな順:

- **コピー・移動・削除はメインの処理の中で同期的に走る**。進み具合は出て ESC で止められるが、
  その間ほかの操作はできない（裏で走らせるならスレッドか子プロセスが要る）。
- **上書きは「消してから置く」**。フォルダ同士を中身ごと混ぜる（マージする）ことはできない。
- **1つの `read()` / `write()` が止まると中止も効かない**（ハングした NFS など）。
- **`MAX_FILES` (4096) を超えると切り捨てる**（フッターで知らせるようにはなった）。
- **削除の取り消しが無い**。ゴミ箱への移動オプションがあると安全。
- **キー割り当てが3箇所に重複**（`show_help()` の配列、`draw_key_hints()` のヒント、README の表）。
  キーを足すときは3つとも直す。`g` のメニューは `items[]` が表示も兼ねるのでそこは1か所。
- **`:` コマンドに補完が無い**。`Tab` 補完を足すなら `input_string()` に
  キーのフックを足すのが早い。
- **プレビューにシンタックスハイライトが無い**。行番号と先頭 32KB だけ。
- **検索モード・メニューの間は自動再読み込みが止まる**（キー待ちがブロッキング）。
- **ターミナルリサイズは `KEY_RESIZE` で再描画するだけ**。`resizeterm()` は呼んでいない。
- **マウスのドラッグ操作は未対応**。実装には `REPORT_MOUSE_POSITION` の購読が要る。
- **入力フォーム（`input_string`）中はマウスが効かない**（検索モードでは効く）。`KEY_MOUSE` を捨てている（`confirm` のモーダルはボタンのクリックと右クリックに対応）。
- **自動再読み込みはポーリング**（既定1秒、遅い場所では最大30秒）。`inotify` は使っていない。
  ヘルプ・ブックマーク・入力欄を開いている間は動かない（キー待ちがブロッキングのため）。
- **ハングしたマウントでは UI ごと止まる**。確認は同期的な `stat` なので、間隔を延ばしても1回分は待つ。
- **画面に見えていない行の内容更新は自動検出しない**（追加・削除は検出する）。

