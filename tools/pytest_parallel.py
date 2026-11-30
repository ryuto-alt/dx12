#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
pytest をテスト単位で複数プロセスへ振り分けて並列に走らせる(標準ライブラリだけ。pytest-xdist は使わない)。
ctest の ParityHarnessPyTests / SplashAvPyTests から run_pytests.cmake 経由で呼ばれる。検査の中身は変えない(同じ pytest を分けて走らせるだけ)。

  python tools/pytest_parallel.py [-j N] [--weights FILE] [--update-weights] -- <pytest の引数(テストのフォルダやファイルなど)>

  -j N              ワーカー数。既定: 環境変数 UNO_PYTEST_WORKERS > min(8, 使える CPU 数)。1 なら普通に 1 本で走らせる。
  --weights FILE    テストごとの所要秒数(JSON: {nodeid: 秒})。重いテストから順に、いちばん空いているワーカーへ割り当てる(LPT)。
                    無い・載っていないテストは既定の重み(1 秒)。外れても正しさには影響せず、実時間が少し伸びるだけ。
  --update-weights  終了後に、今回の実測(junit の time)で --weights を書き直す。

終了コード: 0 = 全合格、それ以外 = どこかのワーカーが失敗(pytest の終了コードの最大値。何も集まらなければ 5)。
各テストはどのワーカーでも 1 回だけ走る。テスト間で共有する状態を持たない(tmp_path / 環境変数は monkeypatch のもの)ことが前提。
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
import threading
import xml.etree.ElementTree as ET
from pathlib import Path


def _cpus() -> int:
    f = getattr(os, "process_cpu_count", None)
    return (f() if f else os.cpu_count()) or 1


def _collect(pyt_args: list[str]) -> tuple[int, list[str], str]:
    p = subprocess.run([sys.executable, "-m", "pytest", "--collect-only", "-q", "-p", "no:cacheprovider", *pyt_args],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    ids = [ln.strip() for ln in p.stdout.splitlines() if "::" in ln and not ln.startswith(("=", " "))]
    return p.returncode, ids, p.stdout + p.stderr


def _partition(ids: list[str], weights: dict[str, float], n: int) -> list[list[str]]:
    groups: list[list[str]] = [[] for _ in range(n)]
    load = [0.0] * n
    for i in sorted(ids, key=lambda x: -weights.get(x, 1.0)):
        k = load.index(min(load))
        groups[k].append(i)
        load[k] += weights.get(i, 1.0)
    return [g for g in groups if g]


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("-j", type=int, default=0)
    ap.add_argument("--weights", default="")
    ap.add_argument("--update-weights", action="store_true")
    ap.add_argument("pytest_args", nargs=argparse.REMAINDER)
    a = ap.parse_args(argv)
    pyt = [x for x in a.pytest_args if x != "--"] or ["."]
    n = a.j or int(os.environ.get("UNO_PYTEST_WORKERS", "0") or 0) or min(8, _cpus())
    n = max(1, n)
    base = ["-m", "pytest", "-q", "-p", "no:cacheprovider"]

    if n == 1 and not a.update_weights:
        return subprocess.call([sys.executable, *base, *pyt])

    rc, ids, out = _collect(pyt)
    if rc != 0 or not ids:
        sys.stdout.write(out)
        return rc or 5
    weights: dict[str, float] = {}
    if a.weights and Path(a.weights).exists():
        try:
            weights = {k: float(v) for k, v in json.loads(Path(a.weights).read_text(encoding="utf-8")).items()}
        except Exception:
            weights = {}
    groups = _partition(ids, weights, min(n, len(ids)))
    tmp = Path(tempfile.mkdtemp(prefix="pytest_par_"))
    procs = []
    outputs: list[str] = [""] * len(groups)
    codes: list[int] = [0] * len(groups)

    def run(k: int, g: list[str]):
        argsf = tmp / f"args{k}.txt"
        argsf.write_text("\n".join(g) + "\n", encoding="utf-8")
        p = subprocess.run([sys.executable, *base, f"--junitxml={tmp / f'j{k}.xml'}", f"@{argsf}"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        outputs[k], codes[k] = p.stdout + p.stderr, p.returncode

    for k, g in enumerate(groups):
        t = threading.Thread(target=run, args=(k, g))
        t.start()
        procs.append(t)
    for t in procs:
        t.join()

    total = failed = skipped = 0
    times: dict[str, float] = {}
    for k in range(len(groups)):
        jx = tmp / f"j{k}.xml"
        if not jx.exists():
            continue
        for tc in ET.parse(jx).getroot().iter("testcase"):
            total += 1
            if tc.find("failure") is not None or tc.find("error") is not None:
                failed += 1
            elif tc.find("skipped") is not None:
                skipped += 1
    # 所要時間の記録(重みの更新用)。junit の classname はモジュール名なので、collect の nodeid へ対応づける
    if a.update_weights and a.weights:
        # junit の (classname, name) -> collect の nodeid。classname は「フォルダ.ファイル.クラス」(rootdir 起点。末尾一致で見る)
        expect: dict[tuple[str, str], str] = {}
        for i in ids:
            parts = i.split("::")
            cn = parts[0][:-3].replace("/", ".").replace("\\", ".") if parts[0].endswith(".py") else parts[0]
            expect[(".".join([cn, *parts[1:-1]]), parts[-1])] = i
        for k in range(len(groups)):
            jx = tmp / f"j{k}.xml"
            if jx.exists():
                for tc in ET.parse(jx).getroot().iter("testcase"):
                    key = (tc.get("classname", ""), tc.get("name", ""))
                    i = expect.get(key) or next((v for (c, n), v in expect.items() if n == key[1] and (c.endswith("." + key[0]) or key[0].endswith("." + c))), None)
                    if i:
                        times[i] = round(float(tc.get("time", "0")), 1)
        if times:
            Path(a.weights).write_text(json.dumps(dict(sorted(times.items())), ensure_ascii=False, indent=0) + "\n", encoding="utf-8")

    worst = max(codes) if codes else 5
    bad = [k for k, c in enumerate(codes) if c not in (0, 5)]
    for k in bad:
        print(f"===== ワーカー {k} が失敗(終了コード {codes[k]}) =====")
        print(outputs[k])
    print(f"[pytest_parallel] ワーカー {len(groups)} 本、{len(ids)} 件を収集、{total} 件を実行、{failed} 件失敗、{skipped} 件スキップ")
    if total < len(ids) and not bad:
        print(f"[pytest_parallel] 収集した {len(ids)} 件より実行が少ない({total} 件)")
        return 1
    return 0 if not bad else (worst if worst not in (0, 5) else 1)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
