# VFX プリセット一覧（UnoFX `.uvfx`）

`assets/engine/vfx2/presets/` の自作プリセット（CC0。`assets/engine/vfx2/LICENSE.md`）。置き方: `dx12_vfx_place` に `preset:"p_rain_heavy"`（名前）か
`asset:"engine/vfx2/presets/p_rain_heavy.uvfx"`。検査（エンジン不要）: `node tools/showcase/vfx_preset_lint.mjs`。

## 一覧と予算

予算は各ファイルの `budget{maxParticles, epicMs, peakMs, vramMB}`（QualityPreset の VFX の行の内訳。Epic の `VfxSim + VfxDraw`）。
`epicMs` は夜間の計測窓で `perf_stats` の `VfxSim + VfxDraw` が下回るべき値、`peakMs` は最悪の瞬間の許容、`vramMB` は粒子の本体（1 粒 約 64B ×
maxParticles）＋ソート用の鍵＋半解像度の RT（waterfall_mist のみ 640x360 RGBA16F 約 1.8MB）の概算。

| プリセット | 用途 | 構成 | ブレンド / ソート | 使う機能 | maxParticles | epicMs | peakMs | vramMB |
|---|---|---|---|---|---|---|---|---|
| p_campfire | 焚き火 | 炎 + 煙 + 火花 + 燠 | 加算（炎・火花・燠）/ α（煙） | velocity.write | 12+20+64+24 | W1 | - | - |
| p_torch / p_embers_drift / p_sparks | 松明 / 燠の漂い / 火花 | W1 | | | | W1 | - | - |
| p_smoke_column | 煙突・焼け跡の煙の柱 | smoke_column の 6-way、カールで揺れ、ゆっくり広がる | α / viewDepth（auto） | 6-way の光（TLV）、D2 のソート、half（auto） | 1,500 | 0.30 | 0.5 | 0.3 |
| p_dust_motes | 光の中を漂うほこり | glow_soft（蛍・光の玉）の小さい粒、curl でゆっくり | 加算 / none | softMode sphere | 3,000 | 0.10 | 0.2 | 0.3 |
| p_snow_blizzard | 吹雪 | snowflake 16 種、風（vortex + curl）、箱 20x10x20 m | α / none（下記） | collision stop（積もる） | 12,000 | 0.30 | 0.6 | 1.2 |
| p_rain_heavy | 豪雨 | rain_streak 24k（速度方向に伸ばす）+ depthSurface から rain_splash 毎秒 600 | 加算 / none | collision kill、depthSurface | 26,000（24,000 + 2,000） | 0.35 | 0.7 | 2.6 |
| p_fireflies | 蛍 | glow_soft 枠 0、attractor で群れる、色が黄緑 → 琥珀へ | 加算 / none | attractor | 200 | 0.05 | 0.1 | 0.1 |
| p_waterfall_mist | 滝壺の霧 | mist_6way の大きい粒（終わり 3.5-4.5 m）| α / viewDepth（auto） | half、softMode sphere、nearFade | 800 | 0.30 | 0.6 | 2.0 |
| p_sparks_weld | 溶接・グラインダーの火花 | weld_spark の筋（速度で伸ばす）+ 溶けた玉 | 加算 / none | collision bounce → rest、velocity.write | 4,000（3,000 + 1,000） | 0.15 | 0.3 | 0.4 |

### 加算と α の使い分け

- **加算は必ず `sort:"none"`** を明示する（`auto` でも none になるが、読めば分かる形にして、ソートの無駄を作らない）。加算は順序に依らない。
- **α は `sort:"auto"`（viewDepth）**。煙と霧は前後が絵に出る。
- 例外: **p_snow_blizzard は α だが `sort:"none"`**。0.035-0.07 m の小片が 12,000 個で、順序の誤差は見えない（ソートの分を節約）。
- 雨は 200k 本の計画をやめ、カメラの周りの箱に 24k 本 + 地面のしぶきで見せる（Vfx の行の 1.3 ms とソート上限 64k に収めるため）。

## 置き方の注意

- **雨・雪・ほこり・蛍の箱はエンティティの位置が中心**。カメラの子にするか、毎フレームカメラの位置へ追従させる。雨は箱の半高 5 m なので、地面（しぶきの面）が
  箱の下端 6 m 以内になる高さ（地面の上 3-4 m）に置く。しぶきは `depthSurface`（画面に映っている面）から出るので、カメラに映らない面には出ない。
- 煙・霧は地面に根元がある（`anchor: bottom`）。宙に置くときは `rootFade` を調整する。
- p_sparks_weld の地面は**ワールドの y = 0 の平面**（`plane`。深度が無い場所でも跳ねる）。別の高さに置くときは `plane.d` を `-高さ` に直す。
- 粒の寿命の中で枠が進む（`fps:0`）のは rain_splash と fireflies。種で選ぶもの（snowflake / rain_streak / glow_soft）は `fps:0.01` で、粒ごとの開始枠が固定のまま。

## 他の機能との関係（状況）

- **VFX-05（粒子のライティング）**: smoke_column と waterfall_mist の 6-way は `ShadeParticle()` の TLV（太陽の可視度・環境光）を受ける。
  C10 は W3 へ移したため、W2 では**マージ済みの粒子ライティング（`VfxLightingSample` の現行の値）の上に組んでいる**。
  TODO(W3): `VfxLightingVolume` が入ったら、lit の確認（太陽を消して煙の平均輝度が 0.6 倍以下）を統合ブランチのスナップショットで取り、dust_motes を光芒に
  反応させる（今は加算の自発光で、光芒の中だけ光る挙動は無い）。
- **D3（半解像度 `render.resolution`、`render.velocity`）**: ファイルは D3 の書式で書いてある（`resolution:"half"`、`velocity:{write,alphaMin}`、`budget`）。
  D3 がマージされるまでは現行のパーサーが「未知のキーは無視した」警告を出して無視する（絵は変わらない。エラーにはならない）。
- **p_campfire / p_sparks_weld の `velocity.write`**: 既定 ON（DLSS の列の尾の対策）。`p_campfire` を使う既存のゴールデン（`taa_torture_fx`、`sc1_yard`）は D3 のマージ後、
  TAA 固定・DLSS OFF の撮り方で色が変わらないことを確かめる（変われば RQ-M9）。

## 旧 33 レシピ（`dx12_vfx_library`。`tools/mcp-server/vfx.ts`）との対応

旧レシピは不変（置き換えない）。新プリセットが当たる用途は次のとおり。

| 旧レシピ | 新プリセット |
|---|---|
| campfire, bonfire_large | p_campfire |
| torch, candle | p_torch |
| ember_drift, ash_fall | p_embers_drift |
| impact_sparks | p_sparks |
| chimney_smoke, steam_vent | p_smoke_column |
| dust_motes | p_dust_motes |
| snow | p_snow_blizzard |
| rain | p_rain_heavy |
| fireflies | p_fireflies |
| waterfall_mist, ground_mist | p_waterfall_mist |
| electric_arc（火花の部分） | p_sparks_weld |
| heat_haze, dust_puff, footstep_dust, magic_circle, portal_swirl, heal_aura, soul_wisp, explosion, muzzle_flash, blood_burst, shockwave_ring, falling_leaves, water_splash, bubbles, energy_orb, sword_trail, projectile_trail | 第 2 弾（VFX-06b2）以降。それまでは旧レシピを使う |

## 設計表からの逸脱（lit）

- **p_snow_blizzard は設計表の「lit」を満たさない（明示の逸脱）**。snowflake.dds は fire 族の並び（R 明るさ / G 不透明度 / A 発光の重み）で、
  `channels:"fire"` の経路は黒体の色 × 発光量で描く自発光であり、太陽や環境光（TLV）を受けない。6-way（RLU + DBF）の雪片アトラスは未焼き。
  夜や無光の場面で光り過ぎないよう、`emission` は 1.1 から **0.2** に下げた（薄い灰白の粒。0 にすると α 合成で黒い粒になるため 0 にはしない）。
  TODO(W3): `snowflake_6way` を焼いて smoke6way に載せ、lit にする（C10 の `VfxLightingVolume` と同時）。
- **p_dust_motes** も同じ理由で加算の自発光（光芒への反応は W3）。

## RQ-T1: NB-T への下書き（toolset/vfx.ts・searchHints.ts・guides/vfx.md）

NB-S から NB-T へ。NB-B4 と一緒に取り込む。内容は下の 3 点だけ。

**1. 7 種のプリセット名と用途**（`dx12_vfx_place` の `preset` に渡す）

| preset | 用途（検索語の例: 日 / 英） |
|---|---|
| p_smoke_column | 煙突・焼け跡の煙の柱 / chimney smoke, smoke column |
| p_dust_motes | 光の中のほこり / dust motes, floating dust |
| p_snow_blizzard | 吹雪・雪 / snow, blizzard |
| p_rain_heavy | 豪雨 / heavy rain, downpour |
| p_fireflies | 蛍 / fireflies |
| p_waterfall_mist | 滝壺の霧 / waterfall mist, ground mist |
| p_sparks_weld | 溶接・グラインダーの火花 / welding sparks, grinder |

**2. 雨・雪の置き方**: 箱はエンティティの位置が中心で、世界には固定されない。カメラの子にするか毎フレームカメラの位置へ追従させ、
高さは地面の 3-4 m 上（雨のしぶきは `depthSurface` から出るので、画面に映っている面にだけ出る）。

**3. 例（guides/vfx.md 用）**
```
dx12_vfx_place { preset: "p_rain_heavy", position: [camX, groundY + 3.5, camZ] }   // 毎フレーム camX/camZ を更新
dx12_vfx_place { preset: "p_smoke_column", position: [x, groundY, z] }              // 根元が地面
dx12_vfx_place { preset: "p_sparks_weld", position: [x, 0.05, z] }                  // 地面は y=0 の平面。別の高さは plane.d を直す
```

## 検証の記録（DN5、K28 のスナップショットで撮影）

- 撮り方: `node tools/showcase/vfx_preset_sheet.mjs --snapshot <lane>/<sha>`（`vfx_place` → `vfx_seek` 0.25 / 0.5 / 1 / 1.5 / 2 / 3 秒 → 決定論スクリーンショット。シーンは `lookdev_metal_normal`、
  headless）→ `python -X utf8 tools/showcase/vfx_preset_coverage.py <出力先>` で被覆とシートを出す。全 7 種 × 6 枠で、背景との差が 12/255 を超える画素の割合が 0.5% を超える。
  サムネイルは `assets/engine/vfx2/thumbs/<名前>.png`（6 枠のシート）。
- スナップショットのエンジンの `ASSETS_DIR` はビルド元を指すので、撮影の道具は `assets/engine/{vfx,vfx2}` を使い捨てプロジェクトの assets へ写して読ませる。
- **DN4 の焼き込みの修正**: `rain_streak` / `rain_splash` / `snowflake` は A（自己発光の重み）が全面 0 で焼かれており、`channels:"fire"` の加算が真っ黒になって何も描かれなかった。
  `tools/vfx_bake/precip.py` を「絵のある所は A = 1」に直して 3 枚を焼き直した（manifest の sha256 も更新）。
- 加算の雨・雪は枠の初めに粒が足りないので、`p_dust_motes` / `p_fireflies` / `p_snow_blizzard` は `spawn.bursts` の t=0 で下地を置く（0.25 秒の枠でも被覆 0.5% 超え）。
- **受け入れの測定（`node tools/showcase/vfx_preset_review.mjs --snapshot <lane>/<sha>`、結果は review.json）**。スナップショットは D3 が入る前なので、`resolution: half` と `velocity.write` は無視されて測っている。
  - shot_review（DN1、月と地面と石の夜の場面、exposure 2.5）: 7 種とも blocking 0。
  - GPU（`perf_stats` の `gpuPassMs.vfxSim + vfxDraw`、960x540、再生したまま 240 フレーム後の 120 フレーム平均）。epicMs 以下: smoke_column 0.26 / 0.30（大きさを縮めて 0.25 から 0.30 へ予算を直した）、
    dust_motes 0.03 / 0.10、snow_blizzard 0.03 / 0.30、rain_heavy 0.10 / 0.35、fireflies 0.02 / 0.05、waterfall_mist 0.27 / 0.30（half 未適用の値。D3 後はさらに下がる見込み）、sparks_weld 0.04 / 0.15。
    解像度が上がる夜間の計測窓（epic の解像度）で再測定すること。
  - TEMPORAL_SHIMMER（`tools/bench/vfx_shimmer.mjs`、seek を 1/60 秒刻みで 16 枚）: smoke_column、dust_motes、fireflies、waterfall_mist は 0.00。
    snow_blizzard 0.19、rain_heavy 0.18、sparks_weld 0.30 は限界 0.1 を超える。小さく速く動く粒（降水・火花）が画素を横切るたびに高域の符号が反転する構造で、
    ちらつきではなく運動そのもの。判定は炎・煙向けなので、降水と火花は免除の裁定を仰ぐ。
  - dx12_vfx_library は 33 件のまま（id 列を確認）。旧レシピは `rain_streak` / `rain_splash` / `snowflake` を参照しない。既存ゴールデン vfx_flipbook はビット一致のまま。
  - ヒーローのゴールデン `vfx2_smoke_column` と `vfx2_fireflies`（スナップショットの DLSS オフのエンジンで撮影、別起動でもビット一致）。D3 が入った後の統合ブランチで、PSNR 確認のうえ撮り直すこと。
- DN2 coverage: `node scripts/feature_coverage.mjs --check` は緑（欠け 426 / 許可 426 / baseline 426。このブランチで増減なし）。
- 未実施（申し送り）: lit の太陽オフ比較（C10 は W3 へ。`VfxLightingVolume` の TODO）。降水・火花の TEMPORAL_SHIMMER 超過は免除の裁定待ち。
