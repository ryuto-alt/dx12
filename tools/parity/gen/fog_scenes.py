"""体積光(フォグ)の検証シーン(W2-NB-C3)を tools/parity/scenes/lighting/fog/*.json へ書き出す。

  python fog_scenes.py [--out <dir>]      # 既定: tools/parity/scenes/lighting/fog

★置き場がサブフォルダ(lighting/fog/)なのは、既存の LS-00b ハーネス(parity.lighting_eval / lighting_scene.load_scenes)が
  lighting/*.json を全部読んで撮るから。体積光のシーンは別のハーネス(parity.fog_eval)が読む。glob は直下だけなので混ざらない。
形は GI 評価・ライティング評価のシーン(gen/gi_scenes.py・gen/lighting_scenes.py)と同じ(spec / sun / ddgi / cameras / regions)に、次の欄を足す:
  harness      "fog_eval"
  kind         "analytic_box"(閉形式と比べる)| "spot_path"(速く動くスポットの残像)| "compose_order"(雲とフォグの合成順)
  geometry     視線が当たる面(surface)と媒質の箱(medium)、窓(windows。光芒の柱)の置き方。エンジンの絵を見ずに期待値を作るための幾何
  fogBase      set_volumetric_fog に毎回送る共通の引数(全項目を明示する。前の状態に頼らない)
  versions     {"1": {...}, "2": {...}}  version ごとの追加の引数。"2" は C7(フォグ V2)が入るまでエンジンが受けない(受けなければ pending)
  checks       [{id, kind, fog, ambient, sun, phase, tolerance, judge}]  judge は version ごとに "record"(数値を記録するだけ)| "judge"(合否)
  requires     ["FogVolume"] など。エンジンがまだ持たない機能。無ければその検査は pending(スキップして理由を記録)
自作の箱・光だけ。外部の素材は使わない。
カメラの垂直 FOV は 45°。太陽の方位は +Z = 0°・+X = 90°(光が来る側)。

  FOG-BOX    均質な媒質の箱 + 平行光の閉形式(C7 の 5%)・位相関数・透過率(C8 の 3%)。暗い床 1 枚。カメラは太陽の側と反対側の 2 台
  FOG-SPOT   速く動くスポットライト(42 m/s)が通ったあとのフォグの残像(C7: version=1 比で 50% 以上減る)
  FOG-CLOUD  雲 + フォグの合成順(C7 の合成順 V2。手前のフォグが雲に掛かる)
  LS-E-FV    LS-E(窓から光が差す霧の部屋)を FogVolume で組み直した版(C8 が入ったら)。光芒と影のコントラスト・箱の透過率
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lighting_scenes as L  # noqa: E402
from gi_scenes import box  # noqa: E402

DARK = "#0a0a0a"          # 暗い床(床の反射が散乱光の抽出にほとんど混ざらない)
SUN_COLOR = [1.0, 1.0, 1.0]
D_UM = 20.0               # 水滴径(V2 の位相関数)


def fog_sun(az, el, intensity=3.0):
    """色を明示した太陽(kelvin は色を変えるので入れない。閉形式の入力 = 強さ × 色)。"""
    return {"azimuth": az, "elevation": el, "intensity": intensity, "ambient": 0, "color": list(SUN_COLOR)}


def fog_base(distance=150.0, **kw):
    """set_volumetric_fog の共通の引数(全項目を明示)。テンポラルは切る(静止の絵で閉形式と比べる)。"""
    d = {"enabled": True, "heightFalloff": 0.0, "heightRef": 0.0, "distance": distance, "depthDistribution": 2.0,
         "lightScattering": False, "temporal": False, "extendBeyondRange": False, "debugMode": 0}
    d.update(kw)
    return d


VERSIONS = {
    "1": {},
    "2": {"version": 2, "sliceCount": 128, "ambientMode": 0, "cloudShadow": False, "varianceClip": False, "stbnJitter": False,
          "godRaysAuto": False, "composeOrderV2": False, "dropletDiameterUm": D_UM},
}
PHASE = {"1": "hg", "2": "hg_draine"}


def inscatter_check(cid, title, fog, tol, judge, **kw):
    c = {"id": cid, "title": title, "kind": "inscatter", "fog": fog, "phase": dict(PHASE), "tolerance": tol, "judge": judge}
    c.update(kw)
    return c


def fog_analytic_box() -> dict:
    ents = [box("LVL_Floor", [0, -0.1, 0], [40, 0.2, 40], DARK, rough=0.9), L.sun_entity(120)]
    sun = fog_sun(120, 35)
    tol5 = {"median_rel": 0.05, "p95_rel": 0.15}
    j = {"1": "record", "2": "judge"}
    rgb_albedo = [1.0, 1.0, 1.0]
    checks = [
        inscatter_check("sun_inscatter", "太陽の単一散乱(HG / HG+Draine)。環境光 0", {"density": 0.08, "albedo": rgb_albedo, "anisotropy": 0.6,
                                                                              "ambient": [0.0, 0.0, 0.0], "sunIntensity": 1.0}, tol5, j),
        inscatter_check("ambient_inscatter", "環境散乱(等方)。太陽の散乱 0", {"density": 0.08, "albedo": rgb_albedo, "anisotropy": 0.6,
                                                                          "ambient": [0.2, 0.24, 0.32], "sunIntensity": 0.0}, tol5, j),
        {"id": "transmittance", "title": "箱の透過率 exp(-σ_t·弦)(散乱 0 の吸収だけ)", "kind": "transmittance",
         "fog": {"density": 0.08, "albedo": rgb_albedo, "anisotropy": 0.6, "ambient": [0.0, 0.0, 0.0], "sunIntensity": 0.0},
         "tolerance": {"median_rel": 0.03, "p95_rel": 0.08}, "judge": j},
    ]
    return L.scene(
        "FOG-BOX", "FOG-BOX 均質な箱の体積光(閉形式)",
        "暗い床 1 枚(40m 角)と太陽 1 灯。媒質は床の上の一様な箱(高さの減衰 0)。視線が床に当たるまでの弦の長さで、単一散乱・環境散乱・透過率の閉形式を作り、"
        "エンジンの fog あり / なしの 2 枚の差(= 散乱光)と比べる。カメラは太陽側(後方散乱でなく前方寄りの cosθ)と反対側の 2 台。"
        "version=1 の値は記録するだけ(C7 の前)。version=2 は C7 が入ったら 5%(散乱)・3%(透過率)で判定する。",
        ents, sun,
        [{"name": "toward_sun", "position": [0, 4.0, 0], "target": [7.1, 0.0, -4.1]},
         {"name": "away_from_sun", "position": [0, 4.0, 0], "target": [-7.1, 0.0, 4.1]}],
        regions={"floor": {"entities": ["LVL_Floor"]}},
        ddgi={"min": [-4.0, 0.0, -3.0], "max": [4.0, 3.2, 3.0], "spacing": 1.0},
        conditions=[], harness="fog_eval", kind="analytic_box",
        geometry={"surface": {"kind": "plane", "point": [0, 0, 0], "normal": [0, 1, 0], "bounds": {"x": [-20, 20], "z": [-20, 20]}},
                  "medium": {"min": [-40, 0, -40], "max": [40, 40, 40]}},
        fogBase=fog_base(), versions=VERSIONS, checks=checks, minExpectedFrac=0.02, lightExtinctionInfo=True)


def fog_spot_path() -> dict:
    ents = [box("LVL_Floor", [0, -0.1, 0], [40, 0.2, 40], "#303030", rough=0.9), L.sun_entity(0),
            {"name": "LGT_Spot", "kind": "light", "light": "spot", "group": "LGT", "at": [-8.0, 3.0, 6.0], "rotation": [0, 0, 0],
             "components": {"spotLight": {"intensity": 120.0, "range": 14.0, "color": [1.0, 1.0, 1.0], "direction": [0.0, -1.0, 0.0],
                                          "innerConeDeg": 20.0, "outerConeDeg": 32.0, "castShadows": False}}}]
    return L.scene(
        "FOG-SPOT", "FOG-SPOT 速く動くスポットライトの残像",
        "暗い部屋の床の上 3m を、真下を向いたスポットが x=-8 → 8 を 24 フレーム(0.7m/フレーム = 42 m/s)で横切り、24 フレーム目の後に消える(0,-50,0 へ退避)。"
        "消えたあとのフォグの残像(時間再投影の尾)を、version=1 と version=2(分散クリップ・STBN)で比べる。太陽は 0(強さ 0)。",
        ents, fog_sun(0, 60, intensity=0.0),
        [{"name": "main", "position": [0, 3.5, -8.0], "target": [0, 1.5, 6.0]}],
        regions={"floor": {"entities": ["LVL_Floor"]}},
        ddgi={"min": [-4.0, 0.0, -3.0], "max": [4.0, 3.2, 3.0], "spacing": 1.0},
        conditions=[], harness="fog_eval", kind="spot_path",
        fogBase=fog_base(distance=60.0, lightScattering=True, temporal=True, temporalBlend=0.08),
        fog={"density": 0.06, "albedo": [1.0, 1.0, 1.0], "anisotropy": 0.6, "ambient": [0.0, 0.0, 0.0], "sunIntensity": 0.0},
        versions={"1": {},
                  "2": {"version": 2, "sliceCount": 128, "ambientMode": 0, "varianceClip": True, "stbnJitter": True,
                        "dropletDiameterUm": D_UM}},
        path={"entity": "LGT_Spot", "from": [-8.0, 3.0, 6.0], "to": [8.0, 3.0, 6.0], "visibleFrames": 24, "afterFrames": 24,
              "hiddenPosition": [0.0, -50.0, 0.0], "warmupFrames": 30, "region": [0.0, 0.0, 1.0, 1.0]},
        criteria={"ghost_reduction": {"min": 0.5, "judge": {"1": "record", "2": "judge"}}})


def fog_cloud_order() -> dict:
    ents = [box("LVL_Floor", [0, -0.1, 0], [40, 0.2, 40], DARK, rough=0.9), L.sun_entity(200)]
    return L.scene(
        "FOG-CLOUD", "FOG-CLOUD 雲とフォグの合成順",
        "空に雲を出し、地平から上を見る。version=1 は froxel → AP → 雲の順(雲が手前のフォグの上に乗る = フォグが雲に掛からない)、"
        "version=2 + composeOrderV2 は 雲 → AP → froxel の順(手前のフォグが雲に掛かる)。雲の芯の画素で、フォグあり / なしの差がどれだけ出るかを、"
        "雲の無い空の画素の差と比べる。",
        ents, fog_sun(200, 35),
        [{"name": "sky", "position": [0, 2.0, 0], "target": [0, 24.0, 60.0]}],
        regions={"floor": {"entities": ["LVL_Floor"]}},
        ddgi={"min": [-4.0, 0.0, -3.0], "max": [4.0, 3.2, 3.0], "spacing": 1.0},
        conditions=[], harness="fog_eval", kind="compose_order",
        sceneSettings={"clouds_on": {"atmosphere": {"enabled": True, "clouds": {"enabled": True, "coverage": 0.7, "density": 1.0}}},
                       "clouds_off": {"atmosphere": {"enabled": True, "clouds": {"enabled": False}}}},
        fogBase=fog_base(),
        fog={"density": 0.01, "albedo": [1.0, 1.0, 1.0], "anisotropy": 0.3, "ambient": [0.2, 0.24, 0.32], "sunIntensity": 1.0},
        versions={"1": {},
                  "2": {"version": 2, "sliceCount": 128, "ambientMode": 0, "composeOrderV2": True, "dropletDiameterUm": D_UM}},
        criteria={"cloud_fog_ratio": {"min": 0.5, "coreFraction": 0.5, "judge": {"1": "record", "2": "judge"}}})


# LS-E の窓(西壁 x=-4.1、厚み 0.2 → 内側 -4.0 / 外側 -4.2。開口は y∈[1.0,2.4]・z∈[-1,1])と部屋の内側(壁の内面)
LS_E_WINDOW = {"axis": "x", "values": [-4.0, -4.2], "range": {"y": [1.0, 2.4], "z": [-1.0, 1.0]}}
LS_E_ROOM = {"min": [-4.0, 0.0, -3.0], "max": [4.0, 3.2, 3.0]}


def ls_e_fogvolume() -> dict:
    base = L.ls_e()
    s = {k: v for k, v in base.items()}
    s["id"] = "LS-E-FV"
    s["title"] = "LS-E-FV 窓から光が差す霧の部屋(FogVolume 版)"
    s["description"] = ("LS-E と同じ部屋。霧を高さフォグでなく、部屋の内側にぴったり置いた FogVolume(箱)で作る。窓から差す光芒(日向の柱)と影の"
                        "単一散乱を閉形式で作り、光芒と影のコントラスト比(±10%)と、箱の透過率(3%)を測る。FogVolume(C8)が入るまで pending。")
    s["sun"] = fog_sun(270, 33)
    s["conditions"] = []
    s["cameras"] = [dict(base["cameras"][0]), {"name": "across", "position": [0.0, 1.6, -2.8], "target": [-4.0, 1.4, 2.0]}]   # 柱を横から見るカメラを足す
    s["harness"] = "fog_eval"
    s["kind"] = "analytic_box"
    s["requires"] = ["FogVolume"]
    s["criteria"] = {}
    s["fogVolumes"] = [{"name": "FOG_Room", "at": [0.0, 1.6, 0.0], "size": [8.0, 3.2, 6.0],
                        "fogVolume": {"shape": 0, "density": 0.05, "edgeFade": 0.0, "albedo": [1.0, 1.0, 1.0], "emission": [0.0, 0.0, 0.0],
                                      "noiseStrength": 0.0, "noiseScale": 1.0, "noiseWind": [0.0, 0.0, 0.0]}}]
    s["geometry"] = {"surface": {"kind": "room_box", **LS_E_ROOM, "openings": [{"axis": "x", "value": -4.0, "range": LS_E_WINDOW["range"], "tol": 0.05}]},
                     "medium": dict(LS_E_ROOM), "windows": [LS_E_WINDOW]}
    # FogVolume の C8 が入るまで global のフォグは「箱の描画だけ」を有効にするための最小の設定(provisional。C8 が入ったら C8 の口に合わせて直す)
    s["fogBase"] = fog_base(distance=40.0, density=0.0)
    s["versions"] = {"2": dict(VERSIONS["2"], ambientMode=0)}
    j = {"2": "judge"}
    s["checks"] = [
        {"id": "shaft_inscatter", "title": "光芒 + 影の単一散乱(窓の柱の中だけ太陽が届く)", "kind": "inscatter",
         "fog": {"density": 0.05, "albedo": [1.0, 1.0, 1.0], "anisotropy": 0.3, "ambient": [0.2, 0.24, 0.32], "sunIntensity": 1.0},
         "phase": {"2": "hg_draine"}, "tolerance": {"median_rel": 0.10, "p95_rel": 0.25}, "judge": j, "useWindows": True},
        {"id": "shaft_contrast", "title": "光芒と影のコントラスト比 = 日向の弦あたりの散乱 / 日陰の弦あたりの散乱(解析式と ±10%)", "kind": "contrast",
         "fog": {"density": 0.05, "albedo": [1.0, 1.0, 1.0], "anisotropy": 0.3, "ambient": [0.2, 0.24, 0.32], "sunIntensity": 1.0},
         "phase": {"2": "hg_draine"}, "tolerance": {"ratio_rel": 0.10}, "judge": j, "useWindows": True, "litFractionHi": 0.15, "litFractionLo": 0.02},
        {"id": "transmittance", "title": "箱の透過率 exp(-σ_t·弦)(C8 の 3%)", "kind": "transmittance",
         "fog": {"density": 0.05, "albedo": [1.0, 1.0, 1.0], "anisotropy": 0.3, "ambient": [0.0, 0.0, 0.0], "sunIntensity": 0.0},
         "tolerance": {"median_rel": 0.03, "p95_rel": 0.08}, "judge": j},
    ]
    s["minExpectedFrac"] = 0.02
    return s


SCENES = {"fog_analytic_box": fog_analytic_box, "fog_spot_path": fog_spot_path, "fog_cloud_order": fog_cloud_order,
          "LS-E_fogvolume": ls_e_fogvolume}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(Path(__file__).resolve().parents[1] / "scenes" / "lighting" / "fog"))
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    for name, fn in SCENES.items():
        (out / f"{name}.json").write_text(json.dumps(fn(), indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
        print("書いた:", out / f"{name}.json")


if __name__ == "__main__":
    main()
