#!/usr/bin/env python3
# 表示の言葉の試験（要るもの: python3-pyte）: 同じ操作を日本語と英語の環境でして、英語の画面に日本語が残っていないか・選び方が正しいかを見る
#   python3 tests/lang_test.py [FD]
import codecs, fcntl, os, pty, re, select, shutil, struct, sys, tempfile, termios, time
import pyte

FD = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'fd'))
JA = re.compile('[ぁ-んァ-ン一-龥「」（）。、]')
bad = 0

def check(name, ok, info=''):
    global bad
    bad += not ok
    print('%s %s%s' % ('ok  ' if ok else 'NG  ', name, '' if ok else '  ' + repr(info)[:300]))

class App:
    """fd を動かして、画面を再現する"""
    def __init__(s, env, cols=150, rows=50):
        s.top = tempfile.mkdtemp(); s.dec = codecs.getincrementaldecoder('utf-8')('replace'); s.seen = set()
        s.screen = pyte.Screen(cols, rows); s.stream = pyte.Stream(s.screen)
        d = s.top + '/here'; os.makedirs(d + '/sub/empty'); os.makedirs(s.top + '/home'); os.makedirs(d + '/to')
        for n in 'a.txt', 'b.txt', 'to/a.txt', 'to/b.txt': open(d + '/' + n, 'w').write('hello\n')
        open(d + '/zero', 'w'); open(d + '/bin', 'wb').write(bytes(range(256))); os.symlink('nowhere', d + '/link'); os.mkfifo(d + '/pipe')
        s.pid, s.f = pty.fork()
        if s.pid == 0:
            time.sleep(.1)
            for k in 'LC_ALL', 'LC_MESSAGES', 'LANG', 'LANGUAGE': os.environ.pop(k, None)
            os.environ.update(env, TERM='xterm-256color', HOME=s.top + '/home', PATH='/usr/bin:/bin')
            os.execv(FD, ['fd', d])
        fcntl.ioctl(s.f, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0)); s.wait(None, .5)
    def wait(s, want, quiet=.12, most=3):
        """want が画面に出て、静かになるまで待つ"""
        last = start = time.time(); rows = s.screen.display
        while time.time() - start < most and (time.time() - last < quiet or want and not any(want in r for r in rows)):
            if select.select([s.f], [], [], .02)[0]:
                try: t = s.dec.decode(os.read(s.f, 65536))
                except OSError: break
                s.stream.feed(re.sub(r'\x1bP.*?\x1b\\|\x1b\].*?(\x07|\x1b\\)|\x1b\[[>?][0-9;]*[mc]', '', t, flags=re.S)); last = time.time()
                if '\x1b[6n' in t: os.write(s.f, b'\x1b[1;1R')
                if '\x1b[c' in t: os.write(s.f, b'\x1b[?62c')
                rows = s.screen.display; s.seen.update(r.strip() for r in rows)
        return not want or any(want in r for r in rows)
    def key(s, k, want=None): os.write(s.f, k.encode()); return s.wait(want)
    def close(s):
        os.write(s.f, b'\x1b'); s.wait(None); os.write(s.f, b'q'); s.wait(None, .1); os.close(s.f)
        os.kill(s.pid, 9); os.waitpid(s.pid, 0); shutil.rmtree(s.top)

# キーと、そのとき日本語・英語の画面に出るはずの文
STEPS = [
    ('?', 'マーク（複数選択）', 'Marks (working on several items)'), ('  ', 'ブックマーク一覧', 'Bookmarks (b)'), ('q', None, None),
    ('g', '画面の上端へ', 'Top of the screen'), ('\x1b', None, None), ('b', 'ブックマークがありません', 'No bookmarks yet'),
    ('B', '確定', 'Enter:OK'), ('\r', 'ブックマークに追加', 'Bookmark added'), ('b', '閉じる', 'q/ESC:Close'), ('q', None, None),
    ('p', '貼り付けるものがありません', 'Nothing to paste'), ('/zero', None, '(empty file)'), ('\x1b', None, None),
    ('/zzqq', '一致する項目はありません', 'Nothing matches "zzqq"'), ('\x1b', None, None),
    ('/link', 'リンク切れ', 'broken link'), ('\x1b', None, None), ('/pipe', '特殊ファイル', 'special file'), ('\x1b', None, None),
    ('/bin', 'バイナリファイル', 'binary file'), ('\x1b', None, None),
    (':nope\r', '不明なコマンド', 'Unknown command'), (':sort x\r', '使い方', 'Usage'), (':cd /nope\r', '移動できません', 'Cannot open the folder'),
    (':mkdir\r', '使い方', 'Usage: :mkdir NAME'), (':mkdir new\r', 'ディレクトリを作成', 'Folder created'), (':touch new2\r', 'ファイルを作成', 'File created'),
    (':mkdir new\r', '作成できません', 'Cannot create'), ('.', '非表示', 'Hidden files: not shown'), ('.', '隠しファイル', 'Hidden files: shown'),
    ('a', '自動再読み込み: OFF', 'Auto reload: off'), ('a', '秒ごと', 'every 1 s'), ('m', '範囲選択', 'select and copy text'), ('m', '有効', 'Mouse: on'),
    ('v', '非表示', 'Preview: off'), ('v', 'プレビュー', 'Preview: on'), ('y', 'パスをコピー', 'Path copied'), ('R', '再読み込み', 'Reloaded'),
    ('!', '取消', 'ESC:Cancel'), ('\x1b', None, None),
    ('/a.txt\x06', None, None), ('c', '貼り付け先で p', 'Copy: '), ('\x1b', None, None), (':cd to\r', None, None),
    ('p', '貼り付けるもの', 'To be pasted'), ('s', '何もコピーしませんでした', 'Nothing copied (1 skipped)'), ('p', None, None), ('o', '1 件をコピー', '1 copied'),
    ('%', None, None), ('\x1b', 'マークを解除', 'Marks cleared'), ('%', None, None), ('x', '件を切り取り', '2 to move'), (':cd ../sub/empty\r', '空のディレクトリ', '(empty folder)'),
    ('p', '2 件を移動', '2 moved'), ('%', None, None), ('d', None, '[Y]es'), ('y', '2 件を削除', '2 deleted'), ('r', '変更できません', 'cannot be renamed'),
]

def walk(env, want):            # want: 1 日本語、2 英語
    a = App(env)
    for n, step in enumerate(STEPS):
        if not a.key(step[0], step[want]): check('%d: %r で %s' % (n, step[0], step[want]), False, [r.strip() for r in a.screen.display if r.strip()][-3:])
    seen = a.seen; a.close(); return seen

def pick(env, want):
    a = App(env); ok = a.key('g', '先頭へ' if want == 1 else 'Top of the screen'); a.close()
    check('%s → %s' % (env, '日本語' if want == 1 else '英語'), ok)

def english():
    left = [l for l in walk({'LANG': 'en_US.UTF-8'}, 2) if JA.search(l)]; check('英語の画面に日本語がない', not left, left)
def nihongo():
    n = sum(len(JA.findall(l)) for l in walk({'LANG': 'ja_JP.UTF-8'}, 1)); check('日本語の画面は日本語', n > 500, n)
def picks():
    pick({}, 2); pick({'LANG': 'C.UTF-8'}, 2); pick({'LANG': 'ja_JP.UTF-8', 'LC_ALL': 'en_US.UTF-8'}, 2); pick({'LANG': 'en_US.UTF-8', 'LC_MESSAGES': 'ja_JP.UTF-8'}, 1)
    pick({'LANG': 'ja_JP.UTF-8', 'LC_ALL': ''}, 1); pick({'LANG': 'ja'}, 1); pick({'LANG': 'ja_JP.nothere'}, 1)

kids = []
for part in english, nihongo, picks:    # 互いに関係ないので、同時に
    pid = os.fork()
    if pid == 0:
        try: part()
        except BaseException: import traceback; traceback.print_exc(); bad = 1
        sys.stdout.flush(); os._exit(bad != 0)
    kids.append(pid)
bad = sum(os.waitpid(k, 0)[1] != 0 for k in kids)
print('NG: lang' if bad else 'ok: lang'); sys.exit(bad != 0)
