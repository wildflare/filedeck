#!/usr/bin/env python3
# 画像のプレビューの試験: Sixel の出る端末のまねの中で fd を動かし、出た絵を元の画像と比べる。消し残し・重なりも見る
#   python3 tests/picture_test.py [FD]     要るもの: python3-numpy、python3-pil
import codecs, fcntl, os, pty, re, select, shutil, struct, sys, tempfile, termios, time, unicodedata
import numpy as np
from PIL import Image, ImageOps

FD = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'fd'))
CW, CH = 8, 16

class Term:
    """文字のますと絵の点。文字を書いた・消したますの絵は消える"""
    def __init__(s, cols, rows, sixel=True):
        s.sixel, s.buf, s.reply, s.images = sixel, '', b'', 0
        s.size(cols, rows)
    def size(s, cols, rows):
        s.cols, s.rows, s.x, s.y, s.save, s.bg, s.top, s.end = cols, rows, 0, 0, (0, 0), None, 0, rows
        s.text = np.full((rows, cols), ' ', object); s.back = np.full((rows, cols), None, object)
        s.img = np.full((rows * CH, cols * CW), -1, np.int64)
    def blank(s, y, x0, x1):
        s.text[y, x0:x1] = ' '; s.back[y, x0:x1] = None; s.img[y * CH:(y + 1) * CH, x0 * CW:x1 * CW] = -1
    def put(s, c):
        w = 2 if unicodedata.east_asian_width(c) in 'WF' else 1
        if s.x + w > s.cols: s.x = 0; s.y = min(s.y + 1, s.rows - 1)
        s.blank(s.y, s.x, s.x + w); s.text[s.y, s.x] = s.last = c; s.back[s.y, s.x] = s.bg
        if w == 2: s.text[s.y, s.x + 1] = ''
        s.x += w
    def feed(s, d):
        s.buf += d
        while s.buf:
            b = s.buf
            if b[0] != '\x1b':
                s.buf = b[1:]
                if b[0] == '\n': s.y = min(s.y + 1, s.rows - 1)
                elif b[0] == '\r': s.x = 0
                elif b[0] == '\b': s.x = max(0, s.x - 1)
                elif b[0] >= ' ': s.put(b[0])
                continue
            if len(b) < 3 and b[1:2] not in ('7', '8', '=', '>', 'M'): return
            if b[1] == 'P':
                e = b.find('\x1b\\')
                if e < 0: return
                s.sixels(b[2:e]); s.buf = b[e + 2:]
            elif b[1] == '[':
                m = re.match(r'\x1b\[([?>=]?)([0-9;:]*)[ -/]*([@-~])', b)
                if not m: return
                s.buf = b[m.end():]; s.csi(*m.groups())
            elif b[1] in '()': s.buf = b[3:]
            else:
                if b[1] == '7': s.save = s.x, s.y
                if b[1] == '8': s.x, s.y = s.save
                s.buf = b[2:]
    def csi(s, pre, arg, f):
        a = [int(v or 0) for v in re.split('[;:]', arg)] if arg else []
        n = max(a[0], 1) if a else 1
        if pre == '?' and f in 'hl' and 1049 in a:
            for y in range(s.rows): s.blank(y, 0, s.cols)
        if pre: return
        if f == 'H': s.y, s.x = min(n, s.rows) - 1, min((a + [1, 1])[1] or 1, s.cols) - 1
        elif f == 'G': s.x = min(n, s.cols) - 1
        elif f == 'd': s.y = min(n, s.rows) - 1
        elif f == 'A': s.y = max(0, s.y - n)
        elif f == 'B': s.y = min(s.rows - 1, s.y + n)
        elif f == 'C': s.x = min(s.cols - 1, s.x + n)
        elif f == 'D': s.x = max(0, s.x - n)
        elif f == 'X': s.blank(s.y, s.x, min(s.cols, s.x + n))
        elif f == 'K': s.blank(s.y, 0 if a and a[0] else s.x, s.x + 1 if a and a[0] == 1 else s.cols)
        elif f == 'J':
            if not (a and a[0] == 2): s.blank(s.y, s.x, s.cols)
            for y in range(0 if a and a[0] == 2 else s.y + 1, s.rows): s.blank(y, 0, s.cols)
        elif f == 'r': s.top, s.end = (a[0] - 1, a[1]) if len(a) == 2 else (0, s.rows); s.x = s.y = 0
        elif f in 'STLM':       # 画面を送る。絵も一緒に動く
            top = s.y if f in 'LM' else s.top; n = min(n, s.end - top)
            for p, k in (s.text, 1), (s.back, 1), (s.img, CH):
                part = p[top * k:s.end * k].copy()
                if f in 'SM': p[top * k:(s.end - n) * k] = part[n * k:]
                else: p[(top + n) * k:s.end * k] = part[:len(part) - n * k]
            for y in range(s.end - n, s.end) if f in 'SM' else range(top, top + n): s.blank(y, 0, s.cols)
        elif f in 'P@':         # 行の中を詰める・空ける。絵も一緒に動く
            x, n = s.x, min(n, s.cols - s.x)
            for p, k in (s.text[s.y:s.y + 1], 1), (s.back[s.y:s.y + 1], 1), (s.img[s.y * CH:(s.y + 1) * CH], CW):
                part = p[:, x * k:].copy()
                if f == 'P': p[:, x * k:(s.cols - n) * k] = part[:, n * k:]
                else: p[:, (x + n) * k:] = part[:, :part.shape[1] - n * k]
            s.blank(s.y, *((s.cols - n, s.cols) if f == 'P' else (x, x + n)))
        elif f == 'b':
            for _ in range(n): s.put(s.last)
        elif f == 'm':
            if a[:2] == [48, 2]: s.bg = tuple(a[2:5])
            elif not a or a[0] in (0, 49): s.bg = None
        elif f == 'c': s.reply += b'\x1b[?61;4;6;22c' if s.sixel else b'\x1b[?61;6;22c'
        elif f == 't' and a == [16]: s.reply += b'\x1b[6;%d;%dt' % (CH, CW)
        elif f not in 'hlt': raise Exception('知らない命令 ' + repr((pre, arg, f)))
    def sixels(s, d):
        s.images += 1
        body = d.split('q', 1)[1]; m = re.match(r'"1;1;(\d+);(\d+)', body); w, h = int(m[1]), int(m[2])
        x0, y0 = s.x * CW, s.y * CH
        assert x0 + w <= s.cols * CW and y0 + h <= s.rows * CH, '絵が画面からはみ出した'
        pal, col, x, y = {}, 0, 0, 0
        for m in re.finditer(r'#(\d+)((?:;\d+)*)|!(\d+)([?-~])|([?-~])|([$-])', body[m.end():]):
            if m[1]:
                col = int(m[1])
                if m[2]: v = [int(q) for q in m[2].split(';')[2:]]; pal[col] = sum(round(c * 2.55) << 16 - 8 * i for i, c in enumerate(v))
            elif m[6]: x, y = 0, y + (6 if m[6] == '-' else 0)
            else:
                n, bits = (int(m[3]), ord(m[4]) - 63) if m[3] else (1, ord(m[5]) - 63)
                for r in range(6):
                    if bits >> r & 1: s.img[y0 + y + r, x0 + x:x0 + x + n] = pal[col]
                x += n

class App:
    def __init__(s, folder, cols=100, rows=30, sixel=True):
        s.t = Term(cols, rows, sixel); s.dec = codecs.getincrementaldecoder('utf-8')('replace')
        s.pid, s.f = pty.fork()
        if s.pid == 0:
            time.sleep(.1)
            os.environ.update(TERM='xterm-256color', HOME=folder + '/home', LANG='ja_JP.UTF-8', LC_ALL=''); os.environ.pop('FD_GRAPHICS', None)
            os.execv(FD, ['fd', folder + '/pics'])
        fcntl.ioctl(s.f, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))
        s.wait()
    def wait(s, quiet=.45, most=15):
        end = time.time() + most; last = time.time()
        while time.time() < end and time.time() - last < quiet:
            if select.select([s.f], [], [], .02)[0]:
                try: d = os.read(s.f, 65536)
                except OSError: return
                s.t.feed(s.dec.decode(d)); last = time.time()
                if s.t.reply: os.write(s.f, s.t.reply); s.t.reply = b''
    def key(s, k, **o): os.write(s.f, k.encode()); s.wait(**o)
    def go(s, name):            # 検索で、その名前に
        s.key('/' + name); s.key('\x06')
    def line(s, text): return any(text in ''.join(r) for r in s.t.text)
    def size(s, cols, rows):
        fcntl.ioctl(s.f, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0)); s.t.size(cols, rows); s.wait()
    def close(s):
        os.write(s.f, b'\x1b\x1bq'); time.sleep(.2); os.close(s.f); os.waitpid(s.pid, 0)

bad = 0
def check(name, ok, info=''):
    global bad
    bad += not ok
    print('ok:' if ok else 'NG:', name, '' if ok else info)

def shown(app, path):
    """出ている絵が元の画像（向きを直して縮めたもの）と同じか"""
    t = app.t; ys, xs = np.nonzero(t.img >= 0)
    if not len(ys): return False, '絵がない'
    left = t.cols // 2; y0, x0 = 2 * CH, (left + 2) * CW
    im = ImageOps.exif_transpose(Image.open(path)).convert('RGBA'); w, h = im.size
    k = min(1, (t.cols - left - 4) * CW / w, (t.rows - 5) * CH / h); w, h = max(1, int(w * k)), max(1, int(h * k))
    white = Image.new('RGBA', im.size, 'white'); white.alpha_composite(im)
    want = np.asarray(white.convert('RGB').resize((w, h), Image.BOX)).astype(int)
    box = ys.min(), xs.min(), ys.max() - ys.min() + 1, xs.max() - xs.min() + 1
    if box != (y0, x0, h, w): return False, '場所 %s、望み %s' % (box, (y0, x0, h, w))
    got = t.img[y0:y0 + h, x0:x0 + w]
    if (got < 0).any(): return False, '欠けた点 %d' % (got < 0).sum()
    e = np.abs(np.stack([got >> 16, got >> 8 & 255, got & 255], 2) - want).mean()
    return e < 10, '色の差 %.1f' % e

def formats():
    a = App(T)
    for n in ['photo.jpg', 'small.png', 'anim.gif', 'pic.bmp', 'clear.png'] + ['turn%d.jpg' % o for o in range(2, 9)]:
        a.go(n); ok, why = shown(a, P + n); check(n, ok, why); a.key('\x1b')
    a.go('photo.jpg'); check('大きさの説明', a.line('画像 1400×900'))
    a.key('\x1b'); a.go('text.txt'); check('ほかのファイルに移ると消える', (a.t.img < 0).all() and a.line('hello')); a.key('\x1b')
    a.go('data.bin'); check('画像でないバイナリ', a.line('バイナリファイル')); a.key('\x1b')
    a.go('broken.png'); check('壊れた画像', (a.t.img < 0).all() and a.line('表示できません')); a.close()

def moving():
    def same(name, pic='turn6.jpg', ok=True): w = shown(a, P + pic); check(name, ok and w[0], w[1])
    a = App(T); a.go('turn6'); a.key('\x1b'); same('絞り込みを解く')
    a.key('?'); check('ヘルプで消える', (a.t.img < 0).all()); a.key('q'); same('ヘルプから戻る')
    a.key('g'); check('メニューが絵に重なる', not shown(a, P + 'turn6.jpg')[0] and (a.t.img >= 0).any()); a.key('\x1b'); same('メニューを閉じる')
    a.key('d'); check('確認が重なる', a.line('[Y]es') and (a.t.img >= 0).any()); a.key('n'); same('確認を閉じる')
    a.key('v'); check('プレビューを閉じる', (a.t.img < 0).all()); a.key('v'); same('プレビューを開く')
    a.key(' '); a.key('k'); same('マークを付けて戻る'); a.key(':hidden\r'); same('隠しファイルの切り替え')
    a.key('!true\r'); a.key('\r'); same('コマンドから戻る')
    a.size(80, 24); same('窓を小さく'); a.size(130, 40); same('窓を大きく')
    n = a.t.images; a.wait(quiet=2.5); check('放っておいても送り直さない', a.t.images == n, a.t.images - n)
    a.size(100, 24)
    for f in 'aaa1', 'aaa2': open(P + f, 'w').close()
    a.wait(quiet=2.2); same('一覧が下にずれる', ok=a.line('aaa2'))
    for f in 'aaa1', 'aaa2': os.remove(P + f)
    a.wait(quiet=2.2); same('一覧が上にずれる', ok=not a.line('aaa2')); a.key('n'); a.key('s'); same('並べ替え'); a.close()

def others():
    a = App(T); a.go('zz00'); a.key('\x1b'); n = a.t.images
    for _ in range(15): os.write(a.f, b'j'); a.wait(quiet=.04)
    a.wait(); check('続けて動く間は読まない', a.t.images - n <= 2, a.t.images - n); check('止まった所の絵', *shown(a, P + 'zz15.jpg'))
    a.key('k'); n = a.t.images; a.key('j', quiet=.12); check('見たばかりの絵はすぐ出る', a.t.images == n + 1)
    a.go('text.txt'); a.key('\x1b'); a.key('/huge', quiet=.05); a.key('\x06', quiet=.05); a.key('\x1b', quiet=.05); a.wait(quiet=.25, most=.3)
    check('大きな画像を読んでいる途中', a.line('6000×5000') and (a.t.img < 0).all()); t0 = time.time(); os.write(a.f, b'k')
    while a.line('6000×5000') and time.time() - t0 < 5: a.wait(quiet=.02)
    dt = time.time() - t0; check('読んでいる途中でもキーが効く', dt < .3, dt); a.key('j', most=20, quiet=5); check('大きな画像', *shown(a, P + 'huge.jpg')); a.close()
    a = App(T, sixel=False); a.go('photo.jpg'); rows = [r for r in range(30) if '▀' in a.t.text[r]]
    check('Sixel のない端末では ▀', len(rows) > 10 and sum(c == '▀' for c in a.t.text[rows[0]]) == 46 and a.t.images == 0, len(rows))
    a.key('\x1b'); a.go('text.txt'); check('▀ も消える', not a.line('▀')); a.close()

T = tempfile.mkdtemp(); P = T + '/pics/'; os.makedirs(P); os.mkdir(T + '/home')
try:
    yy, xx = np.mgrid[0:900, 0:1400]
    photo = np.stack([xx * 255 // 1399, yy * 255 // 899, 128 + 100 * np.sin(xx / 90) * np.cos(yy / 70)], 2).astype(np.uint8)
    im = Image.fromarray(photo); im.save(P + 'photo.jpg', quality=92); im.resize((120, 90)).save(P + 'small.png')
    im.save(P + 'anim.gif', save_all=True, append_images=[im.rotate(90)]); im.resize((300, 200)).save(P + 'pic.bmp')
    a = im.convert('RGBA'); a.putalpha(Image.fromarray((xx * 255 // 1399).astype(np.uint8))); a.save(P + 'clear.png')
    for o in range(2, 9):
        ex = Image.Exif(); ex[0x112] = o; im.save(P + 'turn%d.jpg' % o, exif=ex, quality=92)
    for i in range(20): im.rotate(i).resize((640, 400)).save(P + 'zz%02d.jpg' % i)
    open(P + 'broken.png', 'wb').write(open(P + 'small.png', 'rb').read()[:60] + b'\0' * 50)
    open(P + 'data.bin', 'wb').write(bytes(range(256)) * 50); open(P + 'text.txt', 'w').write('hello\n')
    Image.fromarray(np.random.default_rng(1).integers(0, 255, (5000, 6000, 3), np.uint8)).save(P + 'huge.jpg', quality=95)

    # 3 つの組は互いに関係ないので、同時に
    kids = []
    for part in formats, moving, others:
        pid = os.fork()
        if pid == 0:
            try: part()
            except BaseException: import traceback; traceback.print_exc(); bad = 1
            sys.stdout.flush(); os._exit(bad != 0)
        kids.append(pid)
    bad = sum(os.waitpid(k, 0)[1] != 0 for k in kids)
finally:
    shutil.rmtree(T)
print('NG: picture' if bad else 'ok: picture'); sys.exit(bad != 0)
