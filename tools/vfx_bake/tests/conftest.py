import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)

import bakejobs  # noqa: E402
from bakejobs import JOBS, SETTINGS  # noqa: E402


def pytest_configure(config):
    config.addinivalue_line("markers", "slow: 本番相当の重い検査。UNO_SLOW_TESTS=1 かゲート構成(UNO_GATE / VFX_BAKE_REQUIRED)でだけ走る")


# fixture 名 -> 先に別プロセスへ投げておくジョブ(テストが走る前に並列で焼き始める)
def _prefetch_for(item):
    names = set(getattr(item, "fixturenames", ()))
    jobs = []
    if "quick_seq" in names:
        jobs += [("seq", "quick", k) for k in ("fire", "smoke")]
    if "dense_seq" in names:
        jobs += [("seq", "dense", k) for k in ("fire", "smoke")]
    cs = getattr(item, "callspec", None)
    if cs is not None:
        if "held_seq" in cs.params:
            jobs.append(("seq", *cs.params["held_seq"]))
        if "sha_job" in cs.params:
            jobs.append(("sha", cs.params["sha_job"]))
    return jobs


def pytest_collection_modifyitems(config, items):
    if not bakejobs.slow_enabled():
        skip = pytest.mark.skip(reason="slow: UNO_SLOW_TESTS=1 かゲート構成でだけ走る(日常は縮小版で検査済み)")
        for it in items:
            if "slow" in it.keywords:
                it.add_marker(skip)
    jobs = []
    for it in items:
        if any(m.name == "skip" for m in it.iter_markers()):
            continue
        jobs += _prefetch_for(it)
    JOBS.prefetch(jobs)


def pytest_sessionfinish(session, exitstatus):
    JOBS.close()


@pytest.fixture(scope="session")
def quick_seq():
    """縮小版(QUICK)の煙と炎の系列(ループの混ぜ込み前)。セッション内で 1 回だけ焼く。"""
    return {k: JOBS.get(("seq", "quick", k)) for k in ("fire", "smoke")}


@pytest.fixture(scope="session")
def dense_seq():
    """ブレンドの検証用: 1 ステップ刻みの系列(奇数枠が偶数枠どうしの中間の正解になる)。"""
    return SETTINGS["dense"][0], {k: JOBS.get(("seq", "dense", k)) for k in ("fire", "smoke")}


@pytest.fixture
def held_seq(request):
    """調整に使っていない系列。request.param = (条件名, kind)。"""
    return JOBS.get(("seq", *request.param))


@pytest.fixture
def sha_job(request):
    """2 回焼いた結果(sha の比較用)。request.param = tiny かどうか。"""
    return JOBS.get(("sha", request.param))
