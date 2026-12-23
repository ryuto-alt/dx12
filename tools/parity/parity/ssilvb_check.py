"""SSILVB(W3-C5 / LS-07)の実機確認。1 回の起動で、GTAO+SSGI との交互計測・ON の絵・カット直後の絵を取る(1〜2 分)。

  tools/parity/.venv/Scripts/python.exe -m parity.ssilvb_check --out <dir> [--scene gr1] [--rounds 3] [--frames 300]

★GPU 時間は同じプロセスで 従来 → SSILVB の各段 → 従来 … と交互に測った中央値(他のプロセスが GPU を使っていても差が見える)。
  従来 = gpuPassMs.ssLighting(GTAO)+ screenSpaceGi(SSGI)、新 = ssLighting だけ。色の縮小(CSCapture)は区間を持たないので total の差も出す。
"""
from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import statistics as st
from pathlib import Path

from . import gi_eval as G
from . import gi_scene as GS
from .engine import REPO_ROOT, EngineClient, PwshLauncher, wait_ping
from .runner import _open_scene

OLD = [("set_ssao", {"enabled": True}), ("set_ssgi", {"enabled": True, "algorithm": 0, "intensity": 0.8})]


def new(slices: int, steps: int) -> list:
    return [("set_ssao", {"enabled": True}),
            ("set_ssgi", {"enabled": False, "algorithm": 1, "sliceCount": slices, "sliceSteps": steps})]


GTAO = [("set_ssao", {"enabled": True}), ("set_ssgi", {"enabled": False, "algorithm": 0})]   # DDGI がある段の従来の構成

MODES = {"gtao": GTAO, "old_gtao_ssgi": OLD, "lvb_1x12": new(1, 12), "lvb_2x12": new(2, 12), "lvb_3x16": new(3, 16)}


YARD = REPO_ROOT / "tests/golden/projects/showcase/sc1_yard"


def turned(cam: dict, deg: float) -> dict:
    """カメラを水平に deg 度だけ振る。"""
    p, t = cam["position"], cam["target"]
    dx, dz, c, s = t[0] - p[0], t[2] - p[2], math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return {"position": p, "target": [p[0] + dx * c + dz * s, t[1], p[2] - dx * s + dz * c]}


def mottle(out: Path, tag: str, cuts: tuple) -> dict:
    """収束した絵(最後のフレーム)と比べる(0..255)。step = ならした差の 99 パーセンタイル(前の画角の端の段差・暗さの残り)、
    rough = 平らな 32px ブロックの細かい揺れの 95 パーセンタイル(まだら)。物の縁は TAA のジッタで動くので平らな所だけを見る。"""
    import numpy as np
    from PIL import Image
    from scipy.ndimage import uniform_filter

    im = {f: np.asarray(Image.open(out / f"{tag}_{f}.png").convert("RGB")).astype(np.float32).mean(axis=2) for f in cuts}

    def blocks(a):
        h, w = a.shape[0] // 32 * 32, a.shape[1] // 32 * 32
        return (a[:h, :w] - uniform_filter(a[:h, :w], 9)).reshape(h // 32, 32, w // 32, 32).std(axis=(1, 3))

    ref = im[cuts[-1]]
    rb = blocks(ref)
    flat = rb < np.percentile(rb, 60)
    r = {f: {"step": round(float(np.percentile(np.abs(uniform_filter(im[f] - ref, 25)), 99)), 2),
             "rough": round(float(np.percentile(blocks(im[f])[flat], 95)), 2)} for f in cuts}
    return r


def main() -> int:
    ap = argparse.ArgumentParser(prog="python -m parity.ssilvb_check")
    ap.add_argument("--out", required=True)
    ap.add_argument("--scene", default="gr1")
    ap.add_argument("--rounds", type=int, default=3)
    ap.add_argument("--frames", type=int, default=300)
    ap.add_argument("--port", type=int, default=8823)
    ap.add_argument("--build-dir")
    ap.add_argument("--view", default="1280x720", help="内部解像度(出力の「内部解像度」で確かめる)")
    ap.add_argument("--no-perf", action="store_true")
    ap.add_argument("--only-cut", action="store_true", help="カット直後だけを測る")
    ap.add_argument("--yard", action="store_true", help="明るい屋外(ゴールデンの sc1_yard)で測る。GI は V2 にするほかはシーンの設定のまま")
    ap.add_argument("--flicker", type=int, default=0, help="止めたカメラで最終の絵を N 枚続けて撮り、画素ごとのちらつきを測る")
    ap.add_argument("--d3d-debug", action="store_true", help="デバッグレイヤを入れて指摘を数える(GPU 時間は測らない)")
    a = ap.parse_args()
    if a.d3d_debug:
        a.no_perf = True
        os.environ["DX12_D3D_DEBUG"] = "1"
    vw, vh = (int(x) for x in a.view.split("x"))
    out = Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    la = PwshLauncher(name="ssilvb", port=a.port, mode="headless", build_dir=a.build_dir)
    if a.yard:
        scene = None
        proj, rel = out / "_yard", "scenes/sc1_yard.json"
        shutil.copytree(YARD, proj, dirs_exist_ok=True)      # 元のプロジェクトへ書き込ませない
        cam = json.loads((REPO_ROOT / "tests/golden/entries/sc1_yard.json").read_text(encoding="utf-8"))["camera"]
        c2 = turned(cam, 17.0)      # GR-1 の飛びと同じ角度
    else:
        scene = GS.load_scene(next(G.SCENES_DIR.glob(f"{a.scene}_*.json")))
        proj, rel = out / "_project", GS.write_project([scene], out / "_project")[scene.id]
        cam, c2 = scene.cameras[0], scene.cameras[1]
    la.start(str(proj), ["--view-size", a.view])
    cli = None
    res: dict = {}
    try:
        cli = EngineClient(a.port, connect_timeout=120)
        wait_ping(cli, 240.0)
        _open_scene(cli, rel, print)
        if scene:
            cli.call("set_sun", dict(scene.data["sun"]), timeout=60)
        cli.call("set_editor_camera", {"position": cam["position"], "target": cam["target"]}, timeout=60)
        if scene:
            G.apply_config(cli, "gi_new_v2", scene)
        else:
            cli.call("set_shading", {"shadingRevision": 2}, timeout=60)
        cli.call("set_taa", {"enabled": True}, timeout=60)
        G.step(cli, 300)

        def use(name: str) -> dict:
            for m, p in MODES[name]:
                cli.call(m, p, timeout=60)
            G.step(cli, 40)
            return cli.call("get_ssgi", {}, timeout=60)

        res["active"] = {n: {k: use(n).get(k) for k in ("ssilvbActive", "ssilvbVramMB", "algorithm")} for n in MODES}
        print(json.dumps(res["active"], ensure_ascii=False), flush=True)
        if not a.no_perf and not a.only_cut:
            rows: dict = {n: [] for n in MODES}
            for _ in range(a.rounds):
                for n in MODES:
                    use(n)
                    b = cli.call("benchmark", {"frames": a.frames, "uncap": True}, timeout=300)
                    g = b.get("gpuPassMs") or {}
                    rows[n].append({"ss": g.get("ssLighting", 0.0), "gi": g.get("screenSpaceGi", 0.0), "total": g.get("total", 0.0),
                                    "main": g.get("mainScene", 0.0)})
            res["perf"] = {n: {k: round(st.median(r[k] for r in rs), 4) for k in rs[0]} | {"runs": rs} for n, rs in rows.items()}
            for n, p in res["perf"].items():
                print(f"{n:14s} ssLighting {p['ss']:.3f} + screenSpaceGi {p['gi']:.3f} = {p['ss'] + p['gi']:.3f} ms / mainScene {p['main']:.3f} / total {p['total']:.3f}", flush=True)
        ps = cli.call("perf_stats", {"window": 30}, timeout=60)
        res["resolution"] = ps.get("upscaler")
        print("内部解像度", (ps.get("upscaler") or {}).get("renderResolution"), flush=True)
        for n in () if a.only_cut else ("gtao", "old_gtao_ssgi", "lvb_2x12", "lvb_3x16"):
            use(n)
            cli.call("screenshot_final", {"path": str(out / n), "format": "png", "width": vw, "height": vh, "gizmos": False, "settleFrames": 90}, timeout=240)
        for mode in () if a.only_cut else ("ao", "ssgi"):
            use("lvb_2x12")
            cli.call("render_debug", {"mode": mode, "frames": 60, "path": str(out / f"dbg_{mode}.png")}, timeout=240)
        if a.flicker:
            import numpy as np
            from PIL import Image
            for n in ("gtao", "old_gtao_ssgi", "lvb_2x12"):
                use(n)
                G.step(cli, 160)
                fr = []
                for k in range(a.flicker):
                    cli.call("screenshot_final", {"path": str(out / f"fl_{n}_{k}"), "format": "png", "width": vw, "height": vh, "gizmos": False}, timeout=240)
                    fr.append(np.asarray(Image.open(out / f"fl_{n}_{k}.png").convert("L")).astype(np.float32))
                sd = np.std(np.stack(fr), axis=0)
                step1 = np.mean([np.abs(x - y).mean() for x, y in zip(fr, fr[1:])])
                res[f"flicker_{n}"] = {"std_mean": round(float(sd.mean()), 3), "std_p99": round(float(np.percentile(sd, 99)), 2), "frame_diff": round(float(step1), 3)}
                print("ちらつき(0..255)", n, res[f"flicker_{n}"], flush=True)
        # カット直後: 離れた向きへ一度に飛び、n フレーム後の AO・照り返し・最終の絵(トーンマップ後)を、収束した絵と比べる。
        # 従来の方式も同じ飛び方で撮る(SSILVB だけの跡か、もともとの跡かを分ける)
        cuts = (1, 4) if a.d3d_debug else (1, 4, 8, 16, 96)
        for name in ("lvb_2x12",) if a.d3d_debug else ("gtao", "old_gtao_ssgi", "lvb_2x12"):
            use(name)
            for mode in ("ao", "final") if name != "lvb_2x12" else ("ao", "ssgi", "final"):
                tag = f"cut_{name}_{mode}"
                for f in cuts:
                    cli.call("set_editor_camera", {"position": cam["position"], "target": cam["target"]}, timeout=60)
                    G.step(cli, 60)
                    cli.call("set_editor_camera", {"position": c2["position"], "target": c2["target"]}, timeout=60)
                    path = str(out / f"{tag}_{f}.png")
                    if mode == "final":      # --view-size と同じ大きさなら解像度の切り替えが起きず、履歴も残る。渡さないとパネルの大きさ(780x439)へ縮んで保存される
                        if f > 1:
                            G.step(cli, f - 1)
                        cli.call("screenshot_final", {"path": path[:-4], "format": "png", "width": vw, "height": vh, "gizmos": False}, timeout=240)
                    else:
                        cli.call("render_debug", {"mode": mode, "frames": f, "path": path}, timeout=240)
                if len(cuts) > 2:
                    res[tag] = mottle(out, tag, cuts)
                    print(tag, res[tag], flush=True)
        # DX12_D3D_DEBUG=1 で起動したときは、デバッグレイヤの指摘を種類ごとに数える
        lines = [str(x) for x in cli.call("get_log", {"lines": 4000}, timeout=60)]
        hits: dict = {}
        for ln in lines:
            if "[D3D12 id=" in ln:
                k = ln[ln.index("[D3D12 id="):][:260]
                hits[k] = hits.get(k, 0) + 1
        res["d3d"] = {"layer": any("Debug Layer enabled" in x for x in lines), "layerFailed": any("D3D12GetDebugInterface が失敗" in x for x in lines), "logLines": len(lines), "messages": hits}
        print("D3D", json.dumps(res["d3d"], ensure_ascii=False), flush=True)
    finally:
        if cli is not None:
            cli.close()
        la.stop()
        (out / "result.json").write_text(json.dumps(res, ensure_ascii=False, indent=1), encoding="utf-8")
    print("DONE", out)
    if a.d3d_debug:   # レイヤが入っていないのに「0 件」で合格にしない
        d3d = res.get("d3d", {})
        if not d3d.get("layer"):
            print("NG: デバッグレイヤが有効になっていない(ログに D3D12 Debug Layer enabled が無い)")
            return 2
        if not all(v["ssilvbActive"] for k, v in res["active"].items() if k.startswith("lvb")):
            print("NG: algorithm=1 で SSILVB が動いていない")
            return 3
        if d3d["messages"]:
            print("NG: デバッグレイヤの指摘がある")
            return 1
        print("OK: デバッグレイヤ有効・指摘 0 件")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
