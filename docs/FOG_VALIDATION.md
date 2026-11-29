# 体積光の検証シーンと閉形式(W2-NB-C3)

C7(フォグ V2)と C8(FogVolume)の受け入れの物差し。エンジンの絵を見ずに期待値を作る(`tools/parity/parity/analytic.py`)。
ハーネスは `tools/parity/parity/fog_eval.py`、入口は `tools/parity/fog_eval.ps1`、シーンは `tools/parity/scenes/lighting/fog/*.json`
(`tools/parity/gen/fog_scenes.py` が書く。手で JSON を直さない)。

## 1 コマンド

```
pwsh -NoProfile -File tools/parity/fog_eval.ps1 --snapshot <lane>/<sha>     # NB はスナップショット(K28)から。窓は出ない
pwsh -NoProfile -File tools/parity/fog_eval.ps1 --offline                   # エンジン無し(位相関数の積分だけ)
pwsh -NoProfile -File tools/parity/fog_eval.ps1 --from-dir <出力先>          # 撮影済みから再計算
pwsh -NoProfile -File tools/parity/fog_eval.ps1 --compare a/fog_eval.json b/fog_eval.json   # 2 回の差が決定論の範囲か
```

出力は `.dx12/parity/fog/<日時>/fog_eval.json`(git 管理外)。終了コード 0 = 不合格なし(pending と record は不合格ではない)、1 = 不合格あり。
DLSS OFF・TAA OFF・決定論モードで撮る(FOG-SPOT だけフォグのテンポラル ON)。

## 検査と受け入れ

| シーン | 検査 | 受け入れ | version=1 |
|---|---|---|---|
| (シーン無し) | HG と HG+Draine(水滴径 5〜50µm)の全球の積分 | 1 ± 1e-3(C7) | — |
| FOG-BOX | 均質な箱 + 平行光の単一散乱 / 環境散乱(等方) | median 5%・p95 15%(C7) | 記録だけ |
| FOG-BOX | 箱の透過率 exp(-σ_t·弦) | median 3%・p95 8%(C8) | 記録だけ |
| FOG-SPOT | 速く動くスポット(42 m/s)が消えたあとの残像の画素 | version=2 が version=1 比で 50% 以上減る(C7) | 記録だけ |
| FOG-CLOUD | 雲 + フォグの合成順 | 雲の芯の画素のフォグの効き / 空の画素 ≥ 0.5(C7 の `composeOrderV2`) | 記録だけ(掛からないのが V1) |
| LS-E-FV | 窓の光芒と影のコントラスト比、光芒の散乱、箱の透過率 | ±10% / median 10% / 3%(C7・C8) | — |

- **version=1 は C7 の前でも動く**: V1 の値は「記録」だけで合否にしない。エンジンが V2 の欄を持たないときは `version` を送らない(今のエンジンはそのまま V1)。
- **pending**: エンジンが V2 の欄を受けない(読み戻して一致しない)/ FogVolume が無い(`describe_components` に無い)ときは、その検査を飛ばして理由を JSON に書く。C7 / C8 が入ると自動で動く。
- **散乱光の取り出し**: 画像 = シーン × T + 散乱。散乱 = (フォグあり) − T_計測 × (フォグなし)。T_計測 = 散乱 0 の吸収だけの撮影 / フォグなし。
  透過率の誤差が散乱の検査に混ざらない(透過率は別に測る)。
- **エンジンの規約に合わせた閉形式**: 太陽は媒質の中で減衰しない(`FogScatter.hlsl` は CSM の可視率だけで引く)。
  光の減衰を入れた値は情報(`info_lightExtinction_median_rel`)として出す。cosθ = dot(視線, 太陽へ向かう向き)(エンジンの `dot(-V, L)`)。
- **位相関数**: V1 = Henyey-Greenstein(g = anisotropy)。V2 = HG + Draine の混合(Jendersie & d'Eon, SIGGRAPH 2023 Talks の近似式。係数 4 つは水滴径 d から決まる。
  式は自作でコードは写していない。係数の表は `tests/test_fog_analytic.py`。C7 は HLSL の値をここの表と 1e-5 で突き合わせる)。

## 閉形式(`analytic.py`)

| 関数 | 内容 |
|---|---|
| `hg_phase` / `draine_phase` / `hg_draine_phase` / `hg_draine_params` | 位相関数(球面の積分は 1) |
| `integrate_phase_sphere` | 全球の積分(θ × φ の中点則) |
| `ray_box_chord` / `ray_parallelepiped_chord` / `plane_hit_distance` / `room_surface` | 視線と箱・斜めの柱・床・部屋の交差 |
| `window_prisms` | 窓から差す光の柱(太陽の向きへ押し出した平行六面体。壁の厚みの内外の積集合) |
| `fog_segments` / `fog_single_scatter` | 媒質の中の区間と日向の区間 → 単一散乱の閉形式(弦が箱の一部でも、柱の一部でも) |
| `fog_transmittance` / `compare_ratio` | 透過率、相対誤差の統計 |

閉形式は視線に沿った独立な数値積分(`tests/test_fog_analytic.py`)と突き合わせてある。

## 置き場について

シーンは `scenes/lighting/fog/` のサブフォルダ。既存の LS-00b ハーネス(`lighting_scene.load_scenes`)が `lighting/*.json` を全部読んで撮るため、
直下に置くと混ざる(glob は直下だけ)。

## 実エンジンでの確認(C7 / C8 が入ったら)

1. `--snapshot lane-c/<sha>` で 1 回(version=1 の値が記録され、version=2 が pending でなくなる)。
2. `--compare` で 2 回の差が決定論の範囲か確かめる。
3. LS-E-FV の `FogVolume` の置き方(`fogVolumes` と `fogBase`)は C8 の直列化・MCP の口に合わせて直す(今は設計書の欄名で仮置き)。
