"""VFX ベイクの pytest 用: 重い焼き込みを別プロセスで並列に 1 回だけ焼いて使い回す(セッション内)。

- 同じ条件のベイクはテストごとに焼き直さない(dense / quick / heldout の系列は 1 回ずつ)。
- 焼き込みのソース(tools/vfx_bake/*.py)・numpy / scipy の版・条件が同じなら、結果を一時フォルダへ置いて次の実行でも使う
  (ソースが変わるとキーが変わるので古い結果は使わない)。UNO_SLOW_TESTS=1 とゲートでは使わず、必ず焼き直す。
- 'sha_stable' だけは決定論の検査そのものなので、キャッシュせず毎回 2 回焼く。
"""
import hashlib
import os
import sys
import tempfile
import time
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
if SRC not in sys.path:
    sys.path.insert(0, SRC)

import numpy as np  # noqa: E402

import bake  # noqa: E402
import flipbook as fb  # noqa: E402

# 条件: 名前 -> (Settings, frames)。dense は 1 ステップ刻み(奇数枠が偶数枠どうしの中間の正解)。held は調整に使っていない系列。
SETTINGS = {
    "quick": (fb.QUICK, None),
    "dense": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=100), 33),
    "held32": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=100, seed=23), 17),
    "held48": (fb.Settings(grid=48, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=100, seed=23), 17),
    # W2(DN4)の煙の描画系。49 枠・1 ステップ刻み(STRIDE 4 の中間が正解)。素の seed = 本番の seed、'h' は調整に使っていない seed
    "dust32": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=60, seed=41), 49),
    "dust32h": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=60, seed=141), 49),
    "mist32": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=60, seed=43), 49),
    "mist32h": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=60, seed=143), 49),
    "col32": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=60, seed=47, aspect=2), 49),
    "col32h": (fb.Settings(grid=32, res=64, mv_res=32, cols=4, rows=3, spf=1, overlap=3, warmup=60, seed=147, aspect=2), 49),
}
# 日常の sha 安定検査に使う縮小版(bake.run の fb.QUICK を差し替える)。決定論の検査なので解像度は小さくてよい
TINY = fb.Settings(grid=16, res=32, mv_res=16, cols=2, rows=2, spf=2, overlap=1, warmup=8)


def slow_enabled():
    v = lambda k: os.environ.get(k, "").strip().lower() in ("1", "true", "on", "yes")  # noqa: E731
    return v("UNO_SLOW_TESTS") or v("UNO_GATE")


def _cache_key(name, kind):
    h = hashlib.sha256()
    for fn in sorted(os.listdir(SRC)):
        if fn.endswith(".py"):
            with open(os.path.join(SRC, fn), "rb") as f:
                h.update(fn.encode() + b"\0" + f.read())
    vers = [np.__version__, sys.version]
    try:
        import scipy
        vers.append(scipy.__version__)
    except ImportError:
        pass
    st, frames = SETTINGS[name]
    h.update(repr((vers, name, kind, st, frames)).encode())
    return h.hexdigest()[:24]


def make_seq(name, kind, use_cache):
    """系列を焼いて返す(dict of ndarray)。use_cache なら一時フォルダのキャッシュを読み書きする。"""
    path = os.path.join(tempfile.gettempdir(), "uno_vfx_bake_cache", _cache_key(name, kind) + ".npz")
    if use_cache and os.path.exists(path):
        try:
            with np.load(path) as z:
                return {k: z[k] for k in z.files}
        except Exception:
            pass  # 壊れていたら焼き直す
    st, frames = SETTINGS[name]
    seq = fb.bake_sequence(kind, st, frames=frames)
    if use_cache:
        try:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            tmp = f"{path}.{os.getpid()}.tmp"
            with open(tmp, "wb") as f:
                np.savez(f, **seq)
            os.replace(tmp, path)
        except OSError:
            pass
    return seq


def _sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def make_sha_check(tiny):
    """同じ条件で 2 回焼いて、ファイルの sha・manifest の sha・manifest の記録と実ファイルの一致を返す。
    tiny=False なら本物の quick(1 回目の所要時間も返す)。"""
    saved = bake.fb.QUICK
    if tiny:
        bake.fb.QUICK = TINY
    try:
        with tempfile.TemporaryDirectory(prefix="vfxbake_sha_") as d:
            t0 = time.time()
            m1 = bake.run(os.path.join(d, "a"), True, bake.ALL)
            first = time.time() - t0
            m2 = bake.run(os.path.join(d, "b"), True, bake.ALL)
            s1 = {k: v["sha256"] for k, v in m1["files"].items()}
            s2 = {k: v["sha256"] for k, v in m2["files"].items()}
            man_same = _sha(os.path.join(d, "a", "vfx_bake_manifest.json")) == _sha(os.path.join(d, "b", "vfx_bake_manifest.json"))
            files_match = all(_sha(os.path.join(d, "a", k)) == v["sha256"] for k, v in m1["files"].items())
            return {"s1": s1, "s2": s2, "manifest_same": man_same, "files_match": files_match, "first_bake_s": first}
    finally:
        bake.fb.QUICK = saved


def _run(job, use_cache):
    kind = job[0]
    if kind == "seq":
        return make_seq(job[1], job[2], use_cache)
    if kind == "sha":
        return make_sha_check(job[1])
    raise ValueError(job)


class BakeJobs:
    """ジョブ(タプル)を別プロセスへ投げて結果を使い回す。prefetch で先に全部投げ、get で待つ。"""

    def __init__(self):
        self._pool = None
        self._fut = {}
        self._cache = not slow_enabled()

    def prefetch(self, jobs):
        todo = [j for j in jobs if j not in self._fut]
        if not todo:
            return
        if self._pool is None:
            self._pool = ProcessPoolExecutor(max_workers=max(1, min(8, os.cpu_count() or 2)))
        for j in todo:
            self._fut[j] = self._pool.submit(_run, j, self._cache)

    def get(self, job):
        self.prefetch([job])
        return self._fut[job].result()

    def close(self):
        if self._pool is not None:
            self._pool.shutdown(wait=True, cancel_futures=True)
            self._pool = None


JOBS = BakeJobs()
