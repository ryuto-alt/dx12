# fsr_compare（FSR 3.1.6 との比較ハーネス。オフライン・出荷しない）

自前の TAAU（`TaaPass` の TAAU 版 + RCAS）と AMD FSR 3.1.6（解析版。FidelityFX SDK 2.4.0 の `upscalers/fsr3` の MIT のファイル）を、
**同じ内部解像度・同じジッタ・同じ入力（色・深度・速度・リアクティブ）**で並べ、FLIP・flicker・ghost の表を出すための場所です
（EXEC_W2 の BD-B7「FSR 3.1.6 との比較」。O6 の報告に、自作が FSR より 10% 以上悪い指標があれば併記する）。

## 状態

**ハーネスの本体は未実装です**（この項目の時間内に FSR 3.1.6 の取得とビルド、DX12 の入力の受け渡しまで届かなかった）。
このフォルダには、置き場・ライセンスの表記・ビルドの約束（出荷するターゲットにリンクしない）だけがあります。
自作側の指標は `tools/bench/taau_eval.mjs`（FLIP）と `tools/bench/temporal_metrics.mjs`（flicker / ghost / 粒子の尾 / SSIM）で取れます。
FSR 側の数値を同じ手順で取る道具が入るまで、比較の表は作れません。

## 約束（CMake の依存の表）

- このフォルダはルートの `CMakeLists.txt` から `add_subdirectory` しない。単独の CMake プロジェクト（`cmake -S third_party/fsr_compare -B build/fsr_compare -DUNO_FSR_SDK_DIR=<FidelityFX-SDK 2.4.0>`）としてだけ建てる。
- 出荷するターゲット（`DX12Engine` / `GameRuntime` / インストーラ）は、このフォルダのどのターゲットにもリンクしない。FSR のバイナリ（署名 DLL）もリポジトリへ入れない（SDK は各自が取得する）。
- 使うのは SDK のうち MIT と列挙されたファイル（`upscalers/fsr3/include/...` の FSR2 / FSR3 のソースとシェーダ）だけ。それ以外（署名 DLL など）は「バイナリ再配布のみ」なので使わない。

## 予定の手順

1. `tools/bench/` の撮影（`taa_torture_fx`、`sc2_taau`）で、内部解像度の色（ジッタ込み）・深度・速度・リアクティブ・ジッタ（px）・露出を PFM / EXR で書き出す（エンジン側のダンプは未実装）。
2. このフォルダの実行ファイルが、書き出した入力で FSR 3.1.6 を 64 フレーム回し、表示解像度の PFM を書く。
3. `taau_flip.py` と同じ FLIP・flicker・ghost の計算で、自作と並べた表にする。

ライセンスの表記は `NOTICE` を見ること。
