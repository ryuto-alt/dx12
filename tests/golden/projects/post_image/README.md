# post_image

ポスト画質の検証用ゴールデン（PI-01b / W1-NB4）。`tools/bench/temporal_metrics.mjs` と `energy_check.py` が使う 5 シーン（4 つがゴールデン、`taa_torture_fx` は時間方向の指標専用）。
プリミティブと手続きの空だけで組む（外部アセットなし）。既存シーン（golden_core ほか）には触れない。

| シーン | 何を見るか | 動かすもの（temporal_metrics が MCP で毎フレーム動かす） |
|---|---|---|
| taa_torture | 回る細い柵、高速パーティクル、発光の火花、サブピクセルの縞（TAA の残光・ちらつき・遮蔽解除） | `FenceHub` の回転、`GhostOrb` の出し入れ |
| taa_torture_fx | taa_torture の全部（同じ順・同じ値）に、粒子の尾と細い形状の試験を足したもの。**ゴールデンには登録しない**（taa_torture のゴールデンを変えないため別シーン）。足したものは初期状態では地面の下（y=-50）か画面の左端 | `TrailEmitter`（動く加算の粒子。段階 `particle_trail`）、`Campfire`（UnoFX の p_campfire。`vfx_seek` で時刻を固定。段階 `particle_trail_fx`）、`WireMesh_*` 金網と `PowerLine_*` 電線（太さ 0.012 m。静止。段階 `thin_wire`） |
| dof_chart | 点光源の格子（ボケの形）と合焦面のテストチャート | なし（エネルギーの比は DoF の ON / OFF で撮る） |
| mb_wheel | 回る車輪とカメラのパン（モーションブラー） | `Wheel` の回転、カメラの横移動 |
| hdr_range | 空と日向（約 6e3〜8e3 nit）、室内 1 nit、Lamp 64 nit（物理ライティング単位・手動 EV100 15） | なし |

注: 仕様の「太陽円盤 1e9 nit・発光 1e5 nit」は未実現。発光強度の上限が 64（`kEmissiveIntensityMax`）で、手続きの空に太陽円盤が無いため。

- `taa_torture_fx` の段階（W2-NB-B2）: `node tools/bench/temporal_metrics.mjs --scene taa_torture_fx --phase particle_trail,thin_wire`。`particle_trail` は放出器を 12 枚動かしてから消した後の 24 枚の尾のエネルギー（`tailEnergy` の合計と `tailRatio`）、`thin_wire` は金網と電線のちらつき。TAA v2 の合否は quality=0 の値との比。
- 静止画（golden.mjs の決定論スクショ）はシーンの初期状態をそのまま撮る。動きの検証は `tools/bench/temporal_metrics.mjs`。
- シーンの再生成: `node tests/golden/projects/post_image/gen_scenes.mjs`（出力は assets/scenes/*.json。手で JSON を書き換えない）。
- エンジンへ MCP で編集を入れると自動保存がシーン JSON に書き込みうるので、`temporal_metrics.mjs` はプロジェクトを一時フォルダへコピーしてから開く。
