#define _GNU_SOURCE
#include "picture.h"
#include <poll.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* ---- 読み込み（stb_image.h）---------------------------------------------- */

/* 大きな写真は読むのに何秒もかかることがあるので、途中でキーが押されたらやめる。stb_image にはやめる方法がないので、
   ファイルを読む関数から longjmp で抜け、確保していたメモリはここで覚えておいた一覧から返す */
typedef union Block {
    struct { union Block *prev, *next; size_t size; } link;
    max_align_t align;
} Block;
static Block *blocks;

static void *pic_malloc(size_t n) {
    Block *b = malloc(sizeof(Block) + n);
    if (!b) return NULL;
    b->link.prev = NULL;
    b->link.next = blocks;
    b->link.size = n;
    if (blocks) blocks->link.prev = b;
    blocks = b;
    return b + 1;
}

static void pic_free(void *p) {
    if (!p) return;
    Block *b = (Block *)p - 1;
    if (b->link.prev) b->link.prev->link.next = b->link.next;
    else blocks = b->link.next;
    if (b->link.next) b->link.next->link.prev = b->link.prev;
    free(b);
}

static void *pic_realloc(void *p, size_t n) {
    void *q = pic_malloc(n);
    if (q && p) {
        size_t old = ((Block *)p - 1)->link.size;
        memcpy(q, p, old < n ? old : n);
        pic_free(p);
    }
    return q;
}

/* 形式は、頭の印で見分けられるものだけ（TGA は印がなく、ただのバイナリを画像と取り違える） */
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_ONLY_PNM
#define STBI_ONLY_PSD
#define STBI_MALLOC(n)     pic_malloc(n)
#define STBI_REALLOC(p, n) pic_realloc(p, n)
#define STBI_FREE(p)       pic_free(p)
#ifdef __MONOCS__
#define STBI_NO_SIMD       /* Monocs のコンパイラに arm_neon.h はない */
#endif
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_image.h"
#pragma GCC diagnostic pop

/* これより点の多い画像は読まない（読むのに 1 点 4 バイト使う） */
#define MAX_POINTS (36 * 1000 * 1000)

typedef struct {
    FILE *f;
    jmp_buf stop;
    long checked;
} Reader;

static long clock_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int rd_read(void *user, char *data, int size) {
    Reader *r = user;
    long t = clock_ms();
    if (t - r->checked >= 20) {
        r->checked = t;
        if (poll(&(struct pollfd){STDIN_FILENO, POLLIN, 0}, 1, 0) > 0) longjmp(r->stop, 1);
    }
    return (int)fread(data, 1, (size_t)size, r->f);
}
static void rd_skip(void *user, int n) { fseek(((Reader *)user)->f, n, SEEK_CUR); }
static int rd_eof(void *user) { return feof(((Reader *)user)->f); }

/* スマホの写真は、横向きのまま「こちらが上」という印（EXIF の Orientation。1〜8）が付いている */
static int orientation(FILE *f) {
    static unsigned char b[65536];
    rewind(f);
    size_t n = fread(b, 1, sizeof(b), f), i = 2;
    rewind(f);
    if (n < 4 || b[0] != 0xFF || b[1] != 0xD8) return 1;
    while (i + 10 < n && b[i] == 0xFF && b[i + 1] != 0xDA) {
        size_t len = (size_t)b[i + 2] << 8 | b[i + 3];
        if (b[i + 1] != 0xE1 || memcmp(b + i + 4, "Exif\0\0", 6) != 0) { i += 2 + len; continue; }
        const unsigned char *t = b + i + 10, *end = b + (i + 2 + len < n ? i + 2 + len : n);
        if (end - t < 8) return 1;
        bool le = t[0] == 'I';
#define U16(p) (le ? (p)[0] | (p)[1] << 8 : (p)[0] << 8 | (p)[1])
#define U32(p) (le ? (uint32_t)U16(p) | (uint32_t)U16((p) + 2) << 16 : (uint32_t)U16(p) << 16 | (uint32_t)U16((p) + 2))
        size_t room = (size_t)(end - t), at = U32(t + 4);
        if (at > room || room - at < 2) return 1;
        int entries = U16(t + at);
        for (at += 2; entries-- > 0 && room - at >= 12; at += 12)
            if (U16(t + at) == 0x0112) {
                int v = U16(t + at + 8);
                return v >= 1 && v <= 8 ? v : 1;
            }
        return 1;
    }
    return 1;
}

bool picture_info(const char *path, int *w, int *h) {
    FILE *f = fopen(path, "rbe");
    if (!f) return false;
    int n;
    bool ok = stbi_info_from_file(f, w, h, &n) && *w > 0 && *h > 0;
    if (ok && orientation(f) >= 5) { int t = *w; *w = *h; *h = t; }
    fclose(f);
    return ok;
}

/* ---- 端末に聞く ---------------------------------------------------------- */

static enum { G_BLOCKS, G_SIXEL } gfx;
static int cell_w = 10, cell_h = 20;    /* 1文字の大きさ（点）。答えない端末ではこの大きさとみなす */
static bool asked;

void picture_ask_again(void) { asked = false; }

void picture_ask(char *extra, size_t size) {
    char s[256];
    size_t n = 0, kept = 0;
    if (size) extra[0] = '\0';
    if (asked) return;
    asked = true;
    /* 1文字の大きさ（16t）、できること（DA1。どの端末も答えるので、これが届いたら終わり） */
    static const char q[] = "\033[16t\033[c";
    if (write(STDOUT_FILENO, q, sizeof(q) - 1) < 0) return;
    bool sixel = false, done = false;
    long end = clock_ms() + 700;
    while (!done && clock_ms() < end) {
        char c;
        if (poll(&(struct pollfd){STDIN_FILENO, POLLIN, 0}, 1, 50) <= 0) continue;
        if (read(STDIN_FILENO, &c, 1) != 1) break;
        if (n == 0 && c != '\033') {            /* 答えではないキー */
            if (kept + 1 < size) { extra[kept++] = c; extra[kept] = '\0'; }
            continue;
        }
        s[n++] = c;
        if (n < 3) { if (n == 2 && c != '[') n = 0; continue; }
        if ((c < '@' || c > '~') && n < sizeof(s) - 1) continue;
        s[n] = '\0';
        int h, w;
        if (c == 't' && sscanf(s, "\033[6;%d;%dt", &h, &w) == 2 && h >= 6 && h <= 100 && w >= 3 && w <= 60) {
            cell_h = h;
            cell_w = w;
        } else if (c == 'c' && s[2] == '?') {   /* ESC [ ? 62 ; 4 ; … c の 4 が Sixel */
            for (char *p = strchr(s, ';'); p; p = strchr(p + 1, ';')) if (atoi(p + 1) == 4) sixel = true;
            done = true;
        }
        n = 0;
    }
    const char *e = getenv("FD_GRAPHICS");      /* 試すとき・答えが正しくない端末のため */
    if (e) sixel = strcmp(e, "sixel") == 0;
    gfx = sixel ? G_SIXEL : G_BLOCKS;
}

/* ---- 縮める・向きを直す --------------------------------------------------- */

/* RGBA を平均しながら縮めて RGB に。透ける所は白に重ねる */
static uint8_t *shrink(const uint8_t *src, int w, int h, int dw, int dh) {
    uint8_t *dst = malloc((size_t)dw * dh * 3), *o = dst;
    for (int y = 0; dst && y < dh; y++) {
        int y0 = (int)((int64_t)y * h / dh), y1 = (int)((int64_t)(y + 1) * h / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < dw; x++) {
            int x0 = (int)((int64_t)x * w / dw), x1 = (int)((int64_t)(x + 1) * w / dw);
            if (x1 <= x0) x1 = x0 + 1;
            uint64_t sum[3] = {0}, n = (uint64_t)(x1 - x0) * (y1 - y0);
            for (int j = y0; j < y1; j++) {
                const uint8_t *p = src + ((size_t)j * w + x0) * 4;
                for (int i = x0; i < x1; i++, p += 4) {
                    uint32_t a = p[3], white = 255 - a;
                    for (int k = 0; k < 3; k++) sum[k] += white ? p[k] * a / 255 + white : p[k];
                }
            }
            for (int k = 0; k < 3; k++) *o++ = (uint8_t)((sum[k] + n / 2) / n);
        }
    }
    return dst;
}

/* EXIF の向き o の絵（w × h）を正しい向きにした新しい絵。5〜8 では縦横が入れ替わる */
static uint8_t *turn(const uint8_t *src, int w, int h, int o) {
    int dw = o >= 5 ? h : w, dh = o >= 5 ? w : h;
    uint8_t *dst = malloc((size_t)w * h * 3);
    for (int y = 0; dst && y < dh; y++)
        for (int x = 0; x < dw; x++) {
            int sx = o >= 5 ? y : x, sy = o >= 5 ? x : y;
            if (o == 2 || o == 3 || o == 7 || o == 8) sx = w - 1 - sx;
            if (o == 3 || o == 4 || o == 6 || o == 7) sy = h - 1 - sy;
            memcpy(dst + ((size_t)y * dw + x) * 3, src + ((size_t)sy * w + sx) * 3, 3);
        }
    return dst;
}

/* ---- 256 色に減らす（中央値で分ける方法）---------------------------------- */

typedef struct { uint32_t n, sum[3]; } Bin;             /* 各色 5 ビットのます。入った点の数と、色の合計 */
typedef struct { int from, to, axis, size; uint32_t n; } Group;
#define BINS (1 << 15)
static Bin bins[BINS];
static uint16_t order[BINS];                            /* 使っているますの番号 */
static int sort_axis;

static int part(int b, int axis) { return b >> (10 - axis * 5) & 31; }
static int bin_of(const uint8_t *p) { return p[0] >> 3 << 10 | p[1] >> 3 << 5 | p[2] >> 3; }
static int by_axis(const void *a, const void *b) {
    return part(*(const uint16_t *)a, sort_axis) - part(*(const uint16_t *)b, sort_axis);
}

/* いちばん広がっている色の向きと、その広さ */
static void measure(Group *g) {
    int lo[3] = {31, 31, 31}, hi[3] = {0}, best = 0;
    g->n = 0;
    for (int i = g->from; i < g->to; i++) {
        g->n += bins[order[i]].n;
        for (int a = 0; a < 3; a++) {
            int v = part(order[i], a);
            if (v < lo[a]) lo[a] = v;
            if (v > hi[a]) hi[a] = v;
        }
    }
    for (int a = 1; a < 3; a++) if (hi[a] - lo[a] > hi[best] - lo[best]) best = a;
    g->axis = best;
    g->size = hi[best] - lo[best];
}

/* rgb の n 点を、color の番号 index にする */
static void reduce(const uint8_t *rgb, size_t n, uint8_t *index, uint8_t color[256][3]) {
    static Group group[256];
    static uint8_t map[BINS];
    int used = 0, groups = 1;
    memset(bins, 0, sizeof(bins));
    for (size_t i = 0; i < n; i++) {
        const uint8_t *p = rgb + i * 3;
        Bin *b = &bins[bin_of(p)];
        b->n++;
        for (int a = 0; a < 3; a++) b->sum[a] += p[a];
    }
    for (int i = 0; i < BINS; i++) if (bins[i].n) order[used++] = (uint16_t)i;
    group[0] = (Group){.to = used};
    measure(&group[0]);
    while (groups < 256) {
        int best = -1;
        double score = 0;
        for (int i = 0; i < groups; i++) {
            double s = (double)group[i].n * group[i].size * group[i].size;
            if (s > score) { score = s; best = i; }
        }
        if (best < 0) break;
        Group *g = &group[best];
        sort_axis = g->axis;
        qsort(order + g->from, (size_t)(g->to - g->from), sizeof(*order), by_axis);
        uint32_t half = 0;
        int at = g->from + 1;
        half = bins[order[g->from]].n;
        while (at < g->to - 1 && half + bins[order[at]].n <= g->n / 2) half += bins[order[at++]].n;
        group[groups] = (Group){.from = at, .to = g->to};
        g->to = at;
        measure(g);
        measure(&group[groups++]);
    }
    for (int i = 0; i < groups; i++) {
        uint64_t sum[3] = {0}, count = 0;
        for (int k = group[i].from; k < group[i].to; k++) {
            const Bin *b = &bins[order[k]];
            count += b->n;
            for (int a = 0; a < 3; a++) sum[a] += b->sum[a];
            map[order[k]] = (uint8_t)i;
        }
        for (int a = 0; a < 3; a++) color[i][a] = count ? (uint8_t)(sum[a] / count) : 0;
    }
    for (size_t i = 0; i < n; i++) index[i] = map[bin_of(rgb + i * 3)];
}

/* ---- 端末に送る文字列 ------------------------------------------------------ */

typedef struct { char *s; size_t len, size; bool failed; } Text;

static void put(Text *t, const char *s, size_t n) {
    if (t->failed) return;
    if (t->len + n > t->size) {
        size_t size = (t->len + n) * 2 + 4096;
        char *p = realloc(t->s, size);
        if (!p) { t->failed = true; return; }
        t->s = p;
        t->size = size;
    }
    memcpy(t->s + t->len, s, n);
    t->len += n;
}

static void putf(Text *t, const char *fmt, ...) {
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    put(t, b, (size_t)n);
}

static void put_run(Text *t, int bits, int n) {
    char c = (char)('?' + bits);
    if (n > 3) putf(t, "!%d%c", n, c);
    else while (n-- > 0) put(t, &c, 1);
}

/* Sixel: 縦 6 点ずつの帯を、色ごとに「どの点に打つか」の文字で並べる */
static bool make_sixel(Text *t, const uint8_t *rgb, int w, int h) {
    uint8_t (*color)[3] = calloc(256, 3);
    uint8_t *index = malloc((size_t)w * h), *bits = malloc((size_t)w * 256);
    if (!color || !index || !bits) { free(color); free(index); free(bits); return false; }
    reduce(rgb, (size_t)w * h, index, color);
    bool defined[256] = {false};
    putf(t, "\033P0;1q\"1;1;%d;%d", w, h);
    for (int y = 0; y < h; y += 6) {
        int first[256], last[256], n = 0;
        uint8_t list[256];
        bool seen[256] = {false};
        for (int r = 0; r < 6 && y + r < h; r++) {
            const uint8_t *p = index + (size_t)(y + r) * w;
            for (int x = 0; x < w; x++) {
                int c = p[x];
                if (!seen[c]) {
                    seen[c] = true;
                    list[n++] = (uint8_t)c;
                    memset(bits + (size_t)c * w, 0, (size_t)w);
                    first[c] = last[c] = x;
                }
                bits[(size_t)c * w + x] |= (uint8_t)(1 << r);
                if (x < first[c]) first[c] = x;
                if (x > last[c]) last[c] = x;
            }
        }
        for (int i = 0; i < n; i++) {
            int c = list[i];
            const uint8_t *b = bits + (size_t)c * w, *k = color[c];
            if (i) put(t, "$", 1);
            if (defined[c]) putf(t, "#%d", c);
            else putf(t, "#%d;2;%d;%d;%d", c, (k[0] * 100 + 127) / 255, (k[1] * 100 + 127) / 255, (k[2] * 100 + 127) / 255);
            defined[c] = true;
            put_run(t, 0, first[c]);
            for (int x = first[c], e; x <= last[c]; x = e) {
                for (e = x + 1; e <= last[c] && b[e] == b[x]; e++) {}
                put_run(t, b[x], e - x);
            }
        }
        if (y + 6 < h) put(t, "-", 1);
    }
    put(t, "\033\\", 2);
    free(color);
    free(index);
    free(bits);
    return true;
}

/* 1文字を上下2つの点として、「▀」の文字の色と地の色で出す（w × h は桁 × 行の2倍） */
static void make_blocks(Text *t, const uint8_t *rgb, int w, int h) {
    for (int y = 0; y < h; y += 2) {
        for (int x = 0; x < w; x++) {
            const uint8_t *a = rgb + ((size_t)y * w + x) * 3, *b = a + (size_t)w * 3;
            putf(t, "\033[38;2;%d;%d;%dm", a[0], a[1], a[2]);
            if (y + 1 < h) putf(t, "\033[48;2;%d;%d;%dm", b[0], b[1], b[2]);
            else put(t, "\033[49m", 5);
            put(t, "▀", strlen("▀"));
        }
        putf(t, "\033[0m\033[%dD\033[B", w);
    }
}

PictureResult picture_make(const char *path, int cols, int rows, char **out, size_t *len) {
    static Reader r;            /* longjmp の後も値が決まっているように static */
    static const stbi_io_callbacks io = {rd_read, rd_skip, rd_eof};
    int w, h, n;
    r.f = fopen(path, "rbe");
    if (!r.f) return PICTURE_FAILED;
    int o = orientation(r.f);
    if (!stbi_info_from_file(r.f, &w, &h, &n) || (int64_t)w * h > MAX_POINTS) { fclose(r.f); return PICTURE_FAILED; }
    rewind(r.f);
    r.checked = 0;
    if (setjmp(r.stop)) {
        while (blocks) pic_free(blocks + 1);
        fclose(r.f);
        return PICTURE_STOPPED;
    }
    uint8_t *src = stbi_load_from_callbacks(&io, &r, &w, &h, &n, 4);
    fclose(r.f);
    if (!src) return PICTURE_FAILED;

    /* 枠に収まる大きさ（向きを直した後で測る。広げはしない）。▀ の1点は 1桁 × 半行 */
    bool side = o >= 5, blk = gfx == G_BLOCKS;
    double uw = blk ? cell_w : 1, uh = blk ? cell_h / 2.0 : 1;
    double iw = side ? h : w, ih = side ? w : h, k = 1;
    if (iw * k > (double)cols * cell_w) k = (double)cols * cell_w / iw;
    if (ih * k > (double)rows * cell_h) k = (double)rows * cell_h / ih;
    int dw = (int)(iw * k / uw), dh = (int)(ih * k / uh);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    uint8_t *rgb = side ? shrink(src, w, h, dh, dw) : shrink(src, w, h, dw, dh);
    stbi_image_free(src);
    if (rgb && o > 1) {
        uint8_t *t = side ? turn(rgb, dh, dw, o) : turn(rgb, dw, dh, o);
        free(rgb);
        rgb = t;
    }
    Text t = {0};
    bool ok = rgb != NULL;
    if (ok && blk) make_blocks(&t, rgb, dw, dh);
    else if (ok) ok = make_sixel(&t, rgb, dw, dh);
    free(rgb);
    if (!ok || t.failed) { free(t.s); return PICTURE_FAILED; }
    *out = t.s;
    *len = t.len;
    return PICTURE_OK;
}
