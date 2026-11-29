# C9 の検証シーンと計測（NB-C4）

MH-2（直接光の BRDF v2）の受け入れ (e)(f) を測るための検証シーンと道具。エンジンのコードは変えない。

## シーン（`tests/golden/scenes/`）

シーン JSON は `node tools/showcase/gen_c9_scenes.mjs` が書く（値の正は `tools/showcase/lib/c9_scenes.mjs`）。
`--check` で保存済みの JSON との一致を確かめる。`open_scene` は assets 相対なので、計測の道具が使い捨てのプロジェクトへ素材と一緒に並べる
（`tools/showcase/lib/c9_project.mjs`。素材はコミットしない）。

| シーン | 見るもの |
|---|---|
| `lookdev_metal_normal` | 法線マップ付きの金属球 5 個（粗さ 0.15〜0.8）。太陽だけ（IBL・環境光 0）。幾何の法線が光に背を向けた画素が光れば、法線マップが漏らした光（地平線の漏れ） |
| `lookdev_sphere_light` | `sourceRadius` 0.2m の球光と、roughness 0.05 の暗い床（物理ライティング単位）。床に映る光源の像の直径と縦横比 |
| `lookdev_three_paths` | 地形・植生（FoliageLayer）・VG（22.4 万三角形の岩）。植生と VG の準備は MCP（`foliage_scatter` / `vg_cook`、seed 固定） |
| `lookdev_c9.manifest.json` | 上のカメラ・準備手順・素材の表 |

ゴールデン（`tests/golden/entries`）には登録していない。基準画像はスナップショットの DLSS OFF ビルドで撮るので、登録は統合役が行う。

## 計測（`tools/showcase/c9_measure.mjs`）

```
node tools/showcase/c9_measure.mjs all --snapshot <lane>/<sha>          # スナップショットから起動して撮る
node tools/showcase/c9_measure.mjs leaks --attach <port>                 # 起動済みのエンジンへ接続（kit engine-start）
node tools/showcase/c9_measure.mjs all --from-dir <出力先>               # 撮影済みの PFM から指標だけ再計算
```

- `highlight`（C9 (e)、G34）: 理論は、床の鏡像の球をカメラが見込む領域を画素ごとに出す（`highlightTheory`）。計測は、背景（ハイライトの外の環の中央値）とピークの中間をしきい値にした連結成分。
  直径（面積から出した等価直径）が理論の ±10%、バウンディングボックスの幅 / 高さが 0.9〜1.1 で合格。粗さによる広がりは含めない（α = 0.0025 で光源の見込みより 2 桁小さい）。
- `leaks`（C9 (f) の前半）: 球の画素のうち N_geo·L < -0.05 で、輝度が受光側の P95 の 2% を超えた画素の数。V2 が V1 の 0.5 倍以下で合格。V1 に漏れが 50 画素未満なら判定不能。
- `paths`（C9 (f) の後半）: 3 経路それぞれのカメラで V1 / V2 を撮り、**同じリビジョンの PT** との FLIP（`flip_ldr_mean`）を記録する。合否なし。
- PT の参照は V2 のリビジョンで撮る（V2 のラスタは V2 の PT と比べる）。
- 終了コード: 0 合格 / 1 不合格 / 2 エラー・判定不能 / 3 GPU の枠が空かなかった。

## GI 評価（`tools/parity/parity/gi_eval.py`）

`legacy_v2` / `ddgi_current_v2` / `gi_new_v2` は、元の構成に `set_shading {shadingRevision: 2}` を足した構成。
`--pt` のとき、V2 の構成があれば V2 の PT（`pt_v2.pfm`）も撮り、V2 のラスタはそちらと比べる。
`C9f_recess`: GR-1 の凹部（既定 `floor_near_rug`、`--recess-region` で変える）の EV（ラスタ − PT）が ±0.1 以内、または V1 の同じ構成より改善で pass。
ビルドしないレーンは `--snapshot <lane>/<sha>` で起動する。

```
pwsh tools/parity/gi_eval.ps1 --scenes gr1 --configs ddgi_current,ddgi_current_v2 --snapshot <lane>/<sha>
```

## テスト

`node --test tools/showcase`（合成画像と偽のエンジン。GPU 不要）、`python -m pytest tools/parity/tests/test_gi_eval_v2.py`。
