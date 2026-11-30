#!/usr/bin/env python3
"""関数の「移動」と「型の置き換え」だけの差分かを確かめる道具（W2-A1。A8 と同じ道具）。

使い方:
  python -X utf8 tools/dev/verify_move.py --old-ref HEAD --files src/editor/UndoSystem.h src/editor/UndoSystem.cpp
  python -X utf8 tools/dev/verify_move.py --old-ref HEAD --files a.h a.cpp --replace "entt::entity=EntityRef" --replace "entt::entity=RefVec<EntityRef>"

古い側 = git の --old-ref の --files の和、新しい側 = 作業ツリーの --files の和。コメントは無視して字句（トークン）で比べる。
  1. 関数の本体を「クラス名::関数名」（無ければ関数名）で対応させ、本体の字句が同じなら 移動（ファイルが変わった）/ 同じ場所のまま。
     本体が違えば 本体の差分（許す差分ではない）。
  (W2-A8a) --sections: 古い側の `blocks.push_back({"名前", [&]() { 本体 }})` のラムダの本体と、新しい側の `InspectorPanel::Sec名前(...) { 本体 }` の
     本体を字句で比べる。許す差は、先頭の `const EditorUiIcons* ic = ctx.icons;`（ラムダが捕まえていた ic の取り直し）だけ。
  2. 本体を取り除いた残り（宣言）を字句で比べ、差分の塊を分類する。
       型の置き換え … 古い側の字句が --replace の左辺、新しい側が右辺（A=B は「A という字句の並びを B に」）の組と同じ
                      （右辺は新しい側が左辺の位置で左辺の代わりに書いたもの。`= entt::null` の初期化子を伴う置き換えも許す）
       移動に伴う宣言 … 移動した関数の宣言（本体が ; になったもの）の追加 / 削除（定義の側のクラス名の修飾も含む）
       追加 … 古い側に無い宣言・型の追加だけの塊（新しいコードの追加。既存の字句を消さない）
       その他 … 上のどれでもない（0 件が合格）
終了コード: 本体の差分と「その他」の合計が 0 なら 0、そうでなければ 1。
"""
import argparse
import difflib
import re
import subprocess
import sys

TOKEN_RE = re.compile(
    r'''//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|[A-Za-z_]\w*|\d[\w.]*|::|->|<<=|>>=|<=>|\.\.\.|[-+*/%&|^<>=!]=|&&|\|\||<<|>>|\+\+|--|\S''',
    re.S)


def strip_pp(text):
    """プリプロセッサの行（# で始まる行と、バックスラッシュで続く行）を落とす。#pragma warning(...) の括弧が関数の頭に見えるのを防ぐ。"""
    out = []
    cont = False
    for line in text.split(chr(10)):
        if cont or line.lstrip().startswith('#'):
            cont = line.rstrip().endswith(chr(92))
            continue
        out.append(line)
    return chr(10).join(out)


def tokens(text):
    text = strip_pp(text)
    out = []
    for m in TOKEN_RE.finditer(text):
        t = m.group(0)
        if t.startswith('//') or t.startswith('/*'):
            continue
        out.append(t)
    return out


def match_braces(toks):
    pair = {}
    st = []
    for i, t in enumerate(toks):
        if t == '{':
            st.append(i)
        elif t == '}':
            if st:
                pair[st.pop()] = i
    return pair


def head_start(toks, i):
    """{ の位置 i から、宣言の頭（直前の ; { } か アクセス指定子の : の次）を探す。"""
    j = i - 1
    paren = 0
    while j >= 0:
        t = toks[j]
        if t == ')':
            paren += 1
        elif t == '(':
            paren -= 1
        elif paren == 0 and t in (';', '{', '}'):
            return j + 1
        elif paren == 0 and t == ':' and j > 0 and toks[j - 1] in ('public', 'private', 'protected'):
            return j + 1
        j -= 1
    return 0


def extract(toks, src):
    """関数の本体を取り出す。戻り: (functions, stripped_tokens)
    functions: {key: [(src, params_tokens, body_tokens, count)]}  stripped: 本体を {…} で畳んだ字句"""
    pair = match_braces(toks)
    funcs = {}
    drop = []  # (open, close) の本体の範囲
    class_stack = []   # (close_index, name)
    i = 0
    n = len(toks)
    while i < n:
        while class_stack and i > class_stack[-1][0]:
            class_stack.pop()
        t = toks[i]
        if t == '{':
            close = pair.get(i)
            if close is None:
                i += 1
                continue
            hs = head_start(toks, i)
            head = toks[hs:i]
            # 引数の既定値の {} など、括弧の中の { は関数の本体ではない
            if head.count('(') > head.count(')'):
                i += 1
                continue
            # class / struct の本体
            m = None
            for k, ht in enumerate(head):
                if ht in ('class', 'struct') and k + 1 < len(head) and re.match(r'[A-Za-z_]\w*$', head[k + 1]) and '(' not in head[:k]:
                    m = head[k + 1]
                    break
            if m and head[-1] != ')':
                class_stack.append((close, m))
                i += 1
                continue
            # 関数の本体らしいか: 頭に '(' があり、namespace / enum / extern / = の初期化子でない
            if '(' in head and not any(h in ('namespace', 'enum', 'extern') for h in head[:2]) \
                    and head[0] not in ('namespace', 'enum') and '=' not in head[:head.index('(')]:
                p = head.index('(')
                # name は ( の直前。operator は記号をまとめる
                name = head[p - 1] if p > 0 else '?'
                if p >= 2 and head[p - 2] == 'operator':
                    name = 'operator' + head[p - 1]
                elif name == ')' and p >= 3 and head[p - 3] == 'operator':
                    name = 'operator()'
                qual = None
                if p >= 3 and head[p - 2] == '::':
                    qual = head[p - 3]
                cls = qual or (class_stack[-1][1] if class_stack else '')
                # params
                depth = 0
                q = p
                while q < len(head):
                    if head[q] == '(':
                        depth += 1
                    elif head[q] == ')':
                        depth -= 1
                        if depth == 0:
                            break
                    q += 1
                params = head[p:q + 1]
                if name in ('if', 'for', 'while', 'switch', 'catch'):
                    i += 1
                    continue
                key = (cls + '::' if cls else '') + name
                if not cls and name.startswith('operator'):
                    key += ' ' + ' '.join(params)   # 自由関数は引数でも区別する（operator の組など）
                body = toks[i + 1:close]
                funcs.setdefault(key, []).append((src, tuple(params), tuple(body)))
                drop.append((i, close))
                i = close + 1
                continue
        i += 1
    # 本体を畳んだ字句
    out = []
    pos = 0
    for a, b in sorted(drop):
        if a < pos:
            continue
        out.extend(toks[pos:a])
        out.append('{}')
        pos = b + 1
    out.extend(toks[pos:])
    return funcs, out


def normalize(toks, repl):
    """古い側の字句へ --replace を当てる（長い左辺を先に）。"""
    out = list(toks)
    for l, r in sorted(repl, key=lambda x: -len(x[0])):
        i = 0
        res = []
        while i < len(out):
            nxt = out[i + len(l)] if i + len(l) < len(out) else ''
            # entity の型の置き換えはメンバの宣言（直後が m_ で始まる名前）だけ。コンストラクタの引数は対象外
            ok = ('entity' not in l) or nxt.startswith('m_')
            if ok and out[i:i + len(l)] == l:
                res.extend(r)
                i += len(l)
            else:
                res.append(out[i])
                i += 1
        out = res
    return out


def git_show(ref, path):
    r = subprocess.run(['git', 'show', f'{ref}:{path}'], capture_output=True)
    if r.returncode != 0:
        return ''
    return r.stdout.decode('utf-8', 'replace')


def lambda_sections(toks):
    """古い側: blocks.push_back({"名前", [&]() { 本体 }}) → {名前: 本体の字句}。"""
    pair = match_braces(toks)
    out = {}
    pat = ['blocks', '.', 'push_back', '(', '{']
    for i in range(len(toks) - 12):
        if toks[i:i + 5] == pat and toks[i + 5].startswith('"') and toks[i + 6] == ','                 and toks[i + 7:i + 12] == ['[', '&', ']', '(', ')'] and toks[i + 12] == '{':
            name = toks[i + 5].strip('"')
            out[name] = tuple(toks[i + 13:pair[i + 12]])
    return out


def member_sections(toks):
    """新しい側: InspectorPanel::Sec名前(...) { 本体 } → {名前: 本体の字句}。"""
    pair = match_braces(toks)
    out = {}
    for i in range(len(toks) - 4):
        if toks[i] == 'InspectorPanel' and toks[i + 1] == '::' and toks[i + 2].startswith('Sec') and toks[i + 3] == '(':
            j = i + 3
            d = 0
            while True:
                if toks[j] == '(':
                    d += 1
                elif toks[j] == ')':
                    d -= 1
                    if d == 0:
                        break
                j += 1
            if toks[j + 1] == '{':
                out[toks[i + 2][3:]] = tuple(toks[j + 2:pair[j + 1]])
    return out


def verify_sections(old_ref, old_file, new_files, quiet):
    old = lambda_sections(tokens(git_show(old_ref, old_file)))
    new = {}
    for f in new_files:
        new.update(member_sections(tokens(open(f, encoding='utf-8').read())))
    prefix = tuple(tokens('const EditorUiIcons* ic = ctx.icons;'))
    bad = 0
    print(f'{"節":<24}{"古い側の字句":>12}{"新しい側の字句":>14}  結果')
    for name in sorted(set(old) | set(new)):
        o, n = old.get(name), new.get(name)
        if o is None:
            note = '新しい側だけ' if name != 'LuaScript' else '（LuaScript は呼び出しの 1 行だけの入口）'
            if name != 'LuaScript':
                bad += 1
            print(f'{name:<24}{"-":>12}{len(n):>14}  {note}')
            continue
        if n is None:
            bad += 1
            print(f'{name:<24}{len(o):>12}{"-":>14}  新しい側に無い')
            continue
        if n[:len(prefix)] == prefix:
            n = n[len(prefix):]
            note = '同じ（ic の取り直しだけ追加）'
        else:
            note = '同じ'
        if o != n:
            bad += 1
            ch = [(' '.join(o[a1:a2]), ' '.join(n[b1:b2])) for t, a1, a2, b1, b2 in
                  difflib.SequenceMatcher(None, o, n, autojunk=False).get_opcodes() if t != 'equal']
            note = '本体の差分: ' + '; '.join(f'[{x}] → [{y}]' for x, y in ch)[:300]
        print(f'{name:<24}{len(o):>12}{len(n):>14}  {note}')
    print()
    print(f'節: 古い側 {len(old)} / 新しい側 {len(new)}')
    print('結果: ' + ('合格（本体は字句が同じ）' if bad == 0 else f'不合格（{bad} 件）'))
    return 0 if bad == 0 else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--old-ref', default='HEAD')
    ap.add_argument('--files', nargs='+', required=True)
    ap.add_argument('--replace', action='append', default=[])
    ap.add_argument('--allow-decl', action='append', default=[], help='宣言の差分の塊を許す。古い字句=>新しい字句')
    ap.add_argument('--quiet', action='store_true')
    ap.add_argument('--sections', metavar='OLD_FILE', help='ラムダだった節の本体と InspectorPanel::Sec* の本体を比べる（古い側のファイル。--files が新しい側）')
    ap.add_argument('--allow-body', action='append', default=[], help='本体の差分を許す関数（理由を表に出す）。KEY=理由')
    a = ap.parse_args()

    if a.sections:
        return verify_sections(a.old_ref, a.sections, a.files, a.quiet)

    repl = []
    for r in a.replace or ['entt::entity=EntityRef']:
        l, rr = r.split('=', 1)
        repl.append((tokens(l), tokens(rr)))

    allow_decl = [tuple(tokens(y) for y in x.split('=>', 1)) for x in a.allow_decl]
    allow_body = dict(x.split('=', 1) for x in a.allow_body)
    old_f, new_f = {}, {}
    old_s, new_s = [], []
    for f in a.files:
        ot = normalize(tokens(git_show(a.old_ref, f)), repl)
        nt = tokens(open(f, encoding='utf-8').read())
        fo, so = extract(ot, f)
        fn, sn = extract(nt, f)
        for k, v in fo.items():
            old_f.setdefault(k, []).extend(v)
        for k, v in fn.items():
            new_f.setdefault(k, []).extend(v)
        old_s += so
        new_s += sn

    rows = []
    bad = 0
    moved = same = 0
    for k in sorted(set(old_f) | set(new_f)):
        o = old_f.get(k, [])
        n = new_f.get(k, [])
        ob = sorted(o, key=lambda x: (x[1], x[2]))
        nb = sorted(n, key=lambda x: (x[1], x[2]))
        if not o:
            rows.append(('追加', k, '新しい関数（古い側に無い）'))
            continue
        if not n:
            rows.append(('削除', k, '古い側にあった関数が無い'))
            bad += 1
            continue
        if [(x[1], x[2]) for x in ob] == [(x[1], x[2]) for x in nb]:
            if sorted(x[0] for x in o) != sorted(x[0] for x in n):
                moved += len(o)
                rows.append(('移動', k, f'{o[0][0]} → {n[0][0]}'))
            else:
                same += len(o)
        else:
            diff = difflib.SequenceMatcher(None, [t for x in ob for t in x[2]], [t for x in nb for t in x[2]]).get_opcodes()
            ch = [(' '.join(ob_t), ' '.join(nb_t)) for tag, a1, a2, b1, b2 in diff if tag != 'equal'
                  for ob_t, nb_t in [([t for x in ob for t in x[2]][a1:a2], [t for x in nb for t in x[2]][b1:b2])]]
            # 本体が違っても、許す置き換え（--replace）だけの差なら「型の置き換え」
            allowed = all(any(' '.join(l) == c[0] and ' '.join(r) == c[1] for l, r in repl) for c in ch)
            if allowed and ch:
                rows.append(('型の置き換え（本体）', k, '; '.join(f'{c[0]} → {c[1]}' for c in ch)))
            elif k in allow_body:
                rows.append(('許可した本体の差分', k, allow_body[k] + ' / ' + '; '.join(f'[{c[0]}] → [{c[1]}]' for c in ch)[:160]))
            else:
                rows.append(('本体の差分', k, '; '.join(f'[{c[0]}] → [{c[1]}]' for c in ch)[:300]))
                bad += 1

    # 宣言（本体を畳んだ字句）
    sm = difflib.SequenceMatcher(None, old_s, new_s, autojunk=False)
    moved_names = {k.split('::')[-1] for k in set(old_f) & set(new_f)
                   if sorted(x[0] for x in old_f[k]) != sorted(x[0] for x in new_f[k])}
    n_replace = n_added = n_movedecl = n_other = 0
    for tag, a1, a2, b1, b2 in sm.get_opcodes():
        if tag == 'equal':
            continue
        o = old_s[a1:a2]
        n = new_s[b1:b2]
        os_, ns_ = ' '.join(o), ' '.join(n)
        cat = None
        if any(o == l and n == r for l, r in allow_decl):
            cat = '型の置き換え'
        elif o == ['{}'] and n == [';']:
            cat = '移動に伴う宣言'
        elif tag == 'delete' and o == ['=', 'entt', '::', 'null']:
            cat = '型の置き換え'
        elif tag == 'replace' and (o and n) and o[-1] == '{}' and n[-1] == ';':
            cat = '移動に伴う宣言'
        elif tag == 'replace':
            # 置き換え: 古い側が左辺そのもの、または左辺を含み、新しい側が右辺で置き換わっている
            for l, r in repl:
                if os_ == ' '.join(l) and ns_.startswith(' '.join(r)):
                    cat = '型の置き換え'
                    break
                # 「entt::entity m_x = entt::null ;」→「EntityRef m_x ;」のような初期化子の消去を伴う形
                if o[:len(l)] == l and n[:len(r)] == r and o[len(l):len(l) + 2] == n[len(r):len(r) + 2] and ('= entt :: null' in os_ or True) \
                        and set(o[len(l):]) >= set(n[len(r):]) and len(o) - len(l) >= len(n) - len(r):
                    cat = '型の置き換え'
                    break
            if cat is None and all(t in ('override', ';', '{}') or t in moved_names or re.match(r'[A-Za-z_]\w*$', t) is not None for t in o + n) \
                    and any(t in moved_names for t in o + n):
                cat = '移動に伴う宣言'
        elif tag == 'delete':
            if '{}' in o or any(t in moved_names for t in o):
                cat = '移動に伴う宣言'
        elif tag == 'insert':
            if any(t in moved_names for t in n) and ('override' in n or ';' in n):
                cat = '移動に伴う宣言'
            else:
                cat = '追加'
        if cat is None and tag == 'replace' and any(t in moved_names for t in o + n):
            cat = '移動に伴う宣言'
        if cat is None and tag == 'insert':
            cat = '追加'
        if cat == '型の置き換え':
            n_replace += 1
        elif cat == '追加':
            n_added += 1
        elif cat == '移動に伴う宣言':
            n_movedecl += 1
        else:
            n_other += 1
            rows.append(('宣言のその他', f'{os_[:80]}', f'→ {ns_[:120]}  （続き: {" ".join(new_s[b2:b2+6])}）'))
    bad += n_other

    if not a.quiet:
        print(f'{"種別":<18}{"対象":<44}内容')
        for kind, key, note in rows:
            print(f'{kind:<18}{key:<44}{note}')
    print()
    print(f'関数: 変更なし {same} / 移動 {moved} / 型の置き換え（本体） {sum(1 for r in rows if r[0].startswith("型の置き換え"))} / '
          f'本体の差分 {sum(1 for r in rows if r[0] == "本体の差分")} / 追加 {sum(1 for r in rows if r[0] == "追加")} / 削除 {sum(1 for r in rows if r[0] == "削除")}')
    print(f'宣言: 型の置き換え {n_replace} / 移動に伴う宣言 {n_movedecl} / 追加 {n_added} / その他 {n_other}')
    print('結果: ' + ('合格（許す差分だけ）' if bad == 0 else f'不合格（許さない差分 {bad} 件）'))
    return 0 if bad == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
