#define _GNU_SOURCE
#define _XOPEN_SOURCE_EXTENDED
#include <ncursesw/ncurses.h>
#include <ctype.h>
#include <limits.h>
#include <dirent.h>
#include <ftw.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <locale.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include "picture.h"

#define MAX_FILES     4096
#define MAX_FILENAME  256
#define MAX_PATH      1024
#define MAX_BOOKMARKS 64
#define MAX_HISTORY 100       /* ! で実行したコマンドを覚える数 */
#define HISTORY_ROWS 8        /* ! を押したときに見せる数 */
/* マークできる数（フォルダをまたいで絶対パスで覚える） */
#define MAX_MARKS     512
#define MAX_CMD       2048
/* 1行を描くための作業バッファ。ヘッダ・ブックマーク行が一番長い */
#define MAX_LINE      (MAX_PATH + MAX_FILENAME + 64)
/* シェルエスケープ後の最大長: 全バイトが ' に置換される最悪ケース + 前後のクォート */
#define ESCAPED_SIZE(n) ((n) * 4 + 3)
/* 「コマンド + 引数1個」を組み立てるバッファ。どちらもエスケープ後の最大長を見込む */
#define MAX_RUN_CMD   (ESCAPED_SIZE(MAX_PATH) * 2 + 2)

/* 一覧の1行目の画面上の行。枠の上辺・検索欄・区切り線の下 */
#define LIST_TOP      3
/* これより狭い端末ではプレビューを出さない（一覧を全幅で使う） */
#define PREVIEW_MIN_COLS 60
/* プレビューに保持する最大行数・1行のバイト数・ファイルから読む量 */
#define PREVIEW_LINES 256
#define PREVIEW_LINE_BYTES 512
#define PREVIEW_READ_BYTES 32768
/* フォルダのプレビューで並べ替えに集める最大件数 */
#define PREVIEW_DIR_MAX 1024

/* 画像のプレビュー: キーがこれだけ止まったら読む (ms)。作ったものを覚えておく数 */
#define PICTURE_WAIT_MS 150
#define PICTURE_CACHE 6

/* ホイール1回でスクロールする行数 */
#define WHEEL_LINES   3
/* 自前でダブルクリックとみなす間隔 (ms) */
#define DOUBLE_CLICK_MS 400
/* 自動再読み込みの基本の確認間隔 (ms) */
#define AUTO_RELOAD_MS  1000
/* 遅いファイルシステムで伸ばすときの上限 (ms) */
#define AUTO_RELOAD_MAX_MS 30000
/* 1回の確認＋読み直しがこれを超えたら「遅い」とみなす (ms) */
#define AUTO_SLOW_MS    50
#if NCURSES_MOUSE_VERSION > 1
#define WHEEL_DOWN    BUTTON5_PRESSED
#else
#define WHEEL_DOWN    BUTTON2_PRESSED   /* 旧 ncurses ではホイール下が button2 */
#endif
/* 購読するマウスイベント。押下だけを拾い、離すのを待たない（後述の mouseinterval(0)）*/
#define MOUSE_EVENTS  (BUTTON1_PRESSED | BUTTON3_PRESSED | BUTTON4_PRESSED | WHEEL_DOWN)

/* $HOME からの相対パス */
#define DATA_DIR      ".local/share/filedeck"
#define OLD_DATA_DIR  ".local/share/file-dir-manager"   /* 2026-12-25 に filedeck と名付けるまでの場所 */
#define BOOKMARK_FILE DATA_DIR "/.fd_bookmarks"
#define HISTORY_FILE  DATA_DIR "/.fd_history"
#define LASTDIR_FILE  DATA_DIR "/.fd_lastdir"
/* 連携するツール。PATH から探す（どの機械でも同じコードで動くように。Pi 5 は ~/.local/bin にリンク、
   Monocs は /root/apps の mi） */
#define EDITOR_BIN    "mi"
#define GT_BIN        "gt"

typedef enum { SORT_NAME, SORT_SIZE, SORT_TIME } SortMode;
/* モード。NOR = キーがコマンド、INS = 検索欄に文字を打っている */
typedef enum { MODE_NORMAL, MODE_INSERT } InputMode;

typedef struct {
    char name[MAX_FILENAME];
    bool is_dir;
    bool is_link;
    bool is_broken;   /* リンク切れ（リンク先を stat できない） */
    off_t size;
    mode_t mode;
    /* 秒だけだと「同じ秒に起きた2回目の変更」を取りこぼすのでナノ秒まで持つ */
    struct timespec mtime;
    int score;        /* ファジー検索の一致スコア（検索中だけ意味を持つ。大きいほど良い） */
} FileEntry;

/* g のポップアップメニューの1項目 */
typedef struct {
    int key;
    const char *label;
} MenuItem;

typedef struct {
    char name[MAX_FILENAME];
    char path[MAX_PATH];
} Bookmark;

/* ---- グローバル状態 ---------------------------------------------------- */

static FileEntry entries[MAX_FILES];
static int entry_count = 0;
/* 絞り込み前の件数（".." を除く）。検索欄の "一致数/全体" に使う */
static int total_count = 0;
static int current_selection = 0;
static int scroll_offset = 0;
static char current_path[MAX_PATH];
static char filter_text[256] = "";
static SortMode current_sort = SORT_NAME;
/* 次のキー入力までフッターに表示するメッセージ。status_error なら赤で出す */
static char status_msg[512] = "";
static bool status_error = false;
/* 隠しファイル（. で始まる名前）を表示するか（. で切り替え） */
static bool show_hidden = true;

static Bookmark bookmarks[MAX_BOOKMARKS];
static int bookmark_count = 0;
/* マウス操作の有効/無効。無効にすると端末側の範囲選択・コピーが使える */
static bool mouse_enabled = true;
/* 自動再読み込み（既定 ON。a で切り替え）と、変更検出に使う現在ディレクトリの mtime */
static bool auto_reload = true;
static struct timespec dir_mtime = {0, 0};
/* 実際の確認間隔。遅いファイルシステムでは自動で伸びる */
static int auto_interval_ms = AUTO_RELOAD_MS;
/* 右ペインのプレビューを出すか（Ctrl-t で切り替え。狭い端末では自動で隠れる） */
static bool show_preview = true;
/* 現在のモードと、検索モード中に打っている途中の文字列（UTF-8 の途中のバイトを含みうる） */
static InputMode input_mode = MODE_NORMAL;
static char search_query[256] = "";
/* 入力途中のキー（カウント "12" やメニュー "g"）。ステータスラインの右に出す */
static char pending_keys[16] = "";
/* :q などで終了が要求された */
static bool quit_requested = false;
/* マークした項目（x / %）。絶対パスで持つので、フォルダを移動しても残る */
static char marks[MAX_MARKS][MAX_PATH];
static int mark_count = 0;
/* c / x で覚えた項目と、それが切り取り（移動）か。p で貼り付ける */
static char clip_paths[MAX_MARKS][MAX_PATH];
static int clip_count = 0;
static bool clip_cut = false;

/* ---- 表示の言葉 -------------------------------------------------------- */

/* 環境の言語が日本語なら日本語、ほかは英語で出す。画面に出す文は T(日本語, 英語) と並べて書く
   （書式の %d などは、両方で同じ種類・同じ順に。違えばコンパイラが警告する） */
static bool japanese = false;
#define T(ja, en) (japanese ? (ja) : (en))

static void init_language(void) {
    /* その言語がシステムに入っていなくても、UTF-8 の文字は正しく扱う */
    if (!setlocale(LC_ALL, "")) setlocale(LC_ALL, "C.UTF-8");
    static const char *const names[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    for (int i = 0; i < 3; i++) {
        const char *v = getenv(names[i]);
        if (v && v[0]) { japanese = strncmp(v, "ja", 2) == 0; return; }
    }
}

/* ---- 文字列ユーティリティ ---------------------------------------------- */

/* s の先頭1文字のバイト数を返し、*cols に表示カラム数を入れる。
   不正なバイト列と制御文字は 1 カラム扱い（UTF-8 を読む処理はすべてここを通す） */
static size_t next_char(const char *s, int *cols) {
    mbstate_t state;
    memset(&state, 0, sizeof(state));
    wchar_t wc;
    size_t n = mbrtowc(&wc, s, MB_CUR_MAX, &state);
    if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
        *cols = 1;
        return 1;
    }
    int w = wcwidth(wc);
    *cols = w < 0 ? 1 : w;
    return n;
}

/* UTF-8文字列の表示カラム数 */
static int str_cols(const char *s) {
    int cols = 0;
    while (*s) {
        int w;
        s += next_char(s, &w);
        cols += w;
    }
    return cols;
}

/* src を max_cols 表示カラム以内に切り詰めて dst に書き込む（dst_size でも打ち切る） */
static void utf8_truncate(const char *src, char *dst, size_t dst_size, int max_cols) {
    if (dst_size == 0) return;
    const char *p = src;
    int cols = 0;
    size_t bytes = 0;
    while (*p) {
        int w;
        size_t n = next_char(p, &w);
        if (cols + w > max_cols) break;
        if (bytes + n >= dst_size) break;
        memcpy(dst + bytes, p, n);
        p += n; bytes += n; cols += w;
    }
    dst[bytes] = '\0';
}

/* 直前の UTF-8 文字の開始位置を返す */
static int utf8_prev(const char *s, int i) {
    if (i <= 0) return 0;
    int j = i - 1;
    while (j > 0 && (s[j] & 0xC0) == 0x80) j--;
    return j;
}

/* 文字列をシングルクォートで囲み、内部のシングルクォートをエスケープする */
static void shell_escape(const char *src, char *dst, size_t dst_size) {
    size_t i = 0;
    if (dst_size < 3) { dst[0] = '\0'; return; }
    dst[i++] = '\'';
    for (const char *p = src; *p; p++) {
        if (*p == '\'') {
            if (i + 5 >= dst_size) break;
            dst[i++] = '\''; dst[i++] = '\\'; dst[i++] = '\''; dst[i++] = '\'';
        } else {
            if (i + 2 >= dst_size) break;
            dst[i++] = *p;
        }
    }
    dst[i++] = '\'';
    dst[i] = '\0';
}

/* $HOME からの相対パスを絶対パスに展開する */
static void home_path(char *buf, size_t buf_size, const char *rel) {
    const char *home = getenv("HOME");
    snprintf(buf, buf_size, "%s/%s", home ? home : ".", rel);
}

/* 表示用にホームディレクトリを ~ に縮める */
static void tilde_path(const char *path, char *out, size_t out_size) {
    const char *home = getenv("HOME");
    size_t n = home ? strlen(home) : 0;
    if (n > 1 && strncmp(path, home, n) == 0 && (path[n] == '/' || path[n] == '\0'))
        snprintf(out, out_size, "~%s", path + n);
    else
        snprintf(out, out_size, "%s", path);
}

/* 名前を max_cols に収める。収まらなければ末尾を "…" にする（suffix の "/" "@" は残す）。
   out の先頭のうち name をそのまま写したバイト数を返す（一致箇所の強調で使う） */
static size_t fit_name(const char *name, const char *suffix, char *out, size_t out_size, int max_cols) {
    int suffix_w = str_cols(suffix);
    if (str_cols(name) + suffix_w <= max_cols) {
        snprintf(out, out_size, "%s%s", name, suffix);
        return strlen(name);
    }
    char cut[MAX_FILENAME * 2];
    int keep = max_cols - suffix_w - 1;
    utf8_truncate(name, cut, sizeof(cut), keep > 0 ? keep : 0);
    snprintf(out, out_size, "%s…%s", cut, suffix);
    return strlen(cut);
}

/* ---- ファジー検索 ------------------------------------------------------ */

/* 1文字読んで小文字化した値を *wc に入れ、バイト数を返す。不正なバイトはそのバイト値で1バイト */
static size_t read_lower(const char *s, wint_t *wc) {
    mbstate_t state;
    memset(&state, 0, sizeof(state));
    wchar_t w;
    size_t n = mbrtowc(&w, s, MB_CUR_MAX, &state);
    if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
        *wc = (unsigned char)*s;
        return 1;
    }
    *wc = towlower((wint_t)w);
    return n;
}

/* 区切りの直後（単語の頭）か。先頭・記号の後・camelCase の大文字 */
static bool is_word_start(const char *name, int off, int prev_off) {
    if (off == 0) return true;
    unsigned char p = (unsigned char)name[prev_off], c = (unsigned char)name[off];
    if (p < 0x80 && !isalnum(p)) return true;
    return p < 0x80 && islower(p) && c < 0x80 && isupper(c);
}

/* query の各文字が name に順番どおり現れるか（大小文字無視のファジー一致）を調べ、スコアを返す。
   一致しなければ -1。matched を渡すと、一致した文字の先頭バイトに true を立てる
   （大きさ MAX_FILENAME）。連続した一致・単語の頭での一致・前寄りの一致ほど高い。
   最初の文字の出現位置ごとに前から貪欲に当て、一番良いものを採る（名前は 255 バイトまでなので十分速い） */
static int fuzzy_score(const char *name, const char *query, bool *matched) {
    if (matched) memset(matched, 0, MAX_FILENAME);
    if (!query[0]) return 0;

    wint_t nc[MAX_FILENAME], qc[MAX_FILENAME];
    int noff[MAX_FILENAME], n = 0, m = 0;
    for (int i = 0; name[i] && n < MAX_FILENAME; n++) { noff[n] = i; i += (int)read_lower(name + i, &nc[n]); }
    for (int i = 0; query[i] && m < MAX_FILENAME; m++) i += (int)read_lower(query + i, &qc[m]);
    if (m > n) return -1;

    int best = -1, best_pos[MAX_FILENAME], pos[MAX_FILENAME], tries = 0;
    /* 同じ文字だらけの名前で遅くならないよう、試す開始位置は 32 か所まで */
    for (int start = 0; start <= n - m && tries < 32; start++) {
        if (nc[start] != qc[0]) continue;
        tries++;
        pos[0] = start;
        int j = 1;
        for (int k = start + 1; k < n && j < m; k++)
            if (nc[k] == qc[j]) pos[j++] = k;
        if (j < m) break; /* ここで当たらなければ、より後ろから始めても当たらない */

        int score = 0;
        for (j = 0; j < m; j++) {
            score += 16;
            if (is_word_start(name, noff[pos[j]], pos[j] > 0 ? noff[pos[j] - 1] : 0)) score += 10;
            if (j > 0) {
                int gap = pos[j] - pos[j - 1] - 1;
                score += gap == 0 ? 12 : -(gap < 8 ? gap : 8);
            }
        }
        score -= pos[0] < 8 ? pos[0] : 8; /* 前の方で当たったものを優先 */
        if (score > best) { best = score; memcpy(best_pos, pos, sizeof(int) * (size_t)m); }
    }
    if (best >= 0 && matched)
        for (int j = 0; j < m; j++) matched[noff[best_pos[j]]] = true;
    return best;
}

/* ---- 画面ユーティリティ ------------------------------------------------ */

/* 一覧に使える行数（枠の上辺・検索欄・区切り線の3行と、枠の下辺・ステータスライン・コマンド行の3行を除く） */
static int visible_rows(void) {
    int rows = LINES - LIST_TOP - 3;
    return rows > 0 ? rows : 1;
}

/* ヘルプ・ブックマーク一覧の中身の行数（タイトル+区切り線 / 区切り線+フッターを除く） */
static int frame_rows(void) {
    int rows = LINES - 4;
    return rows > 0 ? rows : 1;
}

/* 右ペインにプレビューを出すか（設定が ON で、端末が十分広いとき） */
static bool preview_active(void) { return show_preview && COLS >= PREVIEW_MIN_COLS; }

/* 左ペイン（一覧の枠）の幅。プレビューがなければ全幅 */
static int list_width(void) { return preview_active() ? COLS / 2 : COLS; }

/* ---- 端末に直接描く画像 ----
   画像は ncurses を通さずに端末へ送るので、ncurses はそこを空白だと思っている。そのため、画面への出力は refresh() でなく
   show_screen() を使う。前の画像がもう要らなければ、その行を ncurses に書き直させて消す。
   枠やメニューは画像の上に重ねてよい（文字を書いた所の画像は消える）。画像を描き直すのは draw_ui() だけ */
typedef struct {
    bool on;
    char key[MAX_PATH + MAX_FILENAME + 64];     /* どの画像か（preview_key） */
    int y, x, rows, cols;                       /* 描いてよい範囲 */
    unsigned list;                              /* 左の一覧に見えているもの（list_hash） */
} PictureBox;
static PictureBox pic_want;     /* 今の画面に出したいもの（draw_preview が決める） */
static PictureBox pic_shown;    /* 端末に出ているもの */
static bool pic_touched;        /* 上に何か重なったかもしれない: 次の draw_ui() で描き直す */

static bool same_box(const PictureBox *a, const PictureBox *b) {
    return a->on == b->on && a->y == b->y && a->x == b->x && a->rows == b->rows && a->cols == b->cols &&
           strcmp(a->key, b->key) == 0;
}

/* 一覧が動くと、ncurses は端末の画面を送って済ませることがあり、そのとき画像も一緒にずれる。そのため、一覧に見えている
   ものが変わったときも、消して描き直す */
static void show_screen(void) {
    if (pic_shown.on && (!same_box(&pic_shown, &pic_want) || pic_shown.list != pic_want.list)) {
        int h = pic_shown.y + pic_shown.rows > LINES ? LINES - pic_shown.y : pic_shown.rows;
        if (h > 0) wredrawln(stdscr, pic_shown.y, h);
        pic_shown.on = false;
    }
    pic_touched = true;
    refresh();
}

/* 端末の画面が変わった（外部コマンドから戻った・窓の大きさが変わった）: 出ている画像はもうないとみなす */
static void forget_picture(void) {
    pic_shown.on = false;
    picture_ask_again();
}

/* 単調増加のミリ秒。ダブルクリック判定と自動再読み込みの計測に使う */
static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* (y, x) から width カラム以内に収めて表示する（右端での折り返しを防ぐ） */
static void mvaddstr_clip(int y, int x, int width, const char *s) {
    if (width > COLS - x - 1) width = COLS - x - 1;
    if (width <= 0) return;
    char buf[MAX_LINE];
    utf8_truncate(s, buf, sizeof(buf), width);
    mvaddstr(y, x, buf);
}

/* パスが長いときは先頭を "…" に置き換え、カレントディレクトリ側（末尾）を残す */
static void path_for_display(const char *path, char *out, size_t out_size, int max_cols) {
    if (max_cols < 1) { out[0] = '\0'; return; }
    int total = str_cols(path);
    if (total <= max_cols) {
        snprintf(out, out_size, "%s", path);
        return;
    }
    /* 先頭から文字単位で削り、"…" と合わせて max_cols に収まる位置を探す */
    const char *p = path;
    int cols = total;
    while (*p && cols > max_cols - 1) {
        int w;
        p += next_char(p, &w);
        cols -= w;
    }
    snprintf(out, out_size, "…%s", p);
}

/* 罫線は ACS（DEC の代替文字セット）ではなく UTF-8 の罫線文字 (U+2500..) をそのまま出す。
   ACS は端末の文字セット切り替えに頼るので、端末や terminfo によって崩れる */
#define BOX_H  L'─'
#define BOX_V  L'│'
#define BOX_TL L'┌'
#define BOX_TR L'┐'
#define BOX_BL L'└'
#define BOX_BR L'┘'
#define BOX_LT L'├'
#define BOX_RT L'┤'
#define BOX_SHADE L'░'

static cchar_t *wide_cell(wchar_t c) {
    static cchar_t cc;
    wchar_t s[2] = { c, L'\0' };
    setcchar(&cc, s, A_NORMAL, 0, NULL);
    return &cc;
}

static void put_wc(int y, int x, wchar_t c) { mvadd_wch(y, x, wide_cell(c)); }
static void hline_wc(int y, int x, wchar_t c, int n) { if (n > 0) mvhline_set(y, x, wide_cell(c), n); }
static void vline_wc(int y, int x, wchar_t c, int n) { if (n > 0) mvvline_set(y, x, wide_cell(c), n); }

/* (y, x) から高さ h・幅 w の枠を描く。title があれば上辺の左寄りに載せる（中は消さない） */
static void draw_box(int y, int x, int h, int w, const char *title) {
    if (h < 2 || w < 2) return;
    put_wc(y, x, BOX_TL);              hline_wc(y, x + 1, BOX_H, w - 2);
    put_wc(y, x + w - 1, BOX_TR);
    vline_wc(y + 1, x, BOX_V, h - 2);  vline_wc(y + 1, x + w - 1, BOX_V, h - 2);
    put_wc(y + h - 1, x, BOX_BL);      hline_wc(y + h - 1, x + 1, BOX_H, w - 2);
    put_wc(y + h - 1, x + w - 1, BOX_BR);
    if (title && title[0] && w > 6) {
        char t[MAX_LINE];
        snprintf(t, sizeof(t), " %s ", title);
        attron(A_BOLD);
        mvaddstr_clip(y, x + 1, w - 2, t);
        attroff(A_BOLD);
    }
}

static void vset_status(bool error, const char *fmt, va_list ap) {
    vsnprintf(status_msg, sizeof(status_msg), fmt, ap);
    status_error = error;
}

/* 次のキー入力までフッターに出すメッセージ（操作の結果） */
__attribute__((format(printf, 1, 2)))
static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vset_status(false, fmt, ap);
    va_end(ap);
}

/* 失敗の通知。set_status と同じ場所に赤で出す */
__attribute__((format(printf, 1, 2)))
static void set_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vset_status(true, fmt, ap);
    va_end(ap);
}

/* ncurses を一時解放して外部コマンドを実行する。終了コードが 0 なら true */
static bool run_command(const char *cmd, bool pause) {
    def_prog_mode();
    endwin();
    int ret = system(cmd);
    if (pause) {
        printf("\nPress Enter to return...");
        fflush(stdout);
        while (1) {
            int c = getchar();
            if (c == '\n' || c == EOF) break;
        }
    }
    reset_prog_mode();
    forget_picture();
    show_screen();
    return ret == 0;
}

/* 「コマンド + 引数1個」を組み立てて実行する。引数だけをエスケープする
   （command は自前の文字列なのでそのまま渡す） */
static bool run_with_arg(const char *command, const char *arg) {
    char escaped[ESCAPED_SIZE(MAX_PATH)], cmd[MAX_RUN_CMD];
    shell_escape(arg, escaped, sizeof(escaped));
    snprintf(cmd, sizeof(cmd), "%s %s", command, escaped);
    return run_command(cmd, false);
}

/* $HOME 配下のツール（mi・gt）に引数1個を渡して実行する。ツールが無い・Git リポジトリの外で gt を
   開いたなどで失敗したら、端末に出たメッセージは画面の復帰で消えるのでフッターで知らせる */
static void run_tool(const char *bin, const char *arg) {
    char escaped_bin[ESCAPED_SIZE(MAX_PATH)];
    shell_escape(bin, escaped_bin, sizeof(escaped_bin));
    if (!run_with_arg(escaped_bin, arg)) set_error(T("実行に失敗しました: %s", "Could not run %s"), bin);
}

/* ---- マウス ------------------------------------------------------------ */

/* マウス入力の購読を切り替える（無効時は端末の範囲選択・コピーができる） */
static void set_mouse(bool on) {
    mousemask(on ? MOUSE_EVENTS : 0, NULL);
    mouse_enabled = on;
}

/* ホイールイベントなら -1（上）/ +1（下）、それ以外は 0 */
static int wheel_dir(mmask_t bstate) {
    if (bstate & BUTTON4_PRESSED) return -1;
    if (bstate & WHEEL_DOWN) return 1;
    return 0;
}

/* 左クリック（押下） */
static bool is_left_click(mmask_t bstate) { return (bstate & BUTTON1_PRESSED) != 0; }

/* 右クリック（= 戻る / キャンセル） */
static bool is_right_click(mmask_t bstate) { return (bstate & BUTTON3_PRESSED) != 0; }

/* 同じ行を DOUBLE_CLICK_MS 以内に2回押したらダブルクリック。
   ncurses の合成（BUTTON1_DOUBLE_CLICKED）は毎クリック mouseinterval ぶん待たされるので、
   押下イベントを即座に処理したうえで、2回目かどうかは自前で判定する */
static bool is_double_click(int idx) {
    static long last_ms = 0;
    static int last_idx = -1;
    long t = now_ms();
    bool dbl = (idx == last_idx && t - last_ms <= DOUBLE_CLICK_MS);
    /* 成立したら状態を捨てる（3クリック目を2回目扱いしない） */
    last_ms = dbl ? 0 : t;
    last_idx = dbl ? -1 : idx;
    return dbl;
}

/* ---- キー入力と確認 ---------------------------------------------------- */

/* キー操作用の1キー読み込み。IME が全角のまま送ってきた英数記号（ｙ・ｑ・／ など）と
   全角スペースを半角に読み替える。それ以外の非 ASCII 文字は 0（どのキーにも当たらない）。
   文字列入力の input_string() は全角をそのまま入れたいので getch() のまま */
static int read_key(void) {
    wint_t wc;
    int r = get_wch(&wc);
    if (r == ERR) return ERR;
    if (r == KEY_CODE_YES) return (int)wc;          /* 矢印・F キー・KEY_MOUSE など */
    if (wc >= 0xFF01 && wc <= 0xFF5E) return (int)(wc - 0xFEE0);
    if (wc == 0x3000) return ' ';
    /* KEY_* の値（257〜）と衝突しないよう、未対応の文字は捨てる */
    return wc < 0x80 ? (int)wc : 0;
}

/* 画面中央のモーダルで選択肢から1つ選ばせ、選ばれたキー（小文字）を返す。
   keys[i] のキー（全角も可）か labels[i] のクリックで選ぶ。Enter は def、ESC・q・右クリックは cancel。
   それ以外のキーは無視して待ち続ける（誤打で閉じないように）。info は本文の下に薄く出す補足（NULL 終わり）。
   backdrop は端末サイズが変わったときに背景を描き直す関数（NULL なら背景は消すだけ） */
static int choose(void (*backdrop)(void), const char *msg, const char *const info[],
                  const char *const labels[], const int keys[], int n, int def, int cancel) {
    int ninfo = 0;
    while (info && info[ninfo]) ninfo++;
    while (1) {
        /* 枠の内側は左右1桁ずつ余白。長いファイル名は枠内で切る */
        int buttons_w = 0;
        for (int i = 0; i < n; i++) buttons_w += str_cols(labels[i]) + (i ? 3 : 0);
        int w = str_cols(msg);
        for (int i = 0; i < ninfo; i++) if (str_cols(info[i]) > w) w = str_cols(info[i]);
        if (buttons_w > w) w = buttons_w;
        w += 4;
        if (w < 20) w = 20;
        if (w > COLS - 2) w = COLS - 2;
        if (w < 4) w = 4;
        int h = 5 + ninfo, y = (LINES - h) / 2, x = (COLS - w) / 2;
        if (y < 0) y = 0;
        if (x < 0) x = 0;
        int inner = w - 4, by = y + h - 2;
        int bx = x + (w - buttons_w) / 2;
        if (bx < x + 2) bx = x + 2;

        for (int r = 1; r < h - 1; r++) mvhline(y + r, x + 1, ' ', w - 2);
        draw_box(y, x, h, w, NULL);
        attron(A_BOLD);
        mvaddstr_clip(y + 1, x + 2, inner, msg);
        attroff(A_BOLD);
        attron(A_DIM);
        for (int i = 0; i < ninfo; i++) mvaddstr_clip(y + 2 + i, x + 2, inner, info[i]);
        attroff(A_DIM);
        int button_x[16];
        for (int i = 0, cx = bx; i < n && i < 16; i++) {
            button_x[i] = cx;
            if (keys[i] == def) attron(A_REVERSE); /* Enter で選ばれるもの */
            mvaddstr_clip(by, cx, x + w - 2 - cx, labels[i]);
            if (keys[i] == def) attroff(A_REVERSE);
            cx += str_cols(labels[i]) + 3;
        }
        show_screen();

        int ch = read_key();
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        for (int i = 0; i < n; i++) if (ch == keys[i]) return ch;
        if (ch == '\n' || ch == KEY_ENTER) return def;
        if (ch == 27 || ch == 'q') return cancel;
        if (ch == KEY_RESIZE) { /* 背景を描き直してから、新しい中央に枠を置き直す */
            forget_picture();
            if (backdrop) backdrop(); else { erase(); pic_want.on = false; }
            continue;
        }
        if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) != OK) continue;
            if (is_right_click(ev.bstate)) return cancel;
            if (!is_left_click(ev.bstate) || ev.y != by) continue;
            for (int i = 0; i < n && i < 16; i++)
                if (ev.x >= button_x[i] && ev.x < button_x[i] + str_cols(labels[i])) return keys[i];
        }
    }
}

/* はい／いいえの確認。y（全角ｙも可）か [Y]es クリックで true、n・ESC・q・Enter・右クリックで false */
__attribute__((format(printf, 2, 3)))
static bool confirm(void (*backdrop)(void), const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    static const char *const labels[] = {"[Y]es", "[N]o"};
    static const int keys[] = {'y', 'n'};
    return choose(backdrop, msg, NULL, labels, keys, 2, 'n', 'n') == 'y';
}

/* ---- 入力フォーム ------------------------------------------------------ */

/* コマンド行（最下行）に入力中の文字列を描き、カーソルを末尾に置く */
static void draw_input(const char *prompt, const char *buf, const char *hint) {
    int hint_w = str_cols(hint);
    /* 毎回行全体を描き直す（部分消去より単純で、全角文字でもずれない） */
    move(LINES - 1, 0);
    clrtoeol();
    mvaddstr_clip(LINES - 1, 0, COLS, prompt);
    int px = str_cols(prompt);
    /* 右端に操作ヒント。入力が伸びて重なりそうなら消す */
    int field_w = COLS - px;
    if (px + str_cols(buf) + 2 < COLS - hint_w - 1) {
        attron(A_DIM);
        mvaddstr_clip(LINES - 1, COLS - hint_w - 1, hint_w, hint);
        attroff(A_DIM);
        field_w = COLS - hint_w - 1 - px;
    }
    mvaddstr_clip(LINES - 1, px, field_w, buf);
    int cx = px + str_cols(buf);
    if (cx > COLS - 1) cx = COLS - 1;
    move(LINES - 1, cx);
}

/* 入力中の文字列に1キーを反映する。変わったら true */
static bool edit_input(char *buf, int max_len, int ch) {
    int i = (int)strlen(buf);
    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        if (i == 0) return false;
        buf[utf8_prev(buf, i)] = '\0';
        return true;
    }
    if (ch < 32 || ch >= 256 || i >= max_len - 1) return false;
    /* UTF-8 はバイト単位で届くので 255 まで受け付ける */
    buf[i] = (char)ch;
    buf[i + 1] = '\0';
    return true;
}

/* コマンド行での行入力。ESC で false（キャンセル）、Enter で true（確定）を返す。
   打つたびに絞り込むファジー検索は search_mode()、履歴の出る ! は input_command() が自前のループで行う */
static bool input_string(const char *prompt, char *buf, int max_len, const char *default_val) {
    snprintf(buf, max_len, "%s", default_val ? default_val : "");
    curs_set(1);
    bool ok = false;
    while (1) {
        draw_input(prompt, buf, T(" Enter:確定 ESC:取消 ", " Enter:OK ESC:Cancel "));
        show_screen();
        int ch = getch();
        if (ch == 27) break;
        if (ch == '\n' || ch == KEY_ENTER) { ok = true; break; }
        edit_input(buf, max_len, ch);
    }
    curs_set(0);
    return ok;
}

/* ---- ブックマーク ------------------------------------------------------ */

/* mkdir -p 相当。~/.local や ~/.local/share が無い環境でも作れるようにする */
static bool ensure_data_dir(void) {
    char dir[MAX_PATH];
    home_path(dir, sizeof(dir), DATA_DIR);
    for (char *p = dir + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(dir, 0755);
        *p = '/';
    }
    struct stat st;
    return (mkdir(dir, 0755) == 0) || (stat(dir, &st) == 0 && S_ISDIR(st.st_mode));
}

/* 前の名前のフォルダが残っていて、新しいものがまだなければ、丸ごと移す（ブックマークと前回の場所を引き継ぐ） */
static void take_over_old_data(void) {
    char old_dir[MAX_PATH], new_dir[MAX_PATH];
    struct stat st;
    home_path(old_dir, sizeof(old_dir), OLD_DATA_DIR);
    home_path(new_dir, sizeof(new_dir), DATA_DIR);
    if (stat(new_dir, &st) != 0 && stat(old_dir, &st) == 0) rename(old_dir, new_dir);
}

static void load_bookmarks(void) {
    char path[MAX_PATH];
    home_path(path, sizeof(path), BOOKMARK_FILE);
    bookmark_count = 0;   /* ファイルが消されたときも一覧を空にする */
    FILE *f = fopen(path, "r");
    if (!f) return;
    /* 1行 = 名前<TAB>パス。タブのない行は読み飛ばす */
    char line[MAX_PATH + MAX_FILENAME];
    while (bookmark_count < MAX_BOOKMARKS && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab || tab == line || tab[1] == '\0') continue;
        *tab = '\0';
        /* 収まらない行は壊れているとみなして捨てる */
        if (strlen(line) >= MAX_FILENAME || strlen(tab + 1) >= MAX_PATH) continue;
        strcpy(bookmarks[bookmark_count].name, line);
        strcpy(bookmarks[bookmark_count].path, tab + 1);
        bookmark_count++;
    }
    fclose(f);
}

static bool save_bookmarks(void) {
    char path[MAX_PATH];
    home_path(path, sizeof(path), BOOKMARK_FILE);
    FILE *f = ensure_data_dir() ? fopen(path, "w") : NULL;
    if (!f) return false;
    for (int i = 0; i < bookmark_count; i++)
        fprintf(f, "%s\t%s\n", bookmarks[i].name, bookmarks[i].path);
    fclose(f);
    return true;
}

/* ---- コマンドの履歴 ---------------------------------------------------- */

static char *history[MAX_HISTORY];   /* 古い順 */
static int history_count = 0;

/* ファイルから読み直す（ほかの窓の fd が足したものも入る） */
static void load_history(void) {
    char path[MAX_PATH], line[MAX_CMD];
    while (history_count > 0) free(history[--history_count]);
    home_path(path, sizeof(path), HISTORY_FILE);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (history_count < MAX_HISTORY && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = '\0';
        if (line[0] && (history[history_count] = strdup(line))) history_count++;
    }
    fclose(f);
}

/* 実行したコマンドをいちばん新しいものとして覚える（同じものは1つだけ）。
   空白で始まるものは残さない（bash の ignorespace と同じ）。書けなくても実行の邪魔はしない */
static void add_history(const char *cmd) {
    if (cmd[0] == '\0' || cmd[0] == ' ') return;
    load_history();
    int old = 0;
    while (old < history_count && strcmp(history[old], cmd) != 0) old++;
    if (old == history_count && history_count == MAX_HISTORY) old = 0;   /* いっぱいなら一番古いもの */
    if (old < history_count) {
        free(history[old]);
        memmove(&history[old], &history[old + 1], (size_t)(history_count - old - 1) * sizeof(history[0]));
        history_count--;
    }
    if ((history[history_count] = strdup(cmd))) history_count++;
    char path[MAX_PATH];
    home_path(path, sizeof(path), HISTORY_FILE);
    FILE *f = ensure_data_dir() ? fopen(path, "w") : NULL;
    if (!f) return;
    for (int i = 0; i < history_count; i++) fprintf(f, "%s\n", history[i]);
    fclose(f);
}

/* ---- ディレクトリ読み込み ---------------------------------------------- */

static bool is_parent(const FileEntry *e) { return strcmp(e->name, "..") == 0; }

/* 更新時刻が同じか。秒だけの比較では同じ秒内の変更を見逃すのでナノ秒まで見る */
static bool same_time(struct timespec a, struct timespec b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static int compare_entries(const void *a, const void *b) {
    const FileEntry *ea = (const FileEntry *)a;
    const FileEntry *eb = (const FileEntry *)b;
    /* ".." は常に先頭 */
    if (is_parent(ea) != is_parent(eb)) return is_parent(ea) ? -1 : 1;
    /* 検索中は一致スコア順。同点なら短い名前を先に */
    if (filter_text[0]) {
        if (ea->score != eb->score) return ea->score > eb->score ? -1 : 1;
        size_t la = strlen(ea->name), lb = strlen(eb->name);
        if (la != lb) return la < lb ? -1 : 1;
    }
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    if (current_sort == SORT_SIZE && ea->size != eb->size)
        return ea->size > eb->size ? -1 : 1;
    if (current_sort == SORT_TIME && !same_time(ea->mtime, eb->mtime))
        return (ea->mtime.tv_sec != eb->mtime.tv_sec)
                   ? (ea->mtime.tv_sec  > eb->mtime.tv_sec  ? -1 : 1)
                   : (ea->mtime.tv_nsec > eb->mtime.tv_nsec ? -1 : 1);
    return strcmp(ea->name, eb->name);
}

/* 選択位置を [0, count) に、スクロール位置を「選択が見える範囲」に収める。
   一覧画面・ブックマーク一覧の両方がこれを使う（rows はそれぞれの表示行数） */
static void clamp_list(int *sel, int *scroll, int count, int rows) {
    if (*sel >= count) *sel = count - 1;
    if (*sel < 0) *sel = 0;
    if (*sel < *scroll) *scroll = *sel;
    if (*sel >= *scroll + rows) *scroll = *sel - rows + 1;
    if (*scroll > count - rows) *scroll = count - rows;
    if (*scroll < 0) *scroll = 0;
}

/* カーソルとスクロール位置を entry_count / 画面サイズに収める */
static void clamp_view(void) {
    clamp_list(&current_selection, &scroll_offset, entry_count, visible_rows());
}

/* ホイール・ページ送り用。カーソルとビューを同じ量だけ動かすので、カーソルの画面上の行が変わらない。
   スクロールしきった先ではカーソルだけが進む。j/k と違い端で回り込まない
   （範囲外の値は clamp_view() が丸める） */
static void wheel_move(int delta) {
    if (entry_count <= 0) return;
    current_selection += delta;
    scroll_offset += delta;
    clamp_view();
}

/* 現在のディレクトリ（= cwd = current_path）を読み直す。
   エントリ名は cwd 相対なので、パスを組み立てる必要はない */
static void load_entries(void) {
    DIR *dir = opendir(".");
    if (!dir) {
        set_error(T("ディレクトリを読めません: %s", "Cannot read the folder: %s"), current_path);
        return;
    }
    entry_count = 0;
    total_count = 0;
    bool truncated = false;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0) continue;
        bool parent = strcmp(entry->d_name, "..") == 0;
        if (!show_hidden && entry->d_name[0] == '.' && !parent) continue;
        if (!parent) total_count++;
        /* ".." はフィルターに関わらず常に表示する */
        int score = parent ? 0 : fuzzy_score(entry->d_name, filter_text, NULL);
        if (score < 0) continue;
        /* 上限を超えた分は読まずに数えるだけ（"一致数/全体" の全体を正しく出す） */
        if (entry_count >= MAX_FILES) { truncated = true; continue; }

        FileEntry *e = &entries[entry_count];
        snprintf(e->name, MAX_FILENAME, "%s", entry->d_name);
        e->score = score;

        struct stat lst, st;
        e->is_link = (lstat(e->name, &lst) == 0 && S_ISLNK(lst.st_mode));
        /* 属性はリンク先を辿って取得する（リンク切れなら 0 埋め） */
        e->is_broken = false;
        if (stat(e->name, &st) == 0) {
            e->is_dir = S_ISDIR(st.st_mode);
            e->size   = st.st_size;
            e->mode   = st.st_mode;
            e->mtime  = st.st_mtim;
        } else {
            e->is_broken = e->is_link;
            e->is_dir = false; e->size = 0; e->mode = 0;
            e->mtime.tv_sec = 0; e->mtime.tv_nsec = 0;
        }
        entry_count++;
    }
    closedir(dir);
    /* 上限で打ち切ったことを黙って隠さない */
    if (truncated)
        set_status(T("表示は %d 件までです（この先は省略しました）", "Only the first %d items are shown"), MAX_FILES);
    /* 自動再読み込みの基準。フィルターで件数が変わっても mtime は同じなので影響しない */
    struct stat dst;
    if (stat(".", &dst) == 0) dir_mtime = dst.st_mtim;
    else { dir_mtime.tv_sec = 0; dir_mtime.tv_nsec = 0; }
    qsort(entries, entry_count, sizeof(FileEntry), compare_entries);
    clamp_view();
}

/* cwd を移して current_path・カーソル・フィルターを揃える（読み込みはしない）。
   起動時のように「移動だけしておいて読み込みは1回にまとめたい」場合に使う */
static bool set_current_dir(const char *path) {
    if (chdir(path) != 0) {
        set_error(T("移動できません: %s", "Cannot open the folder: %s"), path);
        return false;
    }
    if (getcwd(current_path, sizeof(current_path)) == NULL)
        snprintf(current_path, sizeof(current_path), "%s", path);
    filter_text[0] = '\0';
    current_selection = 0;
    scroll_offset = 0;
    auto_interval_ms = AUTO_RELOAD_MS; /* 別のマウントに移ったかもしれないので測り直す */
    return true;
}

/* ディレクトリ移動。成功したらカーソル・フィルターをリセットして読み直す */
static bool change_dir(const char *path) {
    if (!set_current_dir(path)) return false;
    load_entries();
    return true;
}

/* 選択中のエントリ。一覧が空なら NULL */
static FileEntry *selected(void) {
    if (entry_count <= 0 || current_selection < 0 || current_selection >= entry_count)
        return NULL;
    return &entries[current_selection];
}

/* 選択中のファイル名をシェル用にエスケープする。選択がなければ false */
static bool selected_escaped(char *dst, size_t dst_size) {
    FileEntry *e = selected();
    if (!e) { set_error(T("ファイルが選択されていません", "No file is selected")); return false; }
    shell_escape(e->name, dst, dst_size);
    return true;
}

/* name の行にカーソルを合わせる。見つからなければ何もせず false */
static bool select_name(const char *name) {
    for (int i = 0; name[0] && i < entry_count; i++) {
        if (strcmp(entries[i].name, name) == 0) { current_selection = i; clamp_view(); return true; }
    }
    return false;
}

/* 読み直して name の行にカーソルを合わせる（見つからなければ位置を維持）。
   スクロール位置も保つので、行が増減してもカーソルが別のファイルに飛ばない */
static void reload_select(const char *name) {
    char wanted[MAX_FILENAME];
    snprintf(wanted, sizeof(wanted), "%s", name); /* entries[] は読み直しで壊れるので控える */
    int offset = scroll_offset;

    load_entries();
    select_name(wanted);
    scroll_offset = offset;
    clamp_view();
}

/* 選択中の項目にカーソルを残したまま読み直す */
static void reload_entries(void) {
    FileEntry *e = selected();
    reload_select(e ? e->name : "");
}

/* カーソルを delta 行動かす。端では反対側へ回り込む（ホイールの wheel_move は回り込まない） */
static void move_cursor(int delta) {
    if (entry_count <= 0) return;
    current_selection = (current_selection + delta + entry_count) % entry_count;
    clamp_view();
}

/* カーソルを idx に置く（範囲外は端に丸める）。ページ送り・先頭/末尾へのジャンプ用で、回り込まない */
static void jump_cursor(int idx) {
    current_selection = idx;
    clamp_view();
}

/* 親ディレクトリへ。今いたフォルダの行にカーソルを合わせる（戻ってすぐ隣へ入り直せる） */
static void go_parent(void) {
    char came_from[MAX_PATH];
    const char *slash = strrchr(current_path, '/');
    snprintf(came_from, sizeof(came_from), "%s", slash ? slash + 1 : "");
    if (!change_dir("..")) return;
    select_name(came_from);
}

/* フィルター（ファジー検索の文字列）を設定して読み直す。
   検索中は一番よく一致した項目（".." の次）に、解除したときはそれまで選んでいた項目にカーソルを置く */
static void set_filter(const char *text) {
    char was[MAX_FILENAME] = "";
    FileEntry *e = selected();
    if (e) snprintf(was, sizeof(was), "%s", e->name);
    snprintf(filter_text, sizeof(filter_text), "%s", text);
    current_selection = 0;
    scroll_offset = 0;
    load_entries();
    if (!filter_text[0]) select_name(was);
    else if (entry_count > 1 && is_parent(&entries[0])) jump_cursor(1);
}

/* 並び順を変えて読み直す。カーソルは同じファイルに残る */
static void set_sort(SortMode mode) {
    current_sort = mode;
    reload_entries();
}

/* 表示中のフォルダ自体が他所から削除・リネームされていないか調べ、必要なら追従する。
   プロセスの cwd は inode を掴んだままなので getcwd() の結果で判別できる:
     - current_path と違うパスが返る → フォルダ（か親）がリネーム・移動された
     - ENOENT で失敗する            → フォルダごと削除された
   追従したら true。 */
static bool sync_cwd(void) {
    char cwd[MAX_PATH];
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
        if (strcmp(cwd, current_path) == 0) return false;
        snprintf(current_path, sizeof(current_path), "%s", cwd);
        set_status(T("フォルダの場所が変わりました: %s", "This folder has moved: %s"), current_path);
        return true;
    }
    if (errno != ENOENT) return false; /* 権限などの一時的な失敗は触らない */

    /* 削除された。たどれる一番近い親へ退避する */
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s", current_path);
    for (;;) {
        char *slash = strrchr(path, '/');
        if (slash == NULL || slash == path) snprintf(path, sizeof(path), "/");
        else *slash = '\0';
        if (chdir(path) == 0) break;
        if (strcmp(path, "/") == 0) return false; /* ルートにも行けないなら諦める */
    }
    change_dir(path);   /* cwd・current_path・カーソル・フィルターをまとめて揃え直す */
    set_status(T("表示中のフォルダが削除されました → %s", "The folder was deleted; now in %s"), path);
    return true;
}

/* 前回の読み込みから中身が変わったか。
   追加・削除はディレクトリの mtime で、内容の更新は「表示中の行だけ」stat して見る
   （毎秒 全件 stat すると件数が多いディレクトリで重い） */
static bool dir_changed(void) {
    struct stat st;
    /* パス文字列ではなく cwd（表示中の inode）を見る。リネームされていても同じ場所を指す */
    if (stat(".", &st) != 0) return false;
    if (!same_time(st.st_mtim, dir_mtime)) return true;

    int last = scroll_offset + visible_rows();
    if (last > entry_count) last = entry_count;
    for (int i = scroll_offset; i < last; i++) {
        /* ".." は親の変更で毎回引っかかるので見ない */
        if (is_parent(&entries[i])) continue;
        /* stat に失敗する行（リンク切れなど）は無視。消えたなら mtime 側で分かる */
        if (stat(entries[i].name, &st) != 0) continue;
        if (!same_time(st.st_mtim, entries[i].mtime) || st.st_size != entries[i].size) return true;
    }
    return false;
}

/* ---- マーク ------------------------------------------------------------ */

/* cwd にある name の絶対パス */
static void entry_path(const char *name, char *out, size_t out_size) {
    snprintf(out, out_size, "%s/%s", strcmp(current_path, "/") == 0 ? "" : current_path, name);
}

static int mark_index(const char *path) {
    for (int i = 0; i < mark_count; i++)
        if (strcmp(marks[i], path) == 0) return i;
    return -1;
}

static bool is_marked(const FileEntry *e) {
    if (mark_count == 0 || is_parent(e)) return false;
    char path[MAX_PATH];
    entry_path(e->name, path, sizeof(path));
    return mark_index(path) >= 0;
}

/* e のマークを付ける (on) / 外す。付けられなければ false（上限） */
static bool set_mark(const FileEntry *e, bool on) {
    char path[MAX_PATH];
    entry_path(e->name, path, sizeof(path));
    int i = mark_index(path);
    if (on && i < 0) {
        if (mark_count >= MAX_MARKS) return false;
        snprintf(marks[mark_count++], MAX_PATH, "%s", path);
    } else if (!on && i >= 0) {
        memmove(marks[i], marks[i + 1], (size_t)(mark_count - i - 1) * MAX_PATH);
        mark_count--;
    }
    return true;
}

/* 消えた・動いた項目のマークを捨てる（削除・貼り付けの後に呼ぶ） */
static void prune_marks(void) {
    int n = 0;
    struct stat st;
    for (int i = 0; i < mark_count; i++)
        if (lstat(marks[i], &st) == 0) {
            if (n != i) memcpy(marks[n], marks[i], MAX_PATH);
            n++;
        }
    mark_count = n;
}

/* 操作の対象: マークがあればマークした全部、なければ選択中の項目（".." は除く）。
   paths に絶対パスを入れて件数を返す。0 件なら理由を set_error する */
static int target_paths(char (*paths)[MAX_PATH]) {
    if (mark_count > 0) {
        memcpy(paths, marks, (size_t)mark_count * MAX_PATH);
        return mark_count;
    }
    FileEntry *e = selected();
    if (!e || is_parent(e)) { set_error(T("対象がありません（Space でマーク、または項目を選択）",
            "Nothing to work on (select an item, or mark some with Space)")); return 0; }
    entry_path(e->name, paths[0], MAX_PATH);
    return 1;
}

/* path が cwd にあるなら名前だけ、そうでなければ絶対パスを返す（%f の展開・メッセージ用） */
static const char *short_path(const char *path) {
    size_t n = strlen(current_path);
    if (strcmp(current_path, "/") == 0) n = 0;
    if (strncmp(path, current_path, n) == 0 && path[n] == '/' && !strchr(path + n + 1, '/'))
        return path + n + 1;
    return path;
}

/* ---- 表示フォーマット --------------------------------------------------- */

static void format_size(off_t size, char *buf, size_t buf_size) {
    const char *units[] = {"B", "K", "M", "G", "T"};
    int i = 0;
    double d = (double)size;
    while (d >= 1024 && i < 4) { d /= 1024; i++; }
    if (i == 0) snprintf(buf, buf_size, "%ld%s", (long)size, units[i]);
    else        snprintf(buf, buf_size, "%.1f%s", d, units[i]);
}

/* "drwxr-xr-x" 形式。11バイト以上のバッファが必要 */
static void format_mode(const FileEntry *e, char *buf) {
    const char *chars = "rwxrwxrwx";
    buf[0] = e->is_link ? 'l' : (S_ISDIR(e->mode) ? 'd' : '-');
    for (int i = 0; i < 9; i++)
        buf[i + 1] = (e->mode & (1 << (8 - i))) ? chars[i] : '-';
    buf[10] = '\0';
}

/* "YYYY-MM-DD HH:MM" 形式。17バイト以上のバッファが必要 */
static void format_time(time_t mtime, char *buf, size_t buf_size) {
    struct tm *tm_info = localtime(&mtime);
    if (!tm_info) { snprintf(buf, buf_size, "%-16s", "-"); return; }
    strftime(buf, buf_size, "%Y-%m-%d %H:%M", tm_info);
}

/* ---- ヘルプ ------------------------------------------------------------ */

/* ヘルプ・ブックマーク一覧の共通の枠: タイトル + 区切り線 / 区切り線 + フッター。
   中身は 2 行目から LINES - 3 行目まで（frame_rows() 行） */
static void draw_frame(const char *title, const char *footer) {
    pic_want.on = false;
    erase();
    attron(A_BOLD);
    mvaddstr_clip(0, 1, COLS - 1, title);
    attroff(A_BOLD);
    hline_wc(1, 0, BOX_H, COLS);
    hline_wc(LINES - 2, 0, BOX_H, COLS);
    mvaddstr_clip(LINES - 1, 1, COLS - 1, footer);
}

static void show_help(void) {
    static const char *const ja[] = {
        "",
        "  ノーマルモード (NOR) の移動",
        "    j / k / ↓ / ↑     : 下 / 上へ（端で反対側へ回り込み。5j のように回数を付けられる）",
        "    l / Enter / →     : ディレクトリに入る / ファイルを less で開く",
        "    h / Backspace / ← : 親ディレクトリへ（今いたフォルダにカーソルを合わせる）",
        "    Ctrl-d / Ctrl-u   : 半画面 下 / 上へ",
        "    Ctrl-f / Ctrl-b   : 1画面 下 / 上へ（PgDn / PgUp も同じ）",
        "    Home / End        : 先頭 / 末尾へ",
        "",
        "  マーク（複数選択）",
        "    Space             : マークを付け外しして1つ下へ（3 Space で3つ。名前の左に * が付く）",
        "    %                 : 表示中の項目を全部マーク（絞り込み中なら一致したものだけ。もう一度で全部外す）",
        "    ESC               : マークを解除（絞り込み中なら先に絞り込みを解除）",
        "    マークはフォルダを移動しても残る。c / x / d / y と %f はマークした全部が対象",
        "",
        "  g（Goto メニュー）",
        "    gg / ge           : 先頭 / 末尾へ",
        "    gt / gc / gb      : 画面の上端 / 中央 / 下端へ",
        "    gh / g/           : ホーム (~) / ルート (/) へ",
        "    gr                : gt で開く（.. を選んでいれば いまのフォルダで開く）",
        "",
        "  ファイル操作（1キーで実行）",
        "    c / x             : コピー / 切り取り（マークがあればマーク全部。なければ選択中の項目）",
        "    p                 : 貼り付け。同じ名前があれば1件ずつ聞く（O:上書き S:飛ばす A:残りも全部上書き",
        "                        N:残りは全部飛ばす C:中止）。同じ場所へのコピーは _copy 付きの名前",
        "                        コピー・移動・削除の間は進み具合が出て、ESC で中止できる",
        "    r / d             : 名前変更 / 削除（ディレクトリは再帰削除・要確認）",
        "    !                 : シェルコマンド（%f は選択中のファイル名に展開。↑↓ で履歴）",
        "    y                 : 選択中のパスをクリップボードへコピー（端末の OSC 52）",
        "    e                 : mi で開く",
        "    b / B             : ブックマーク一覧 / 現在のディレクトリを登録",
        "    f                 : ファイル検索（/ と同じ）",
        "",
        "  表示",
        "    n / s / t         : ソート（名前 / サイズ / 更新日時）",
        "    . / v             : 隠しファイル / プレビュー の表示切り替え（v は Ctrl-t と同じ）",
        "    R                 : 再読み込み（カーソル位置は保たれる。Ctrl-R / F5 も同じ）",
        "    a / m             : 自動再読み込み / マウス の切り替え",
        "",
        "  ファジー検索（/ で入る。モード表示が INS になる）",
        "    文字を打つ        : 打つたびに絞り込み、一致の良い順に並べる（例: mc で main.c）",
        "    ↓ / ↑ / Tab       : 候補を移動（Ctrl-n / Ctrl-p / Shift-Tab も可）",
        "    Ctrl-u / Ctrl-w   : 検索文字列を全部消す / 1語消す",
        "    Enter             : 開く（フォルダなら入って検索を続ける。ファイルなら less で開く）",
        "    Ctrl-f            : 開かずに、絞り込んだままノーマルモードへ（d で削除・r で名前変更…）",
        "    Ctrl-t            : プレビューの表示切り替え",
        "    ESC               : 検索を取り消して元に戻す",
        "    ノーマルモードの ESC : 絞り込み解除 → マーク解除 → 終了 の順",
        "",
        "  その他のキー",
        "    :                 : コマンド入力（下記）",
        "    Ctrl-t            : プレビューの表示 / 非表示",
        "    Ctrl-R / F5       : 再読み込み",
        "    F1 / ?            : このヘルプ",
        "    q                 : 終了",
        "",
        "  コマンド（: の後に入力して Enter）",
        "    :q  :quit         : 終了",
        "    :cd [パス]        : 移動（省略でホーム。~ も使える）",
        "    :sh コマンド  :!コマンド : シェルコマンドを実行（%f は選択中のファイル名）",
        "    :mkdir 名前       : ディレクトリを作る",
        "    :touch 名前       : 空のファイルを作る（あれば更新日時だけ変える）",
        "    :rename 名前  :mv : 名前変更（省略すると入力欄を出す）",
        "    :delete  :rm      : 削除（要確認）",
        "    :e [ファイル]     : mi で開く（省略で選択中のファイル）",
        "    :yank             : 選択中のパスをクリップボードへコピー",
        "    :copy  :cut  :paste : コピー / 切り取り / 貼り付け",
        "    :sort name|size|time : 並び順",
        "    :bookmark [名前]  : ブックマークに追加   :bookmarks : 一覧",
        "    :reload  :hidden  :preview  :auto  :mouse  :help",
        "",
        "  自動再読み込み（既定 ON・ステータスラインに Auto）",
        "    1秒ごとに変更を確認する（遅い場所では間隔を自動で伸ばす）",
        "    フォルダ自体の削除・リネームにも追従する",
        "",
        "  マウス",
        "    クリック          : カーソルをその行へ移動",
        "    ダブルクリック    : 開く（Enter と同じ）",
        "    右クリック        : 親ディレクトリへ / ヘルプ・ブックマーク・メニューを閉じる",
        "    ホイール          : カーソルを3行分移動（一覧も一緒にスクロール）",
        "",
        "  ブックマーク一覧（b）",
        "    Enter:移動  d:削除  E:mi で編集  q/ESC:閉じる",
        "",
        "  起動オプション",
        "    fd                : カレントディレクトリで開く",
        "    fd /path          : 指定ディレクトリで開く",
        "    fd !              : 前回終了時のディレクトリで開く",
    };
    static const char *const en[] = {
        "",
        "  Moving around (normal mode, NOR)",
        "    j / k / ↓ / ↑     : Down / up (wraps at the ends; 5j moves 5)",
        "    l / Enter / →     : Enter a folder / view a file with less",
        "    h / Backspace / ← : Parent folder (the cursor stays on the folder you left)",
        "    Ctrl-d / Ctrl-u   : Half a screen down / up",
        "    Ctrl-f / Ctrl-b   : One screen down / up (also PgDn / PgUp)",
        "    Home / End        : Top / bottom",
        "",
        "  Marks (working on several items)",
        "    Space             : Mark (*) or unmark, then go down (3 Space marks 3)",
        "    %                 : Mark everything in the list; again to unmark",
        "    ESC               : Clear the marks (when narrowed, that is cleared first)",
        "    Marks stay when you change folders. c x d y and %f work on all of them",
        "",
        "  g (Goto menu)",
        "    gg / ge           : Top / bottom",
        "    gt / gc / gb      : Top / middle / bottom of the screen",
        "    gh / g/           : Home (~) / root (/)",
        "    gr                : Open with gt (on .. it opens this folder)",
        "",
        "  Files (one key each)",
        "    c / x             : Copy / cut (all marked items, or the selected one)",
        "    p                 : Paste. Asks about each name that already exists",
        "                        (O:overwrite A:all the rest S:skip N:skip all C:cancel)",
        "                        In the same folder, the copy is named with _copy",
        "                        ESC stops a long copy, move or delete",
        "    r / d             : Rename / delete (asks first; folders with contents)",
        "    !                 : Shell command (%f is the selected file; ↑↓ history)",
        "    y                 : Copy the path to the clipboard (OSC 52)",
        "    e                 : Edit with mi",
        "    b / B             : List bookmarks / add this folder",
        "    f                 : Search (same as /)",
        "",
        "  View",
        "    n / s / t         : Sort by name / size / time",
        "    . / v             : Hidden files / preview on or off (v = Ctrl-t)",
        "    R                 : Reload, keeping the cursor (also Ctrl-R / F5)",
        "    a / m             : Auto reload / mouse on or off",
        "",
        "  Fuzzy search (/ starts it; the mode becomes INS)",
        "    Typing            : Narrows the list, best matches first (mc finds main.c)",
        "    ↓ / ↑ / Tab       : Move through the matches (also Ctrl-n / Ctrl-p)",
        "    Ctrl-u / Ctrl-w   : Clear the search / delete one word",
        "    Enter             : Enter a folder and keep searching / view a file",
        "    Ctrl-f            : Keep the list narrowed, back to normal mode (d, r ...)",
        "    Ctrl-t            : Preview on or off",
        "    ESC               : Cancel the search",
        "    ESC in normal mode: Clears the search, then the marks, then quits",
        "",
        "  Other keys",
        "    :                 : Type a command (below)",
        "    Ctrl-t            : Preview on or off",
        "    Ctrl-R / F5       : Reload",
        "    F1 / ?            : This help",
        "    q                 : Quit",
        "",
        "  Commands (type after : and press Enter)",
        "    :q  :quit         : Quit",
        "    :cd [PATH]        : Go to a folder (home without PATH; ~ works)",
        "    :sh CMD  :!CMD    : Run a shell command (%f is the selected file name)",
        "    :mkdir NAME       : Make a folder",
        "    :touch NAME       : Make an empty file (or update its time)",
        "    :rename NAME  :mv : Rename (asks for the name if left out)",
        "    :delete  :rm      : Delete (asks first)",
        "    :e [FILE]         : Edit with mi (the selected file without FILE)",
        "    :yank             : Copy the path to the clipboard",
        "    :copy  :cut  :paste : Copy / cut / paste",
        "    :sort name|size|time : Sort order",
        "    :bookmark [NAME]  : Add a bookmark   :bookmarks : List them",
        "    :reload  :hidden  :preview  :auto  :mouse  :help",
        "",
        "  Auto reload (on from the start; Auto in the status line)",
        "    Looks for changes every second (less often where that is slow)",
        "    Follows this folder when it is renamed or deleted",
        "",
        "  Mouse",
        "    Click             : Move the cursor to that line",
        "    Double click      : Open (same as Enter)",
        "    Right click       : Parent folder / close the help, bookmarks or menu",
        "    Wheel             : Move the cursor 3 lines (the list scrolls along)",
        "",
        "  Bookmarks (b)",
        "    Enter:Go  d:Delete  E:Edit with mi  q/ESC:Close",
        "",
        "  Starting",
        "    fd                : Open the current folder",
        "    fd /path          : Open that folder",
        "    fd !              : Open the folder you last quit in",
    };
    const char *const *lines = T(ja, en);
    const int total = (int)(japanese ? sizeof(ja) / sizeof(ja[0]) : sizeof(en) / sizeof(en[0]));
    int scroll = 0;

    while (1) {
        int rows = frame_rows();
        if (scroll > total - rows) scroll = total - rows;
        if (scroll < 0) scroll = 0;

        char footer[128];
        snprintf(footer, sizeof(footer), T("j/k:スクロール  Space/PgDn・PgUp:ページ  q/ESC:閉じる  (%d-%d/%d)",
                "j/k:Scroll  Space/PgDn/PgUp:Page  q/ESC:Close  (%d-%d/%d)"),
                 scroll + 1, scroll + rows < total ? scroll + rows : total, total);
        draw_frame("filedeck (fd) - Help", footer);
        for (int i = 0; i < rows && scroll + i < total; i++)
            mvaddstr_clip(i + 2, 0, COLS, lines[scroll + i]);
        show_screen();

        /* 範囲外になっても次のループ先頭で丸められる */
        int ch = read_key();
        if (ch == 'q' || ch == 27 || ch == KEY_F(1) || ch == '?') break;
        if (ch == ' ' || ch == KEY_NPAGE) { scroll += rows; continue; }
        if (ch == KEY_PPAGE) { scroll -= rows; continue; }
        if (ch == KEY_HOME) { scroll = 0; continue; }
        if (ch == KEY_END) { scroll = total; continue; }
        if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) != OK) continue;
            if (is_right_click(ev.bstate)) break;
            scroll += wheel_dir(ev.bstate) * WHEEL_LINES;
            continue;
        }
        if ((ch == 'j' || ch == KEY_DOWN) && scroll + rows < total) scroll++;
        if ((ch == 'k' || ch == KEY_UP) && scroll > 0) scroll--;
    }
}

/* ---- ブックマーク一覧 --------------------------------------------------- */

static void bookmark_menu(void) {
    if (bookmark_count == 0) {
        set_status(T("ブックマークがありません（B で現在のディレクトリを登録）", "No bookmarks yet (B adds this folder)"));
        return;
    }
    /* 今いる場所が登録済みならそこから始める */
    int sel = 0, scroll = 0;
    for (int i = 0; i < bookmark_count; i++)
        if (strcmp(bookmarks[i].path, current_path) == 0) { sel = i; break; }
    while (bookmark_count > 0) {
        int rows = frame_rows();
        clamp_list(&sel, &scroll, bookmark_count, rows);

        char title[64];
        snprintf(title, sizeof(title), "Bookmarks (%d)", bookmark_count);
        draw_frame(title, T("Enter:移動  d:削除  E:エディタで編集  q/ESC:閉じる",
                "Enter:Go  d:Delete  E:Edit the list  q/ESC:Close"));
        int name_w = 0;
        for (int i = 0; i < bookmark_count; i++)
            if (str_cols(bookmarks[i].name) > name_w) name_w = str_cols(bookmarks[i].name);
        if (name_w > COLS / 3) name_w = COLS / 3;
        for (int i = 0; i < rows && scroll + i < bookmark_count; i++) {
            int idx = scroll + i;
            char name[MAX_FILENAME * 2], tilde[MAX_PATH + 2], path[MAX_PATH + 8];
            fit_name(bookmarks[idx].name, "", name, sizeof(name), name_w);
            tilde_path(bookmarks[idx].path, tilde, sizeof(tilde));
            path_for_display(tilde, path, sizeof(path), COLS - name_w - 5); /* 末尾（行き先）を残す */
            int y = i + 2;
            if (idx == sel) {
                attron(A_REVERSE);
                mvhline(y, 0, ' ' | A_REVERSE, COLS);
                mvaddstr(y, 0, ">");
            }
            /* 名前の列幅を揃えてからパスを並べる */
            mvaddstr_clip(y, 2, name_w, name);
            mvaddstr_clip(y, 2 + name_w + 2, COLS - name_w - 4, path);
            if (idx == sel) attroff(A_REVERSE);
        }
        show_screen();

        int ch = read_key();
        if (ch == 27 || ch == 'q') break;
        if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) != OK) continue;
            if (is_right_click(ev.bstate)) break;
            int wheel = wheel_dir(ev.bstate);
            if (wheel != 0) { sel += wheel * WHEEL_LINES; continue; } /* 範囲は次の周回で丸まる */
            if (!is_left_click(ev.bstate)) continue;
            int row = ev.y - 2; /* タイトルと区切り線の下が一覧 */
            if (row < 0 || row >= rows || scroll + row >= bookmark_count) continue;
            sel = scroll + row;
            if (is_double_click(sel)) { change_dir(bookmarks[sel].path); break; }
            continue;
        }
        if (ch == KEY_UP || ch == 'k') {
            sel = (sel + bookmark_count - 1) % bookmark_count;
        } else if (ch == KEY_DOWN || ch == 'j') {
            sel = (sel + 1) % bookmark_count;
        } else if (ch == KEY_HOME) {
            sel = 0;
        } else if (ch == KEY_END) {
            sel = bookmark_count - 1;
        } else if (ch == '\n' || ch == KEY_ENTER || ch == 'l' || ch == KEY_RIGHT) {
            change_dir(bookmarks[sel].path);
            break;
        } else if (ch == 'd') {
            if (!confirm(NULL, "Delete bookmark %s?", bookmarks[sel].name)) continue;
            Bookmark removed = bookmarks[sel];
            memmove(&bookmarks[sel], &bookmarks[sel + 1],
                    sizeof(Bookmark) * (size_t)(bookmark_count - sel - 1));
            bookmark_count--;
            if (!save_bookmarks()) {
                load_bookmarks();   /* ファイルは書き換わっていないので、消さなかったことにする */
                set_error(T("ブックマークを保存できません", "Cannot save the bookmarks"));
                break;
            }
            set_status(T("ブックマークを削除: %s", "Bookmark deleted: %s"), removed.name);
        } else if (ch == 'E' || ch == 'e') {
            char file[MAX_PATH];
            home_path(file, sizeof(file), BOOKMARK_FILE);
            run_tool(EDITOR_BIN, file);
            load_bookmarks();
        }
    }
}

/* ---- プレビュー -------------------------------------------------------- */

typedef struct {
    char text[PREVIEW_LINE_BYTES];
    attr_t attr;
} PreviewLine;

typedef struct {
    char name[MAX_FILENAME];
    bool is_dir;
    bool is_link;
} PreviewName;

static PreviewLine preview_lines[PREVIEW_LINES];
static int preview_count = 0;
/* ファイルの中身を出しているとき（行番号を付ける） */
static bool preview_numbered = false;
/* いま preview_lines に入っている内容の識別子。同じなら読み直さない */
static char preview_key[MAX_PATH + MAX_FILENAME + 64] = "";
static PreviewName preview_names[PREVIEW_DIR_MAX];
/* 画像のとき: 点の数（画像でなければ 0） */
static int preview_pic_w = 0, preview_pic_h = 0;

/* 1行を表示できる形に写す。タブは4桁ごとの空白、CR は捨て、制御文字・不正なバイトは "?" にする
   （端末に生の制御文字を送ると画面が崩れる） */
static void sanitize_line(const char *src, size_t len, char *dst, size_t dst_size) {
    size_t o = 0;
    int cols = 0;
    mbstate_t state;
    memset(&state, 0, sizeof(state));
    for (size_t i = 0; i < len; ) {
        wchar_t wc;
        size_t n = mbrtowc(&wc, src + i, len - i, &state);
        const char *put = src + i;
        size_t put_n = n;
        int w = 1;
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            memset(&state, 0, sizeof(state));
            n = 1; put = "?"; put_n = 1;
        } else if (wc == L'\t') {
            int spaces = 4 - cols % 4;
            if (o + (size_t)spaces >= dst_size) break;
            memset(dst + o, ' ', (size_t)spaces);
            o += (size_t)spaces; cols += spaces; i += n;
            continue;
        } else if (wc == L'\r') {
            i += n;
            continue;
        } else if (wc < 0x20 || (w = wcwidth(wc)) < 0) {
            put = "?"; put_n = 1; w = 1;
        }
        if (o + put_n >= dst_size) break;
        memcpy(dst + o, put, put_n);
        o += put_n; cols += w; i += n;
    }
    dst[o] = '\0';
}

static void preview_add(const char *text, size_t len, attr_t attr) {
    if (preview_count >= PREVIEW_LINES) return;
    PreviewLine *l = &preview_lines[preview_count++];
    sanitize_line(text, len, l->text, sizeof(l->text));
    l->attr = attr;
}

/* 中身の代わりに出す説明（薄く表示） */
__attribute__((format(printf, 1, 2)))
static void preview_message(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    preview_add(buf, strlen(buf), A_DIM);
}

static int compare_preview_names(const void *a, const void *b) {
    const PreviewName *pa = a, *pb = b;
    if (pa->is_dir != pb->is_dir) return pa->is_dir ? -1 : 1;
    return strcmp(pa->name, pb->name);
}

/* フォルダの中身を一覧と同じ順（ディレクトリが先・名前順）で並べる。
   種類は d_type で見て、分からないときとリンクのときだけ stat する（件数が多くても重くしない） */
static void preview_dir(const char *path) {
    DIR *d = opendir(path);
    if (!d) { preview_message(T("(読めません: %s)", "(cannot read: %s)"), strerror(errno)); return; }
    int n = 0, total = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (!show_hidden && de->d_name[0] == '.') continue;
        total++;
        if (n >= PREVIEW_DIR_MAX) continue;
        PreviewName *pn = &preview_names[n++];
        snprintf(pn->name, sizeof(pn->name), "%s", de->d_name);
        pn->is_dir = (de->d_type == DT_DIR);
        pn->is_link = (de->d_type == DT_LNK);
        if (de->d_type == DT_UNKNOWN || de->d_type == DT_LNK) {
            struct stat st;
            pn->is_dir = fstatat(dirfd(d), de->d_name, &st, 0) == 0 && S_ISDIR(st.st_mode);
            if (de->d_type == DT_UNKNOWN)
                pn->is_link = fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
                              S_ISLNK(st.st_mode);
        }
    }
    closedir(d);
    if (total == 0) { preview_message(T("(空のディレクトリ)", "(empty folder)")); return; }
    qsort(preview_names, (size_t)n, sizeof(PreviewName), compare_preview_names);
    for (int i = 0; i < n && preview_count < PREVIEW_LINES - 1; i++) {
        char line[MAX_FILENAME + 2];
        snprintf(line, sizeof(line), "%s%s", preview_names[i].name,
                 preview_names[i].is_dir ? "/" : preview_names[i].is_link ? "@" : "");
        attr_t attr = preview_names[i].is_dir ? (COLOR_PAIR(1) | A_BOLD)
                    : preview_names[i].is_link ? (COLOR_PAIR(3) | A_BOLD) : 0;
        preview_add(line, strlen(line), attr);
    }
    if (total > preview_count) preview_message(T("… ほか %d 件", "… and %d more"), total - preview_count);
}

/* 通常ファイルの先頭 PREVIEW_READ_BYTES を行に分ける。NUL を含めばバイナリとして中身は出さない */
static void preview_file(const FileEntry *e) {
    static char buf[PREVIEW_READ_BYTES];
    int fd = open(e->name, O_RDONLY | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) { preview_message(T("(読めません: %s)", "(cannot read: %s)"), strerror(errno)); return; }
    size_t len = 0;
    while (len < sizeof(buf)) {
        ssize_t r = read(fd, buf + len, sizeof(buf) - len);
        if (r <= 0) break;
        len += (size_t)r;
    }
    close(fd);
    if (len == 0) { preview_message(T("(空のファイル)", "(empty file)")); return; }
    if (memchr(buf, '\0', len)) {
        char size[16];
        format_size(e->size, size, sizeof(size));
        int w, h;
        if (COLORS >= 256 && picture_info(e->name, &w, &h)) {
            preview_message(T("画像 %d×%d・%s", "Picture %d×%d, %s"), w, h, size);
            preview_pic_w = w;
            preview_pic_h = h;
            return;
        }
        preview_message(T("(バイナリファイル・%s)", "(binary file, %s)"), size);
        return;
    }
    preview_numbered = true;
    for (size_t i = 0; i < len && preview_count < PREVIEW_LINES; ) {
        const char *nl = memchr(buf + i, '\n', len - i);
        size_t l = nl ? (size_t)(nl - (buf + i)) : len - i;
        preview_add(buf + i, l, 0);
        i += l + 1;
    }
}

/* 選択中の項目のプレビューを用意する。場所・名前・更新時刻・サイズが同じなら前回のものを使う
   （キーを押すたびにファイルを読み直さない。中身が変われば mtime が変わるので読み直される） */
static void update_preview(const FileEntry *e) {
    char key[sizeof(preview_key)];
    if (!e) key[0] = '\0';
    else snprintf(key, sizeof(key), "%s/%s|%ld.%ld|%ld|%d", current_path, e->name,
                  (long)e->mtime.tv_sec, e->mtime.tv_nsec, (long)e->size, show_hidden);
    if (strcmp(key, preview_key) == 0) return;
    snprintf(preview_key, sizeof(preview_key), "%s", key);
    preview_count = 0;
    preview_numbered = false;
    preview_pic_w = preview_pic_h = 0;
    if (!e) return;
    if (e->is_broken)              preview_message(T("(リンク切れ)", "(broken link)"));
    else if (e->is_dir)            preview_dir(e->name);
    else if (!S_ISREG(e->mode))    preview_message(T("(特殊ファイル)", "(special file)")); /* FIFO を開くと止まる */
    else                           preview_file(e);
}

/* 左の一覧に見えている名前の並びから作る数。並びが変われば変わる */
static unsigned list_hash(void) {
    unsigned h = 2166136261u;
    for (int i = scroll_offset; i < entry_count && i < scroll_offset + visible_rows(); i++)
        for (const char *p = entries[i].name; ; p++) {
            h = (h ^ (unsigned char)*p) * 16777619u;
            if (!*p) break;
        }
    return h;
}

/* (y, x) から h 行 × w 桁にプレビューを描く */
static void draw_preview(int y, int x, int h, int w) {
    if (preview_pic_w > 0 && h > preview_count && w > 0) {  /* 画像は説明の下に */
        pic_want = (PictureBox){.on = true, .y = y + preview_count, .x = x, .rows = h - preview_count, .cols = w};
        snprintf(pic_want.key, sizeof(pic_want.key), "%s", preview_key);
        pic_want.list = list_hash();
    }
    int num_w = preview_numbered ? 3 : 0; /* PREVIEW_LINES (256) 行までなので3桁で足りる */
    for (int i = 0; i < h && i < preview_count; i++) {
        int cx = x;
        if (num_w) {
            char num[16];
            snprintf(num, sizeof(num), "%*d", num_w, i + 1);
            attron(A_DIM);
            mvaddstr_clip(y + i, x, num_w, num);
            attroff(A_DIM);
            cx += num_w + 1;
        }
        if (w - (cx - x) <= 0) continue;
        attron(preview_lines[i].attr);
        mvaddstr_clip(y + i, cx, w - (cx - x), preview_lines[i].text);
        attroff(preview_lines[i].attr);
    }
}

/* 端末に送る形にした画像。使った順に並べ、あふれたら古いものから捨てる */
typedef struct { PictureBox box; char *text; size_t len; } Picture;
static Picture pictures[PICTURE_CACHE];

static Picture *find_picture(const PictureBox *b) {
    for (int i = 0; i < PICTURE_CACHE; i++) {
        if (!pictures[i].text || !same_box(&pictures[i].box, b)) continue;
        Picture p = pictures[i];
        memmove(pictures + 1, pictures, (size_t)i * sizeof(*pictures));
        pictures[0] = p;
        return pictures;
    }
    return NULL;
}

static void write_all(const char *s, size_t n) {
    while (n > 0) {
        ssize_t k = write(STDOUT_FILENO, s, n);
        if (k < 0 && errno != EINTR && errno != EAGAIN) return;
        if (k > 0) { s += k; n -= (size_t)k; }
    }
}

/* show_screen() の後に呼ぶ。もう作ってある画像なら出す（まだなら load_picture() を待つ） */
static void show_picture(void) {
    if (!pic_want.on || (pic_shown.on && !pic_touched)) return;
    const Picture *p = find_picture(&pic_want);
    if (!p) return;
    char pos[32];
    int n = snprintf(pos, sizeof(pos), "\0337\033[%d;%dH", pic_want.y + 1, pic_want.x + 1);
    write_all(pos, (size_t)n);
    write_all(p->text, p->len);
    write_all("\0338", 2);         /* カーソルと色を、ncurses が思っているとおりに戻す */
    pic_shown = pic_want;
}

/* まだ読んでいない画像があるか（あれば、キーが PICTURE_WAIT_MS 止まったときに load_picture() を呼ぶ） */
static bool picture_waiting(void) { return pic_want.on && !pic_shown.on; }

/* 読んで出す。途中でキーが来たらやめて、次に止まったときにまた初めから */
static void load_picture(void) {
    char typed[32];
    picture_ask(typed, sizeof(typed));
    for (size_t i = strlen(typed); i > 0; i--) ungetch((unsigned char)typed[i - 1]);
    if (typed[0]) return;
    if (!find_picture(&pic_want)) {
        char *text;
        size_t len;
        const char *name = selected() ? selected()->name : "";
        PictureResult r = picture_make(name, pic_want.cols, pic_want.rows, &text, &len);
        if (r == PICTURE_STOPPED) return;
        if (r == PICTURE_FAILED) {
            preview_pic_w = 0;
            preview_message(T("(表示できません)", "(cannot show this)"));
            return;
        }
        free(pictures[PICTURE_CACHE - 1].text);
        memmove(pictures + 1, pictures, (PICTURE_CACHE - 1) * sizeof(*pictures));
        pictures[0] = (Picture){pic_want, text, len};
    }
}

/* ---- メイン描画 --------------------------------------------------------- */

/* ステータスライン右端の "位置/件数"。".." は数えない */
static void position_text(char *buf, size_t buf_size) {
    int parents = (entry_count > 0 && is_parent(&entries[0])) ? 1 : 0;
    int total = entry_count - parents, pos = current_selection + 1 - parents;
    if (total <= 0) snprintf(buf, buf_size, T(" 0件 ", " 0 "));
    else if (pos <= 0) snprintf(buf, buf_size, " -/%d ", total);
    else snprintf(buf, buf_size, " %d/%d ", pos, total);
}

/* コマンド行にキーのヒントを、幅に収まる分だけ項目の切れ目で並べる（モードで中身が変わる） */
static void draw_key_hints(int y, int x, int width) {
    static const char *normal_hints[] = {
        "/:Search", "Space:Mark", "c/x/p:Copy/Cut/Paste", "d:Del", "r:Rename", "g:Goto", "::Cmd", "?:Help", "q:Quit",
    };
    static const char *insert_hints[] = {
        "Enter:Open", "ESC:Cancel", "C-f:KeepFilter", "Tab/↑↓:Move", "C-t:Preview", "C-u:Clear",
    };
    bool ins = (input_mode == MODE_INSERT);
    const char **hints = ins ? insert_hints : normal_hints;
    size_t n = ins ? sizeof(insert_hints) / sizeof(insert_hints[0])
                   : sizeof(normal_hints) / sizeof(normal_hints[0]);
    int col = x;
    if (!ins && (filter_text[0] || mark_count > 0)) { /* 絞り込み・マーク中は解除方法を真っ先に出す */
        const char *esc = filter_text[0] ? "ESC:ClearFilter" : "ESC:ClearMarks";
        if (col + str_cols(esc) > x + width) return;
        attron(A_BOLD);
        mvaddstr_clip(y, col, width, esc);
        attroff(A_BOLD);
        col += str_cols(esc) + 2;
    }
    attron(A_DIM);
    for (size_t i = 0; i < n; i++) {
        int w = str_cols(hints[i]);
        if (col + w > x + width) break;
        mvaddstr_clip(y, col, w, hints[i]);
        col += w + 2;
    }
    attroff(A_DIM);
}

/* 名前を描く。matched があれば一致した文字を強調する（kept バイトより後ろは "…" などなので見ない） */
static void draw_name(int y, int x, const char *s, size_t kept, const bool *matched, attr_t base) {
    const attr_t hit_attr = COLOR_PAIR(5) | A_BOLD | A_UNDERLINE;
    attron(base);
    move(y, x);
    for (size_t i = 0; s[i]; ) {
        int w;
        size_t n = next_char(s + i, &w);
        bool hit = matched && i < kept && matched[i];
        if (hit) { attroff(base); attron(hit_attr); }
        addnstr(s + i, (int)n);
        if (hit) { attroff(hit_attr); attron(base); }
        i += n;
    }
    attroff(base);
}

/* 選択中の項目の属性を "drwxr-xr-x  2026-11-02 10:00  12.3K" の形にする。
   max_cols に収まらなければ日時を省く */
static void entry_details(const FileEntry *e, char *buf, size_t buf_size, int max_cols) {
    char mode_str[12], time_str[20], size_str[16];
    format_mode(e, mode_str);
    if (e->is_broken) snprintf(time_str, sizeof(time_str), "-");
    else format_time(e->mtime.tv_sec, time_str, sizeof(time_str));
    if (e->is_dir) snprintf(size_str, sizeof(size_str), "<DIR>");
    else if (e->is_broken) snprintf(size_str, sizeof(size_str), "-");
    else format_size(e->size, size_str, sizeof(size_str));
    snprintf(buf, buf_size, "%s  %s  %s", mode_str, time_str, size_str);
    if (str_cols(buf) > max_cols) snprintf(buf, buf_size, "%s  %s", mode_str, size_str);
}

/* 左ペイン: 枠（上辺に現在のパス）・検索欄・一覧 */
static void draw_list_pane(int lw) {
    char tilde[MAX_PATH + 2], title[MAX_PATH + 8];
    tilde_path(current_path, tilde, sizeof(tilde));
    path_for_display(tilde, title, sizeof(title), lw - 6); /* 末尾（今いるフォルダ）を残す */
    draw_box(0, 0, LINES - 2, lw, title);
    put_wc(2, 0, BOX_LT); hline_wc(2, 1, BOX_H, lw - 2); put_wc(2, lw - 1, BOX_RT);
    int x0 = 1, w = lw - 2;

    /* 検索欄: "> 文字列" と右端に "一致数/全体" */
    int parents = (entry_count > 0 && is_parent(&entries[0])) ? 1 : 0;
    char count[32];
    snprintf(count, sizeof(count), "%d/%d ", entry_count - parents, total_count);
    int count_w = str_cols(count);
    const char *query = (input_mode == MODE_INSERT) ? search_query : filter_text;
    int qx = x0 + 3, field_w = w - 3 - count_w - 1;
    attron(A_BOLD);
    mvaddstr_clip(1, x0 + 1, 2, ">");
    attroff(A_BOLD);
    if (query[0]) {
        attron(COLOR_PAIR(5) | A_BOLD);
        mvaddstr_clip(1, qx, field_w, query);
        attroff(COLOR_PAIR(5) | A_BOLD);
    } else if (input_mode == MODE_NORMAL) {
        attron(A_DIM);
        mvaddstr_clip(1, qx, field_w, T("/ で検索", "/ to search"));
        attroff(A_DIM);
    }
    attron(A_DIM);
    mvaddstr_clip(1, x0 + w - count_w, count_w, count);
    attroff(A_DIM);

    /* 一覧。プレビューがなく幅があれば権限・日時・サイズ、プレビューがあればサイズだけ並べる */
    bool details = !preview_active() && w >= 56;
    bool size_only = !details && w >= 28;
    int size_col = x0 + w - 8, time_col = size_col - 18, mode_col = time_col - 12;
    int name_col = x0 + 2;
    int max_name_cols = (details ? mode_col : size_only ? size_col : x0 + w) - name_col - 1;
    if (max_name_cols < 1) max_name_cols = 1;
    bool matched[MAX_FILENAME];

    int rows = visible_rows();
    for (int i = 0; i < rows && scroll_offset + i < entry_count; i++) {
        int idx = scroll_offset + i;
        FileEntry *e = &entries[idx];
        int y = LIST_TOP + i;
        bool is_cur = (idx == current_selection);
        if (is_cur) {
            attron(A_REVERSE);
            mvhline(y, x0, ' ' | A_REVERSE, w); /* 列の隙間も含めて行全体を反転する */
            mvaddstr(y, x0, ">");
        }

        if (details) {
            char mode_str[12], time_str[20];
            format_mode(e, mode_str);
            if (e->is_broken) snprintf(time_str, sizeof(time_str), "%-16s", "-");
            else format_time(e->mtime.tv_sec, time_str, sizeof(time_str));
            mvaddstr(y, mode_col, mode_str);
            mvaddstr(y, time_col, time_str);
        }
        if (details || size_only) {
            char size_str[16];
            if (e->is_dir) mvaddstr(y, size_col, "  <DIR>");
            else if (e->is_broken) mvaddstr(y, size_col, "      -");
            else {
                format_size(e->size, size_str, sizeof(size_str));
                mvprintw(y, size_col, "%7s", size_str);
            }
        }

        /* ディレクトリは末尾 "/"、シンボリックリンクは "@" を付ける */
        int pair = 0;
        const char *suffix = "";
        if (e->is_dir)              { pair = 1; suffix = "/"; }
        else if (e->is_broken)      { pair = 4; suffix = "@"; }
        else if (e->is_link)        { pair = 3; suffix = "@"; }
        else if (e->mode & S_IXUSR)   pair = 2;
        /* マークした項目は左に "*" を付けて紫で出す（種類の色より優先） */
        bool marked = is_marked(e);
        if (marked) {
            pair = 9;
            attron(COLOR_PAIR(9) | A_BOLD);
            mvaddstr(y, x0 + 1, "*");
            attroff(COLOR_PAIR(9) | A_BOLD);
        }
        char name[MAX_FILENAME * 2 + 8];
        size_t kept = fit_name(e->name, suffix, name, sizeof(name), max_name_cols);
        bool use_match = filter_text[0] && !is_parent(e) &&
                         fuzzy_score(e->name, filter_text, matched) >= 0;
        draw_name(y, name_col, name, kept, use_match ? matched : NULL,
                  pair ? (COLOR_PAIR(pair) | A_BOLD) : 0);

        if (is_cur) attroff(A_REVERSE);
    }

    /* 中身がない（".." だけ）ことを、空白のままにせず言葉で示す */
    if (entry_count <= 1 && rows > 1) {
        char msg[sizeof(filter_text) + 64];
        if (filter_text[0]) snprintf(msg, sizeof(msg), T("「%s」に一致する項目はありません", "Nothing matches \"%s\""), filter_text);
        else snprintf(msg, sizeof(msg), T("（空のディレクトリ）", "(empty folder)"));
        attron(A_DIM);
        mvaddstr_clip(LIST_TOP + 1, name_col, w - 2, msg);
        attroff(A_DIM);
    }
}

/* ステータスライン: 左にモード (NOR / INS) と選択中の項目の属性、右に入力途中のキー・表示モード・位置 */
static void draw_statusline(void) {
    int y = LINES - 2;
    attr_t bar = has_colors() ? COLOR_PAIR(6) : A_REVERSE;
    mvhline(y, 0, ' ' | bar, COLS);
    attron(bar);

    const char *sort_labels[] = {"Name", "Size", "Time"};
    char auto_str[24] = "", sel_str[48] = "", pos[32], right[200];
    /* マークの件数と、貼り付け待ちのもの（フォルダをまたいでも見えるように） */
    if (mark_count > 0) snprintf(sel_str, sizeof(sel_str), "%d marked  ", mark_count);
    if (clip_count > 0)
        snprintf(sel_str + strlen(sel_str), sizeof(sel_str) - strlen(sel_str), "%s %d  ",
                 clip_cut ? "Cut" : "Copy", clip_count);
    if (auto_reload) {
        /* 間隔が伸びているときは何秒ごとかを出す */
        if (auto_interval_ms == AUTO_RELOAD_MS) snprintf(auto_str, sizeof(auto_str), "Auto  ");
        else snprintf(auto_str, sizeof(auto_str), "Auto %ds  ", auto_interval_ms / 1000);
    }
    position_text(pos, sizeof(pos));
    snprintf(right, sizeof(right), "%s%s%s%s%sSort:%s %s", pending_keys, pending_keys[0] ? "   " : "",
             sel_str, show_hidden ? "" : "NoDot  ", auto_str, sort_labels[current_sort], pos);
    int right_x = COLS - str_cols(right);
    if (right_x > 8) mvaddstr_clip(y, right_x, COLS - right_x, right);
    else right_x = COLS;

    FileEntry *e = selected();
    if (e && right_x - 8 > 0) {
        char info[96];
        entry_details(e, info, sizeof(info), right_x - 8);
        mvaddstr_clip(y, 6, right_x - 8, info);
    }
    attroff(bar);

    attr_t badge = has_colors() ? (COLOR_PAIR(input_mode == MODE_INSERT ? 8 : 7) | A_BOLD) : A_BOLD;
    attron(badge);
    mvaddstr(y, 0, input_mode == MODE_INSERT ? " INS " : " NOR ");
    attroff(badge);
}

/* 全画面を描く（refresh はしない。ポップアップを重ねてから1回で送るため） */
static void draw_screen(void) {
    pic_want.on = false;
    erase();
    int lw = list_width();
    draw_list_pane(lw);
    if (preview_active()) {
        int pw = COLS - lw;
        FileEntry *e = selected();
        update_preview(e);
        char title[MAX_FILENAME * 2 + 8] = "";
        if (e) fit_name(e->name, e->is_dir ? "/" : e->is_link ? "@" : "", title, sizeof(title), pw - 6);
        draw_box(0, lw, LINES - 2, pw, title);
        draw_preview(1, lw + 2, LINES - 4, pw - 4);
    }
    draw_statusline();

    /* コマンド行: 直前の操作結果（失敗は赤）、なければキーのヒント */
    if (status_msg[0]) {
        if (status_error) attron(COLOR_PAIR(4) | A_BOLD);
        mvaddstr_clip(LINES - 1, 1, COLS - 2, status_msg);
        if (status_error) attroff(COLOR_PAIR(4) | A_BOLD);
    } else {
        draw_key_hints(LINES - 1, 1, COLS - 2);
    }

    /* 検索モードでは検索欄の末尾にカーソルを置く */
    if (input_mode == MODE_INSERT) {
        int cx = 1 + 3 + str_cols(search_query);
        if (cx > lw - 2) cx = lw - 2;
        move(1, cx);
    }
}

static void draw_ui(void) {
    bool touched = pic_touched;     /* 前の draw_ui() の後に、ほかのものが画面に出たか */
    draw_screen();
    show_screen();
    pic_touched = touched;
    show_picture();
    pic_touched = false;
}

/* ---- メニュー（続けて押せるキーの一覧を出すポップアップ） ---------------- */

/* 右下に items の一覧を出して1キー待ち、選ばれた項目のキーを返す。
   一覧にないキー・ESC・枠の外のクリックは 0（何もしない）。pending はステータスラインに出す入力途中のキー */
static int menu_popup(const char *title, const char *pending, const MenuItem *items, int n) {
    snprintf(pending_keys, sizeof(pending_keys), "%s", pending);
    int result = 0;
    while (1) {
        draw_screen();
        int label_w = 0;
        for (int i = 0; i < n; i++)
            if (str_cols(items[i].label) > label_w) label_w = str_cols(items[i].label);
        /* 縦に収まらなければ列を増やす（上から下、左から右の順に並べる） */
        int per_col = n < LINES - 4 ? n : LINES - 4;
        if (per_col < 1) per_col = 1;
        int cols = (n + per_col - 1) / per_col;
        per_col = (n + cols - 1) / cols;              /* 列の長さを揃える */
        int col_w = label_w + 5;                      /* "k  label" + 2桁の間隔 */
        int w = cols * col_w + 2;                     /* 左右の枠と余白 */
        if (str_cols(title) + 6 > w) w = str_cols(title) + 6;
        if (w > COLS) w = COLS;
        int h = per_col + 2, y = LINES - 2 - h, x = COLS - w;
        if (y < 0) y = 0;
        if (x < 0) x = 0;
        for (int r = 1; r < h - 1; r++) mvhline(y + r, x + 1, ' ', w - 2);
        draw_box(y, x, h, w, title);
        for (int i = 0; i < n; i++) {
            int cy = y + 1 + i % per_col, cx = x + 2 + (i / per_col) * col_w;
            if (cx >= x + w - 2 || cy >= y + h - 1) continue;
            char key[2] = {(char)items[i].key, '\0'};
            attron(COLOR_PAIR(5) | A_BOLD);
            mvaddstr_clip(cy, cx, 1, key);
            attroff(COLOR_PAIR(5) | A_BOLD);
            mvaddstr_clip(cy, cx + 3, x + w - 2 - (cx + 3), items[i].label);
        }
        show_screen();

        int ch = read_key();
        if (ch == KEY_RESIZE) { forget_picture(); continue; }
        if (ch == KEY_MOUSE) { /* 項目のクリックで選ぶ。それ以外のマウス操作は閉じるだけ */
            MEVENT ev;
            if (getmouse(&ev) == OK && is_left_click(ev.bstate) &&
                ev.x >= x + 2 && ev.x < x + w - 1 && ev.y > y && ev.y < y + h - 1) {
                int i = (ev.x - x - 2) / col_w * per_col + (ev.y - y - 1);
                if (i < n) result = items[i].key;
            }
            break;
        }
        for (int i = 0; i < n; i++)
            if (items[i].key == ch) result = ch;
        break;
    }
    pending_keys[0] = '\0';
    /* ポップアップを消した画面を用意しておく（次の confirm や入力欄の refresh で、
       閉じたはずのメニューが背景に残らないように） */
    draw_screen();
    return result;
}

/* ---- 各コマンド --------------------------------------------------------- */

/* 選択中のファイルを外部ツールで開く（ディレクトリは対象外にできる） */
static void open_with(const char *bin, bool files_only) {
    FileEntry *e = selected();
    if (!e) { set_error(T("ファイルが選択されていません", "No file is selected")); return; }
    if (files_only && e->is_dir) { set_error(T("ディレクトリは開けません", "Folders cannot be opened this way")); return; }
    /* ".." は操作の対象にしない（不変条件 8）。カーソルが ".." にあるとき（起動直後は必ずそう）は
       いまのフォルダを渡す。".." のまま渡すと gt が親フォルダ（リポジトリの外）で開こうとして失敗する */
    run_tool(bin, is_parent(e) ? "." : e->name);
}

/* input 内の全ての %f を file に置換する。溢れたら false */
static bool expand_placeholders(const char *input, const char *file, char *out, size_t out_size) {
    size_t o = 0, flen = strlen(file);
    for (const char *p = input; *p; ) {
        if (p[0] == '%' && p[1] == 'f') {
            if (o + flen + 1 > out_size) return false;
            memcpy(out + o, file, flen);
            o += flen; p += 2;
        } else {
            if (o + 2 > out_size) return false;
            out[o++] = *p++;
        }
    }
    out[o] = '\0';
    return true;
}

/* シェルコマンドを実行する（%f は選択中のファイル名）。終わったら Enter 待ちしてから読み直す */
static void run_shell(const char *input) {
    if (input[0] == '\0') { set_error(T("コマンドを入力してください", "Type a command")); return; }
    add_history(input);
    char cmd[MAX_CMD];
    if (strstr(input, "%f") != NULL && mark_count > 0) {
        /* マークがあれば %f はマークした全部（cwd にあるものは名前だけ）を空白区切りで */
        char files[MAX_CMD] = "", escaped[ESCAPED_SIZE(MAX_PATH)];
        size_t used = 0;
        for (int i = 0; i < mark_count; i++) {
            shell_escape(short_path(marks[i]), escaped, sizeof(escaped));
            int n = snprintf(files + used, sizeof(files) - used, "%s%s", i ? " " : "", escaped);
            if (n < 0 || (size_t)n >= sizeof(files) - used) { set_error(T("コマンドが長すぎます",
                    "The command is too long")); return; }
            used += (size_t)n;
        }
        if (!expand_placeholders(input, files, cmd, sizeof(cmd))) { set_error(T("コマンドが長すぎます",
                "The command is too long")); return; }
    } else if (strstr(input, "%f") != NULL) {
        char escaped[ESCAPED_SIZE(MAX_FILENAME)];
        if (!selected_escaped(escaped, sizeof(escaped))) return;
        if (!expand_placeholders(input, escaped, cmd, sizeof(cmd))) {
            set_error(T("コマンドが長すぎます", "The command is too long"));
            return;
        }
    } else {
        snprintf(cmd, sizeof(cmd), "%s", input);
    }
    run_command(cmd, true);
    sync_cwd();       /* コマンドが mv/rm で表示中のフォルダを動かしている場合がある */
    prune_marks();    /* マークしたものを消した・動かしたかもしれない */
    reload_entries();
}

/* ! の入力。コマンド行の上に、前に打ったコマンドの一覧を出す（新しいものほど下）。打った文字を含むものだけに絞り、
   ↑↓・ホイール・クリックで選んだものを入力欄に入れる（そのまま Enter で実行、続けて直してもよい） */
static bool input_command(char *buf, int max_len) {
    char typed[MAX_CMD] = "";   /* 自分で打った文字列。選んでいる間も絞り込みはこれで行う */
    int sel = 0;                /* 0 = 打っている文字列、1 = いちばん新しいもの、2 = その前… */
    bool ok = false;
    buf[0] = '\0';
    load_history();
    curs_set(1);
    while (1) {
        const char *hits[MAX_HISTORY];
        int n = 0;
        for (int i = history_count - 1; i >= 0; i--)
            if (strstr(history[i], typed)) hits[n++] = history[i];

        draw_screen();
        int rows = n < HISTORY_ROWS ? n : HISTORY_ROWS;
        if (rows > LINES - 5) rows = LINES - 5;
        int top = sel > rows ? sel - rows : 0;   /* いちばん下の行が hits[top] */
        int bottom = LINES - 4, w = 24;
        if (rows > 0) {
            for (int r = 0; r < rows; r++)
                if (str_cols(hits[top + r]) + 4 > w) w = str_cols(hits[top + r]) + 4;
            if (w > COLS) w = COLS;
            for (int r = 0; r < rows; r++) {
                if (top + r + 1 == sel) attron(A_REVERSE);
                mvhline(bottom - r, 1, ' ', w - 2);
                mvaddstr_clip(bottom - r, 2, w - 4, hits[top + r]);
                attroff(A_REVERSE);
            }
            draw_box(bottom - rows, 0, rows + 2, w, T("履歴", "History"));
        }
        draw_input("!", buf, n > 0 ? T(" ↑↓:履歴 Enter:実行 ESC:取消 ", " ↑↓:History Enter:Run ESC:Cancel ") : T(" Enter:実行 ESC:取消 ",
                " Enter:Run ESC:Cancel "));
        show_screen();

        int ch = getch(), next = sel;
        if (ch == 27) break;
        if (ch == '\n' || ch == KEY_ENTER) { ok = true; break; }
        if (ch == KEY_UP || ch == 16) next++;            /* 16 = Ctrl-p */
        else if (ch == KEY_DOWN || ch == 14) next--;     /* 14 = Ctrl-n */
        else if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) != OK) continue;
            if (is_right_click(ev.bstate)) break;
            if (wheel_dir(ev.bstate)) next -= wheel_dir(ev.bstate);
            else if (is_left_click(ev.bstate) && ev.x < w && ev.y <= bottom && ev.y > bottom - rows)
                next = top + bottom - ev.y + 1;
        } else if (edit_input(buf, max_len, ch)) {
            snprintf(typed, sizeof(typed), "%s", buf);
            sel = 0;
            continue;
        }
        if (next < 0 || next > n || next == sel) continue;
        sel = next;
        snprintf(buf, max_len, "%s", sel ? hits[sel - 1] : typed);
    }
    curs_set(0);
    return ok;
}

/* ! キー: コマンド行でシェルコマンドを入力して実行する */
static void run_user_command(void) {
    char input[MAX_CMD];
    if (!input_command(input, sizeof(input))) return;
    if (input[0] == '\0') return;
    run_shell(input);
}

/* 選択中の項目を new_name に変える（:rename 名前 と r の入力後の共通処理） */
static void rename_to(const char *new_name) {
    FileEntry *e = selected();
    if (!e || is_parent(e)) { set_error(T("名前を変更できません", "This cannot be renamed")); return; }
    if (new_name[0] == '\0' || strcmp(new_name, e->name) == 0) return;
    char old_path[MAX_PATH];
    entry_path(e->name, old_path, sizeof(old_path));
    if (rename(e->name, new_name) != 0) {
        set_error(T("名前の変更に失敗しました", "Could not rename it"));
        reload_entries();
    } else {
        int m = mark_index(old_path); /* マークも新しい名前に付け替える */
        if (m >= 0) entry_path(new_name, marks[m], MAX_PATH);
        reload_select(new_name); /* 名前が変わっても同じファイルにカーソルを残す */
    }
}

static void rename_selected(void) {
    FileEntry *e = selected();
    if (!e || is_parent(e)) { set_error(T("名前を変更できません", "This cannot be renamed")); return; }
    char new_name[MAX_FILENAME];
    if (!input_string("Rename to: ", new_name, sizeof(new_name), e->name)) return;
    rename_to(new_name);
}

/* :mkdir / :touch。作ったものにカーソルを合わせる */
static void create_entry(const char *name, bool is_dir) {
    if (name[0] == '\0') { set_error(is_dir ? T("使い方: :mkdir 名前", "Usage: :mkdir NAME") : T("使い方: :touch 名前",
            "Usage: :touch NAME")); return; }
    bool ok;
    if (is_dir) {
        ok = (mkdir(name, 0755) == 0);
    } else { /* 既にあれば touch と同じく更新日時だけ変える */
        int fd = open(name, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOCTTY, 0644);
        ok = (fd >= 0 && futimens(fd, NULL) == 0);
        if (fd >= 0) close(fd);
    }
    if (!ok) { set_error(T("作成できません: %s (%s)", "Cannot create %s (%s)"), name, strerror(errno)); return; }
    reload_select(name);
    set_status(is_dir ? T("ディレクトリを作成: %s", "Folder created: %s") : T("ファイルを作成: %s", "File created: %s"), name);
}

/* ---- ファイル操作（コピー・移動・削除）--------------------------------------
   外部コマンドに任せず1ファイルずつ自前で処理する。進み具合（バイト数・ファイル数）を数えて画面中央に出し、
   処理の合間にキーを覗いて ESC で中止できるようにするため */

typedef struct {
    const char *verb;            /* "コピー" / "移動" / "削除" */
    long long total_bytes, done_bytes;
    long total_files, done_files;
    int item, items;             /* 何件目の項目か */
    char current[MAX_PATH];      /* いま扱っているもの（表示用） */
    long started, last_draw;
    bool shown;                  /* 進み具合の枠を出したか（すぐ終わる操作では出さない） */
    bool cancelled;
    int errors;
} Progress;

static Progress prog;

static void progress_begin(const char *verb, int items) {
    memset(&prog, 0, sizeof(prog));
    prog.verb = verb;
    prog.items = items;
    prog.started = now_ms();
}

static void draw_progress(void) {
    int w = COLS - 4 < 64 ? COLS - 4 : 64, h = 7;
    if (w < 20) w = 20;
    int y = (LINES - h) / 2, x = (COLS - w) / 2, inner = w - 4;
    if (y < 0) y = 0;
    if (x < 0) x = 0;
    for (int r = 1; r < h - 1; r++) mvhline(y + r, x + 1, ' ', w - 2);
    draw_box(y, x, h, w, NULL);

    char line[MAX_LINE];
    snprintf(line, sizeof(line), T("%s中  %d/%d 件", "%s  %d/%d"), prog.verb, prog.item, prog.items);
    attron(A_BOLD);
    mvaddstr_clip(y + 1, x + 2, inner, line);
    attroff(A_BOLD);
    char cur[MAX_PATH + 8], tilde[MAX_PATH + 2];
    tilde_path(prog.current, tilde, sizeof(tilde));
    path_for_display(tilde, cur, sizeof(cur), inner);  /* 末尾（ファイル名）を残す */
    mvaddstr_clip(y + 2, x + 2, inner, cur);

    /* バイト数が分かればバイトで、なければファイル数で割合を出す */
    double ratio = prog.total_bytes > 0 ? (double)prog.done_bytes / (double)prog.total_bytes
                 : prog.total_files > 0 ? (double)prog.done_files / (double)prog.total_files : 0;
    if (ratio > 1) ratio = 1;
    int bar_w = inner - 6;
    if (bar_w > 0) {
        int fill = (int)(ratio * bar_w);
        move(y + 3, x + 2);
        attron(A_REVERSE);
        for (int i = 0; i < fill; i++) addch(' ');
        attroff(A_REVERSE);
        attron(A_DIM);
        for (int i = fill; i < bar_w; i++) add_wch(wide_cell(BOX_SHADE));
        attroff(A_DIM);
        mvprintw(y + 3, x + 2 + bar_w + 1, "%3d%%", (int)(ratio * 100));
    }
    char done[16], total[16];
    format_size((off_t)prog.done_bytes, done, sizeof(done));
    format_size((off_t)prog.total_bytes, total, sizeof(total));
    if (prog.total_bytes > 0)
        snprintf(line, sizeof(line), T("%s / %s   %ld / %ld ファイル",
                "%s / %s   %ld / %ld files"), done, total, prog.done_files, prog.total_files);
    else
        snprintf(line, sizeof(line), T("%ld / %ld ファイル", "%ld / %ld files"), prog.done_files, prog.total_files);
    mvaddstr_clip(y + 4, x + 2, inner, line);
    attron(A_DIM);
    mvaddstr_clip(y + 5, x + w - 2 - str_cols(T("ESC:中止", "ESC:Stop")), inner, T("ESC:中止", "ESC:Stop"));
    attroff(A_DIM);
    show_screen();
}

/* 処理の合間に呼ぶ。0.1 秒ごとに枠を描き直し、ESC / q / Ctrl-C を見つけたら中止にする。
   最初の 0.3 秒は枠を出さない（すぐ終わる操作でちらつかせない）。中止になっていれば true。
   キーは待たずに覗くだけ: timeout(0) で読んで、すぐ timeout(-1) に戻す（決まりごと 11 の例外） */
static bool progress_tick(void) {
    long t = now_ms();
    if (t - prog.last_draw < 100) return prog.cancelled;
    prog.last_draw = t;
    timeout(0);
    int ch;
    while ((ch = getch()) != ERR) {
        if (ch == 27 || ch == 'q' || ch == 3) prog.cancelled = true;
        else if (ch == KEY_MOUSE) { MEVENT ev; getmouse(&ev); }
        else if (ch == KEY_RESIZE && prog.shown) draw_screen();
    }
    timeout(-1);
    if (!prog.shown && t - prog.started >= 300) {
        prog.shown = true;
        draw_screen();   /* 背景は操作を始めた時点の一覧 */
    }
    if (prog.shown) draw_progress();
    return prog.cancelled;
}

static void progress_set_current(const char *path) {
    snprintf(prog.current, sizeof(prog.current), "%s", path);
}

/* nftw のコールバックはユーザーデータを取れないので、走査中の状態は prog と以下の変数に置く */
static bool walk_counted;   /* remove_tree: 進み具合に数え、中止を受け付けるか */

static int scan_cb(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)path; (void)type; (void)ftw;
    if (S_ISREG(st->st_mode)) prog.total_bytes += st->st_size;
    prog.total_files++;
    if ((prog.total_files & 255) == 0 && progress_tick()) return 1;
    return 0;
}

/* path の下のファイル数と合計バイト数を prog に足す（リンクは辿らない）。中止されたら false */
static bool scan_tree(const char *path) {
    progress_set_current(path);
    nftw(path, scan_cb, 32, FTW_PHYS);
    return !prog.cancelled;
}

static int remove_cb(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st; (void)type; (void)ftw;
    if (walk_counted && progress_tick()) return 1;
    if (remove(path) != 0) prog.errors++;
    if (walk_counted) { prog.done_files++; progress_set_current(path); }
    return 0;
}

/* path を消す。ディレクトリは中身ごと（下から順に）、シンボリックリンクはリンク自体だけ。
   counted なら進み具合に数え、ESC で途中で止められる（止めた時点までは消える）。消えたら true */
static bool remove_tree(const char *path, bool counted) {
    struct stat st;
    if (lstat(path, &st) != 0) return true;
    walk_counted = counted;
    if (S_ISDIR(st.st_mode)) nftw(path, remove_cb, 32, FTW_DEPTH | FTW_PHYS);
    else if (remove(path) == 0) { if (counted) prog.done_files++; }
    else prog.errors++;
    return lstat(path, &st) != 0;
}

/* 通常ファイルを1つコピーする。中止されたら途中までのものを消して false */
static bool copy_file(const char *src, const char *dst, const struct stat *st) {
    static char buf[256 * 1024];
    int in = open(src, O_RDONLY | O_CLOEXEC | O_NOCTTY);
    if (in < 0) return false;
    int out = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOCTTY, 0600);
    if (out < 0) { close(in); return false; }
    bool ok = true;
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = (n == 0); break; }
        for (ssize_t off = 0; off < n; ) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { ok = false; break; }
            off += w;
        }
        if (!ok) break;
        prog.done_bytes += n;
        if (progress_tick()) { ok = false; break; }
    }
    if (ok) {
        if (fchown(out, st->st_uid, st->st_gid) != 0) { /* 他人のファイルは自分のものになる（cp と同じ） */ }
        fchmod(out, st->st_mode & 07777);
        struct timespec times[2] = {st->st_atim, st->st_mtim};
        futimens(out, times);
    }
    close(in);
    if (close(out) != 0) ok = false;
    if (!ok) unlink(dst);
    return ok;
}

/* src を dst へ丸ごとコピーする（cp -a 相当: 権限・更新時刻・リンクをそのまま）。
   途中で失敗したものは prog.errors に数えて続ける。中止されたら false */
static bool copy_tree(const char *src, const char *dst) {
    struct stat st;
    progress_set_current(src);
    if (lstat(src, &st) != 0) { prog.errors++; return !prog.cancelled; }
    bool ok = true;
    if (S_ISLNK(st.st_mode)) {
        char target[PATH_MAX];
        ssize_t n = readlink(src, target, sizeof(target) - 1);
        ok = n >= 0;
        if (ok) { target[n] = '\0'; ok = symlink(target, dst) == 0; }
        if (ok) {
            if (lchown(dst, st.st_uid, st.st_gid) != 0) { /* 所有者を変えられなくても続ける */ }
            struct timespec times[2] = {st.st_atim, st.st_mtim};
            utimensat(AT_FDCWD, dst, times, AT_SYMLINK_NOFOLLOW);
        }
    } else if (S_ISDIR(st.st_mode)) {
        ok = mkdir(dst, 0700) == 0;     /* 中を書き終えるまでは自分だけが書ける権限にしておく */
        DIR *d = ok ? opendir(src) : NULL;
        if (ok && !d) ok = false;
        struct dirent *de;
        while (d && (de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char s2[PATH_MAX], d2[PATH_MAX];
            snprintf(s2, sizeof(s2), "%s/%s", src, de->d_name);
            snprintf(d2, sizeof(d2), "%s/%s", dst, de->d_name);
            if (!copy_tree(s2, d2)) break;  /* 中止 */
        }
        if (d) closedir(d);
        if (ok) {
            if (chown(dst, st.st_uid, st.st_gid) != 0) { /* 同上 */ }
            chmod(dst, st.st_mode & 07777);
            struct timespec times[2] = {st.st_atim, st.st_mtim};
            utimensat(AT_FDCWD, dst, times, 0);
        }
    } else if (S_ISREG(st.st_mode)) {
        ok = copy_file(src, dst, &st);
    } else if (S_ISFIFO(st.st_mode)) {
        ok = mkfifo(dst, st.st_mode & 07777) == 0;
    } else {
        ok = false;                     /* デバイス・ソケットはコピーしない */
    }
    if (!ok && !prog.cancelled) prog.errors++;
    prog.done_files++;
    return !prog.cancelled;
}

/* d。マークがあればマークした全部、なければ選択中の項目を（確認してから）消す */
static void delete_selected(void) {
    static char paths[MAX_MARKS][MAX_PATH];
    int n = target_paths(paths);
    if (n == 0) return;
    bool ok_to_go;
    if (n == 1) {
        struct stat st;
        bool recursive = lstat(paths[0], &st) == 0 && S_ISDIR(st.st_mode);
        ok_to_go = confirm(draw_ui, recursive ? "Delete %s/ (recursive)?" : "Delete %s?", short_path(paths[0]));
    } else {
        ok_to_go = confirm(draw_ui, "Delete %d marked items? (folders recursive)", n);
    }
    if (!ok_to_go) return;

    progress_begin(T("削除", "Deleting"), n);
    for (int i = 0; i < n && !prog.cancelled; i++) scan_tree(paths[i]);
    int removed = 0;
    for (int i = 0; i < n && !prog.cancelled; i++) {
        prog.item = i + 1;
        if (remove_tree(paths[i], true)) removed++;
    }
    prune_marks();
    sync_cwd();       /* マークの中に表示中のフォルダ（の親）があったかもしれない */
    reload_entries();
    if (prog.cancelled) set_error(T("中止しました（%d 件は削除済み）", "Stopped (%d already deleted)"), removed);
    else if (removed < n || prog.errors) set_error(T("%d 件の削除に失敗しました", "%d could not be deleted"), n - removed);
    else if (n > 1) set_status(T("%d 件を削除しました", "%d deleted"), n);
}

/* Space: 選択中の項目のマークを付け外しして1つ下へ（続けて押すと下へ伸ばしていける） */
static void toggle_mark(int count) {
    for (int i = 0; i < count; i++) {
        FileEntry *e = selected();
        if (!e) return;
        if (!is_parent(e) && !set_mark(e, !is_marked(e))) {
            set_error(T("マークは %d 件までです", "Up to %d items can be marked"), MAX_MARKS);
            return;
        }
        if (current_selection + 1 < entry_count) jump_cursor(current_selection + 1);
    }
}

/* %: 表示中の項目（絞り込み中なら一致したもの）を全部マーク。全部付いていれば全部外す */
static void mark_all(void) {
    bool all = true;
    for (int i = 0; i < entry_count; i++)
        if (!is_parent(&entries[i]) && !is_marked(&entries[i])) { all = false; break; }
    for (int i = 0; i < entry_count; i++) {
        if (is_parent(&entries[i])) continue;
        if (!set_mark(&entries[i], !all)) { set_error(T("マークは %d 件までです",
                "Up to %d items can be marked"), MAX_MARKS); return; }
    }
}

static void clear_marks(void) {
    mark_count = 0;
    set_status(T("マークを解除しました", "Marks cleared"));
}

/* c / x: 対象を覚える。マークは外す（貼り付け待ちはステータスラインに出る） */
static void clip_set(bool cut) {
    int n = target_paths(clip_paths);
    if (n == 0) return;
    clip_count = n;
    clip_cut = cut;
    mark_count = 0;
    if (n == 1) set_status(T("%s: %s（貼り付け先で p）", "%s: %s (go to a folder and press p)"), cut ? T("切り取り", "Cut") : T("コピー",
            "Copy"), short_path(clip_paths[0]));
    else        set_status(T("%d 件を%s（貼り付け先で p）", "%d to %s (go to a folder and press p)"), n, cut ? T("切り取り", "move") : T("コピー",
            "copy"));
}

/* 同じフォルダにコピーするときの別名: main.c → main_copy.c → main_copy2.c ... */
static void copy_name(const char *name, char *out, size_t out_size) {
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) dot = name + strlen(name); /* 拡張子なし・.bashrc のような名前 */
    int base = (int)(dot - name);
    struct stat st;
    for (int i = 1; i < 1000; i++) {
        char num[8] = "";
        if (i > 1) snprintf(num, sizeof(num), "%d", i);
        snprintf(out, out_size, "%.*s_copy%s%s", base, name, num, dot);
        if (lstat(out, &st) != 0) return;
    }
}

/* 上書きの確認に出す「ここにあるもの / 貼り付けるもの」の大きさと日時 */
static void describe_for_conflict(const char *label, const char *path, char *out, size_t out_size) {
    struct stat st;
    if (lstat(path, &st) != 0) { snprintf(out, out_size, "%s: -", label); return; }
    char size[16], when[20];
    if (S_ISDIR(st.st_mode)) snprintf(size, sizeof(size), "<DIR>");
    else format_size(st.st_size, size, sizeof(size));
    format_time(st.st_mtime, when, sizeof(when));
    snprintf(out, out_size, "%s: %-7s %s", label, size, when);
}

/* p: 覚えたものを cwd へコピー / 移動する。
   先に、同じ名前があるものを1件ずつ「上書き / 飛ばす / 残りも全部上書き / 残りは全部飛ばす / 中止」で聞き、
   答え終わってから進み具合を出しながら処理する（ESC で中止。途中のものは消して元は残す） */
static void paste_clipboard(void) {
    if (clip_count == 0) { set_error(T("貼り付けるものがありません（c でコピー、x で切り取り）",
            "Nothing to paste (c copies, x cuts)")); return; }
    enum { DO_SKIP, DO_PUT, DO_OVERWRITE };
    static int action[MAX_MARKS];
    static char dst[MAX_MARKS][MAX_FILENAME * 2];
    int conflicts = 0, asked = 0, all = 0;   /* all: 'a' なら残りも上書き、'n' なら残りは飛ばす */
    struct stat st;
    for (int i = 0; i < clip_count; i++) {
        const char *name = strrchr(clip_paths[i], '/') + 1;
        char here[MAX_PATH];
        entry_path(name, here, sizeof(here));
        snprintf(dst[i], sizeof(dst[i]), "%s", name);
        action[i] = DO_PUT;
        if (strcmp(here, clip_paths[i]) == 0) {           /* 同じ場所 */
            if (clip_cut) action[i] = DO_SKIP; else copy_name(name, dst[i], sizeof(dst[i]));
        } else if (lstat(name, &st) == 0) {
            action[i] = DO_OVERWRITE;
            conflicts++;
        }
    }
    for (int i = 0; i < clip_count; i++) {
        if (action[i] != DO_OVERWRITE) continue;
        asked++;
        int ans = all;
        if (!ans) {
            char msg[MAX_FILENAME * 2 + 64], here_s[64], new_s[64];
            snprintf(msg, sizeof(msg), "\"%s\" already exists (%d/%d)", dst[i], asked, conflicts);
            describe_for_conflict(T("ここにあるもの", "Already here"), dst[i], here_s, sizeof(here_s));
            describe_for_conflict(T("貼り付けるもの", "To be pasted"), clip_paths[i], new_s, sizeof(new_s));
            const char *info[] = {here_s, new_s, T("A: 残りも全部上書き   N: 残りは全部飛ばす",
                    "A: overwrite all the rest   N: skip all the rest"), NULL};
            static const char *const labels[] = {"[O]verwrite", "[S]kip", "[A]ll", "[N]one", "[C]ancel"};
            static const int keys[] = {'o', 's', 'a', 'n', 'c'};
            ans = choose(draw_ui, msg, conflicts > 1 ? info : (const char *const[]){here_s, new_s, NULL},
                         labels, keys, conflicts > 1 ? 5 : 3, 's', 'c');
            if (ans == 'c') { set_status(T("貼り付けを取り消しました", "Paste cancelled")); return; } /* 何もしない */
            if (ans == 'a' || ans == 'n') all = ans;
        }
        if (ans == 's' || ans == 'n') action[i] = DO_SKIP;
    }

    /* 量を数える（同じディスク内の移動は名前の付け替えだけなので数えない） */
    struct stat here_st;
    stat(".", &here_st);
    progress_begin(clip_cut ? T("移動", "Moving") : T("コピー", "Copying"), clip_count);
    for (int i = 0; i < clip_count && !prog.cancelled; i++) {
        if (action[i] == DO_SKIP) continue;
        if (clip_cut && lstat(clip_paths[i], &st) == 0 && st.st_dev == here_st.st_dev) continue;
        scan_tree(clip_paths[i]);
    }

    int done = 0, failed = 0, skipped = 0;
    char first[MAX_FILENAME * 2] = "";
    static bool moved[MAX_MARKS];
    for (int i = 0; i < clip_count; i++) {
        moved[i] = false;
        prog.item = i + 1;
        if (prog.cancelled) continue;
        const char *src = clip_paths[i];
        if (action[i] == DO_SKIP) { skipped++; continue; }
        if (lstat(src, &st) != 0) { failed++; continue; }  /* 元が無くなっている */
        /* フォルダをそれ自身の中へは入れられない（cwd が src かその下） */
        size_t sl = strlen(src);
        if (S_ISDIR(st.st_mode) && strncmp(current_path, src, sl) == 0 &&
            (current_path[sl] == '\0' || current_path[sl] == '/')) { failed++; continue; }
        if (action[i] == DO_OVERWRITE) {
            progress_set_current(dst[i]);
            if (!remove_tree(dst[i], false)) { failed++; continue; }
        }
        int errors_before = prog.errors;
        bool ok;
        if (clip_cut && rename(src, dst[i]) == 0) {
            ok = true;
        } else if (clip_cut && errno != EXDEV) {
            ok = false;
        } else {
            /* コピー（別のディスクへの移動もコピーしてから元を消す） */
            copy_tree(src, dst[i]);
            if (prog.cancelled) { remove_tree(dst[i], false); continue; } /* 途中までのものは残さない */
            ok = prog.errors == errors_before;
            if (ok && clip_cut) ok = remove_tree(src, false);
        }
        if (!ok) { failed++; continue; }
        done++;
        moved[i] = clip_cut;
        if (!first[0]) snprintf(first, sizeof(first), "%s", dst[i]);
    }
    /* 移動できたものだけ覚えておく先から外す（飛ばした・失敗した・中止したものは残すので、やり直せる） */
    if (clip_cut) {
        int k = 0;
        for (int i = 0; i < clip_count; i++)
            if (!moved[i]) { if (k != i) memcpy(clip_paths[k], clip_paths[i], MAX_PATH); k++; }
        clip_count = k;
    }
    const char *verb = clip_cut ? T("移動", "moved") : T("コピー", "copied");
    prune_marks();
    reload_select(first);
    if (prog.cancelled) set_error(T("中止しました（%d 件は%s済み）", "Stopped (%d already %s)"), done, verb);
    else if (failed) set_error(T("%d 件を%sしました（%d 件は失敗、%d 件は飛ばしました）",
            "%d %s (%d failed, %d skipped)"), done, verb, failed, skipped);
    else if (skipped && !done) set_status(T("何も%sしませんでした（%d 件は飛ばしました）", "Nothing %s (%d skipped)"), verb, skipped);
    else if (skipped) set_status(T("%d 件を%sしました（%d 件は飛ばしました）", "%d %s (%d skipped)"), done, verb, skipped);
    else set_status(T("%d 件を%sしました", "%d %s"), done, verb);
}

/* 現在のディレクトリを name で登録する（:bookmark 名前 と B の入力後の共通処理） */
static void add_bookmark_as(const char *given) {
    if (bookmark_count >= MAX_BOOKMARKS) {
        set_error(T("ブックマークが上限 (%d件) です", "Up to %d bookmarks can be kept"), MAX_BOOKMARKS);
        return;
    }
    char name[MAX_FILENAME];
    snprintf(name, sizeof(name), "%s", given);
    if (name[0] == '\0') return;
    /* 保存形式が名前<TAB>パスなので、区切り文字は空白に潰す */
    for (char *p = name; *p; p++) if (*p == '\t' || *p == '\n') *p = ' ';

    snprintf(bookmarks[bookmark_count].name, MAX_FILENAME, "%s", name);
    snprintf(bookmarks[bookmark_count].path, MAX_PATH, "%s", current_path);
    bookmark_count++;
    if (save_bookmarks()) set_status(T("ブックマークに追加: %s", "Bookmark added: %s"), name);
    else {
        bookmark_count--; /* 保存できないなら追加しなかったことにする */
        set_error(T("ブックマークを保存できません", "Cannot save the bookmarks"));
    }
}

static void add_bookmark(void) {
    if (bookmark_count >= MAX_BOOKMARKS) {
        set_error(T("ブックマークが上限 (%d件) です", "Up to %d bookmarks can be kept"), MAX_BOOKMARKS);
        return;
    }
    char dir_copy[MAX_PATH], name[MAX_FILENAME];
    snprintf(dir_copy, sizeof(dir_copy), "%s", current_path);
    if (!input_string("Bookmark name: ", name, sizeof(name), basename(dir_copy))) return;
    add_bookmark_as(name);
}

/* 選択中の項目を開く（ディレクトリなら移動、ファイルなら less） */
static void open_selected(void) {
    FileEntry *e = selected();
    if (!e) return;
    if (e->is_dir) change_dir(e->name);
    else           run_with_arg("less +g --", e->name);
}

/* 確認1回（`sync_cwd` + `dir_changed` + 必要なら読み直し）にかかった時間から次の間隔を決める。
   NFS や sshfs のような遅いファイルシステムでは倍々に伸ばして負荷を下げ、
   速くなったら基本間隔まで半分ずつ戻す */
static void adjust_auto_interval(long cost_ms) {
    if (cost_ms >= AUTO_SLOW_MS) {
        auto_interval_ms *= 2;
        if (auto_interval_ms > AUTO_RELOAD_MAX_MS) auto_interval_ms = AUTO_RELOAD_MAX_MS;
    } else if (auto_interval_ms > AUTO_RELOAD_MS) {
        auto_interval_ms /= 2;
        if (auto_interval_ms < AUTO_RELOAD_MS) auto_interval_ms = AUTO_RELOAD_MS;
    }
}

/* ホームディレクトリへ移動する */
static void go_home(void) {
    const char *home = getenv("HOME");
    if (home) change_dir(home);
    else set_error(T("HOME が設定されていません", "HOME is not set"));
}

/* 手動の再読み込み（Ctrl-R / R / F5）。場所が変わっていればそのメッセージを優先する */
static void reload_command(void) {
    if (!sync_cwd()) set_status(T("再読み込みしました", "Reloaded"));
    reload_entries();
}

/* 自動再読み込みの1回ぶん。画面を描き直す必要があれば true */
static bool auto_reload_tick(void) {
    long started = now_ms();
    int prev_interval = auto_interval_ms;
    /* sync_cwd() が真なら場所が変わっているので dir_changed() は見るまでもない */
    bool changed = sync_cwd() || dir_changed();
    if (changed) reload_entries();
    adjust_auto_interval(now_ms() - started);
    /* 変化がなくても、ヘッダに出す間隔が変わったら描き直す */
    return changed || auto_interval_ms != prev_interval;
}

/* 自動再読み込みを切り替える */
static void toggle_auto_reload(void) {
    auto_reload = !auto_reload;
    auto_interval_ms = AUTO_RELOAD_MS;
    if (auto_reload) {
        reload_entries(); /* 直前の変更を取り込み、mtime の基準を作り直す */
        set_status(T("自動再読み込み: ON（%d秒ごと）", "Auto reload: on (every %d s)"), AUTO_RELOAD_MS / 1000);
    } else {
        set_status(T("自動再読み込み: OFF", "Auto reload: off"));
    }
}

/* 隠しファイルの表示を切り替える。カーソルは同じファイルに残す（隠れたら近くの行へ） */
static void toggle_hidden(void) {
    show_hidden = !show_hidden;
    reload_entries();
    set_status(show_hidden ? T("隠しファイル: 表示", "Hidden files: shown") : T("隠しファイル: 非表示", "Hidden files: not shown"));
}

/* 選択中の項目の絶対パスをクリップボードへ送る（y）。端末の OSC 52 を使うので、
   SSH 越しでも手元のクリップボードに入る（端末が対応していれば。tmux では set-clipboard が要る） */
static void yank_path(void) {
    static char paths[MAX_MARKS][MAX_PATH];
    int n = target_paths(paths);
    if (n == 0) return;
    /* 1件なら実体のパス（リンク・.. を解決）。マークした複数は1行に1つ */
    size_t cap = (size_t)n * MAX_PATH + 1, used = 0;
    char *text = malloc(cap), *b64 = malloc(cap / 3 * 4 + 8);
    if (!text || !b64) { free(text); free(b64); set_error(T("メモリが足りません", "Out of memory")); return; }
    if (n == 1 && realpath(paths[0], text)) used = strlen(text);
    else
        for (int i = 0; i < n; i++)
            used += (size_t)snprintf(text + used, cap - used, "%s%s", i ? "\n" : "", paths[i]);
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < used; i += 3) {
        unsigned v = (unsigned char)text[i] << 16;
        if (i + 1 < used) v |= (unsigned char)text[i + 1] << 8;
        if (i + 2 < used) v |= (unsigned char)text[i + 2];
        b64[o++] = tbl[(v >> 18) & 63];
        b64[o++] = tbl[(v >> 12) & 63];
        b64[o++] = i + 1 < used ? tbl[(v >> 6) & 63] : '=';
        b64[o++] = i + 2 < used ? tbl[v & 63] : '=';
    }
    b64[o] = '\0';
    printf("\033]52;c;%s\a", b64); /* ncurses を通さず端末へ直接送る（画面には何も出ない） */
    fflush(stdout);
    if (n == 1) set_status(T("パスをコピー: %s（端末が OSC 52 に対応していれば）",
            "Path copied: %s (if the terminal supports OSC 52)"), text);
    else set_status(T("%d 件のパスをコピーしました（端末が OSC 52 に対応していれば）",
            "%d paths copied (if the terminal supports OSC 52)"), n);
    free(text);
    free(b64);
}

/* 右ペインのプレビューを切り替える */
static void toggle_preview(void) {
    show_preview = !show_preview;
    clamp_view();
    if (show_preview && COLS < PREVIEW_MIN_COLS)
        set_status(T("プレビュー: ON（端末の幅が %d 桁以上のときに出ます）",
                "Preview: on (shown when the terminal has %d or more columns)"), PREVIEW_MIN_COLS);
    else
        set_status(show_preview ? T("プレビュー: 表示", "Preview: on") : T("プレビュー: 非表示", "Preview: off"));
}

/* マウス操作の有効/無効を切り替える */
static void toggle_mouse(void) {
    set_mouse(!mouse_enabled);
    set_status(mouse_enabled ? T("マウス操作: 有効", "Mouse: on")
                             : T("マウス操作: 無効（端末の範囲選択・コピーが使えます）",
                                     "Mouse: off (the terminal can select and copy text)"));
}

/* 一覧画面のマウス操作: クリックで選択、ダブルクリックで開く、
   右クリックで親ディレクトリへ、ホイールでスクロール */
static void handle_mouse(void) {
    MEVENT ev;
    if (getmouse(&ev) != OK) return;

    int wheel = wheel_dir(ev.bstate);
    if (wheel != 0) { wheel_move(wheel * WHEEL_LINES); return; }
    if (is_right_click(ev.bstate)) { go_parent(); return; }
    if (!is_left_click(ev.bstate)) return;

    /* 左ペインの一覧の行だけ拾う。枠・検索欄・プレビュー・ステータスライン・空行のクリックは無視 */
    int row = ev.y - LIST_TOP;
    if (row < 0 || row >= visible_rows() || ev.x < 1 || ev.x >= list_width() - 1) return;
    int idx = scroll_offset + row;
    if (idx >= entry_count) return;

    current_selection = idx;
    if (is_double_click(idx)) open_selected();
}

/* ファジー検索モード（/ と f）。打つたびに絞り込み、一致の良い順に並べる。
   Enter で開く: フォルダならそこへ入って検索を続け、ファイルなら絞り込んだままノーマルモードに戻って開く。
   Ctrl-f は開かずに絞り込んだままノーマルモードへ（そこから d・r などをする用）。
   ESC は取り消し: 同じフォルダにいれば入る前の絞り込みとカーソルに戻し、移動した後なら絞り込みを解除する */
static void search_mode(void) {
    char before[sizeof(filter_text)], before_name[MAX_FILENAME] = "", before_path[MAX_PATH];
    snprintf(before, sizeof(before), "%s", filter_text);
    snprintf(before_path, sizeof(before_path), "%s", current_path);
    FileEntry *e = selected();
    if (e) snprintf(before_name, sizeof(before_name), "%s", e->name);

    input_mode = MODE_INSERT;
    snprintf(search_query, sizeof(search_query), "%s", filter_text); /* 今の絞り込みの続きから打つ */
    status_msg[0] = '\0';
    curs_set(1);
    while (1) {
        draw_ui();
        timeout(picture_waiting() ? PICTURE_WAIT_MS : -1);
        int ch = getch();
        timeout(-1);
        if (ch == ERR) { load_picture(); continue; }
        int i = (int)strlen(search_query);
        if (ch == 27) {
            if (strcmp(current_path, before_path) == 0) {
                set_filter(before);
                select_name(before_name);
            } else {
                set_filter("");
            }
            break;
        }
        if (ch == 6) break;                                                   /* Ctrl-f */
        if (ch == '\n' || ch == KEY_ENTER) {
            FileEntry *cur = selected();
            if (!cur) continue;
            if (cur->is_dir) { /* 入った先で続けて絞り込める */
                if (is_parent(cur)) go_parent(); else change_dir(cur->name);
                search_query[0] = '\0';
                continue;
            }
            curs_set(0);
            input_mode = MODE_NORMAL;
            open_selected();
            break;
        }
        switch (ch) {
            case KEY_UP: case 16: case KEY_BTAB: move_cursor(-1); continue;    /* Ctrl-p */
            case KEY_DOWN: case 14: case '\t':  move_cursor(+1); continue;    /* Ctrl-n */
            case KEY_NPAGE: wheel_move(+visible_rows()); continue;
            case KEY_PPAGE: wheel_move(-visible_rows()); continue;
            case KEY_MOUSE: /* ダブルクリックでフォルダに入ると絞り込みが解除されるので取り直す */
                handle_mouse();
                snprintf(search_query, sizeof(search_query), "%s", filter_text);
                continue;
            case KEY_RESIZE: forget_picture(); clamp_view(); continue;
            case 20: toggle_preview(); continue;                              /* Ctrl-t */
            case 21: i = 0; break;                                            /* Ctrl-u */
            case 23:                                                          /* Ctrl-w */
                while (i > 0 && search_query[i - 1] == ' ') i--;
                while (i > 0 && search_query[i - 1] != ' ') i = utf8_prev(search_query, i);
                break;
            case KEY_BACKSPACE: case 127: case 8:
                if (i == 0) continue;
                i = utf8_prev(search_query, i);
                break;
            default:
                /* UTF-8 はバイト単位で届くので 255 まで受け付ける */
                if (ch < 32 || ch >= 256 || i >= (int)sizeof(search_query) - 1) continue;
                search_query[i++] = (char)ch;
                break;
        }
        search_query[i] = '\0';
        /* 多バイト文字の途中のバイトでは絞り込まない */
        if (mbstowcs(NULL, search_query, 0) != (size_t)-1) set_filter(search_query);
    }
    curs_set(0);
    input_mode = MODE_NORMAL;
    search_query[0] = '\0';
}

/* g（Goto メニュー） */
static void goto_menu(void) {
    const MenuItem items[] = {
        {'g', T("先頭へ", "Top")},        {'e', T("末尾へ", "Bottom")},
        {'t', T("画面の上端へ", "Top of the screen")},  {'c', T("画面の中央へ", "Middle of the screen")}, {'b', T("画面の下端へ",
                "Bottom of the screen")},
        {'h', T("ホーム (~) へ", "Home (~)")}, {'/', T("ルート (/) へ", "Root (/)")},
        {'r', T("gt で開く", "Open with gt")},
    };
    int rows = visible_rows(), shown = entry_count - scroll_offset;
    if (shown > rows) shown = rows;
    switch (menu_popup("Goto", "g", items, (int)(sizeof(items) / sizeof(items[0])))) {
        case 'g': jump_cursor(0); break;
        case 'e': jump_cursor(entry_count - 1); break;
        case 't': jump_cursor(scroll_offset); break;
        case 'c': jump_cursor(scroll_offset + (shown - 1) / 2); break;
        case 'b': jump_cursor(scroll_offset + shown - 1); break;
        case 'h': go_home(); break;
        case '/': change_dir("/"); break;
        case 'r': open_with(GT_BIN, false); break;
    }
}

/* name が "q|quit" のような | 区切りの別名のどれかと一致するか */
static bool is_cmd(const char *name, const char *aliases) {
    size_t n = strlen(name);
    for (const char *p = aliases; *p; ) {
        size_t len = strcspn(p, "|");
        if (len == n && strncmp(p, name, n) == 0) return true;
        p += len;
        if (*p == '|') p++;
    }
    return false;
}

/* ":" の後に打ったコマンドを実行する */
static void execute_command(char *line) {
    char *cmd = line + strspn(line, " \t");
    size_t len = strlen(cmd);
    while (len > 0 && (cmd[len - 1] == ' ' || cmd[len - 1] == '\t')) cmd[--len] = '\0';
    if (cmd[0] == '\0') return;
    if (cmd[0] == '!') { run_shell(cmd + 1 + strspn(cmd + 1, " \t")); return; } /* :!ls */

    char *arg = cmd + strcspn(cmd, " \t");
    if (*arg) { *arg++ = '\0'; arg += strspn(arg, " \t"); }

    if (is_cmd(cmd, "q|quit|q!|quit!|wq|x|exit")) {
        quit_requested = true;
    } else if (is_cmd(cmd, "cd")) {
        if (arg[0] == '\0') { go_home(); return; }
        char path[MAX_PATH];
        const char *home = getenv("HOME");
        if (arg[0] == '~' && (arg[1] == '\0' || arg[1] == '/') && home)
            snprintf(path, sizeof(path), "%s%s", home, arg + 1);
        else
            snprintf(path, sizeof(path), "%s", arg);
        change_dir(path);
    } else if (is_cmd(cmd, "sh|shell|run")) {
        run_shell(arg);
    } else if (is_cmd(cmd, "mkdir|md")) {
        create_entry(arg, true);
    } else if (is_cmd(cmd, "touch|new")) {
        create_entry(arg, false);
    } else if (is_cmd(cmd, "rename|mv")) {
        if (arg[0]) rename_to(arg); else rename_selected();
    } else if (is_cmd(cmd, "delete|rm|del")) {
        delete_selected();
    } else if (is_cmd(cmd, "e|edit|open|o")) {
        if (arg[0]) run_tool(EDITOR_BIN, arg); else open_with(EDITOR_BIN, true);
    } else if (is_cmd(cmd, "sort")) {
        if (is_cmd(arg, "name|n")) set_sort(SORT_NAME);
        else if (is_cmd(arg, "size|s")) set_sort(SORT_SIZE);
        else if (is_cmd(arg, "time|t|mtime")) set_sort(SORT_TIME);
        else set_error(T("使い方: :sort name|size|time", "Usage: :sort name|size|time"));
    } else if (is_cmd(cmd, "bookmark|bm")) {
        if (arg[0]) add_bookmark_as(arg); else add_bookmark();
    } else if (is_cmd(cmd, "bookmarks|bms")) {
        bookmark_menu();
    } else if (is_cmd(cmd, "reload|rl")) {
        reload_command();
    } else if (is_cmd(cmd, "hidden")) {
        toggle_hidden();
    } else if (is_cmd(cmd, "copy|cp")) {
        clip_set(false);
    } else if (is_cmd(cmd, "cut")) {
        clip_set(true);
    } else if (is_cmd(cmd, "paste")) {
        paste_clipboard();
    } else if (is_cmd(cmd, "yank|y")) {
        yank_path();
    } else if (is_cmd(cmd, "preview")) {
        toggle_preview();
    } else if (is_cmd(cmd, "auto")) {
        toggle_auto_reload();
    } else if (is_cmd(cmd, "mouse")) {
        toggle_mouse();
    } else if (is_cmd(cmd, "help|h")) {
        show_help();
    } else {
        set_error(T("不明なコマンド: %s（:help で一覧）", "Unknown command: %s (:help lists them)"), cmd);
    }
}

/* ":" コマンド行 */
static void command_mode(void) {
    char line[MAX_CMD];
    if (!input_string(":", line, sizeof(line), NULL)) return;
    execute_command(line);
}

/* ---- 起動・終了 --------------------------------------------------------- */

/* fd ! 用: 前回終了時のディレクトリを読み出す */
static bool load_last_dir(char *buf, size_t buf_size) {
    char path[MAX_PATH];
    home_path(path, sizeof(path), LASTDIR_FILE);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = false;
    if (fgets(buf, (int)buf_size, f)) {
        buf[strcspn(buf, "\n")] = '\0';
        ok = (buf[0] != '\0');
    }
    fclose(f);
    return ok;
}

static void save_last_dir(void) {
    if (!ensure_data_dir()) return;
    char path[MAX_PATH];
    home_path(path, sizeof(path), LASTDIR_FILE);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%s\n", current_path);
    fclose(f);
}

/* 起動時の開始ディレクトリを決める */
static void init_start_dir(int argc, char *argv[]) {
    if (getcwd(current_path, sizeof(current_path)) == NULL)
        snprintf(current_path, sizeof(current_path), "/");
    if (argc <= 1) return;

    /* 読み込みは main() が1回だけ行うので、ここでは移動だけする */
    if (strcmp(argv[1], "!") != 0) {
        set_current_dir(argv[1]); /* 失敗したら理由が status に入る */
        return;
    }
    char saved[MAX_PATH];
    if (load_last_dir(saved, sizeof(saved)) && set_current_dir(saved))
        set_status(T("前回のフォルダから再開: %s", "Back in the last folder: %s"), current_path);
    else
        set_error(T("前回のフォルダを復元できませんでした", "Could not go back to the last folder"));
}

int main(int argc, char *argv[]) {
    init_language();
    set_escdelay(25);
    initscr();
    noecho();
    cbreak();
    keypad(stdscr, TRUE);
    curs_set(0);
    /* クリック合成をやめて押下を即座に届ける（合成待ちの体感遅延をなくす） */
    mouseinterval(0);
    set_mouse(true);
    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(1, COLOR_BLUE, -1);   /* ディレクトリ */
        init_pair(2, COLOR_GREEN, -1);  /* 実行ファイル */
        init_pair(3, COLOR_CYAN, -1);   /* シンボリックリンク */
        init_pair(4, COLOR_RED, -1);    /* リンク切れ・エラー */
        init_pair(5, COLOR_YELLOW, -1); /* 検索文字列・一致した文字・メニューのキー */
        init_pair(9, COLOR_MAGENTA, -1); /* マークした項目 */
        /* ステータスラインとモード表示 (NOR / INS)。256色なら落ち着いた色にする */
        bool rich = COLORS >= 256;
        init_pair(6, rich ? 252 : COLOR_BLACK, rich ? 236 : COLOR_WHITE);  /* ステータスライン */
        init_pair(7, rich ? 235 : COLOR_BLACK, rich ? 147 : COLOR_BLUE);   /* NOR */
        init_pair(8, rich ? 235 : COLOR_BLACK, rich ? 114 : COLOR_GREEN);  /* INS */
    }

    take_over_old_data();
    init_start_dir(argc, argv);
    load_bookmarks();
    load_entries();
    draw_ui();

    int count = 0; /* 5j のような回数指定 */
    while (!quit_requested) {
        /* 自動再読み込み中だけ read_key を待たせない。他の画面に影響させないよう即座に戻す */
        timeout(picture_waiting() ? PICTURE_WAIT_MS : auto_reload ? auto_interval_ms : -1);
        int ch = read_key();
        timeout(-1);
        if (ch == ERR && picture_waiting()) { load_picture(); draw_ui(); continue; }
        if (ch == ERR) { /* 入力なしで時間切れ = 変更を確認するタイミング */
            if (auto_reload_tick()) draw_ui();
            continue;
        }
        if (ch == 'q') break;
        status_msg[0] = '\0';
        if (ch >= '0' && ch <= '9' && (count > 0 || ch != '0')) {
            if (count < 10000) count = count * 10 + (ch - '0');
            snprintf(pending_keys, sizeof(pending_keys), "%d", count);
            draw_ui();
            continue;
        }
        int n = count > 0 ? count : 1;
        bool had_count = count > 0;
        count = 0;
        pending_keys[0] = '\0';
        if (ch == 27) {
            if (had_count) { draw_ui(); continue; }   /* 回数の取り消しだけ */
            if (filter_text[0]) set_filter("");       /* 絞り込み → マーク → 終了 の順に解いていく */
            else if (mark_count > 0) clear_marks();
            else break;
            draw_ui();
            continue;
        }

        switch (ch) {
            case KEY_UP:   case 'k': move_cursor(-n); break;
            case KEY_DOWN: case 'j': move_cursor(+n); break;
            case '\n': case KEY_ENTER: case 'l': case KEY_RIGHT:
                open_selected();
                break;
            case KEY_BACKSPACE: case 127: case 8: case 'h': case KEY_LEFT:
                go_parent();
                break;
            case 4:  wheel_move(+visible_rows() / 2); break;                 /* Ctrl-d */
            case 21: wheel_move(-visible_rows() / 2); break;                 /* Ctrl-u */
            case KEY_NPAGE: case 6: wheel_move(+visible_rows()); break;      /* Ctrl-f */
            case KEY_PPAGE: case 2: wheel_move(-visible_rows()); break;      /* Ctrl-b */
            case KEY_HOME:  jump_cursor(0); break;
            case KEY_END:   jump_cursor(entry_count - 1); break;
            case ' ': toggle_mark(n); break;
            case '%': mark_all(); break;
            case 'g': goto_menu(); break;
            case '/': case 'f': search_mode(); break;
            case ':': command_mode(); break;
            /* ファイル操作 */
            case 'c': clip_set(false); break;
            case 'x': clip_set(true); break;
            case 'p': paste_clipboard(); break;
            case 'r': rename_selected(); break;
            case 'd': delete_selected(); break;
            case '!': run_user_command(); break;
            case 'y': yank_path(); break;
            case 'e': open_with(EDITOR_BIN, true); break;
            case 'b': bookmark_menu(); break;
            case 'B': add_bookmark(); break;
            /* 並び順・表示の切り替え */
            case 'n': set_sort(SORT_NAME); break;
            case 's': set_sort(SORT_SIZE); break;
            case 't': set_sort(SORT_TIME); break;
            case '.': toggle_hidden(); break;
            case 'v': case 20: toggle_preview(); break;                /* Ctrl-t */
            case 'a': toggle_auto_reload(); break;
            case 'm': toggle_mouse(); break;
            case 'R': case 18: case KEY_F(5): reload_command(); break; /* Ctrl-R / F5 */
            case KEY_F(1): case '?': show_help(); break;
            case KEY_MOUSE: handle_mouse(); break;
            case KEY_RESIZE: forget_picture(); clamp_view(); break;
        }
        draw_ui();
    }

    save_last_dir();
    endwin();
    return 0;
}
