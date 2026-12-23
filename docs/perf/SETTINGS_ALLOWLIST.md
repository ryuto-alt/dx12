# プロジェクトの settings.json の許可リスト（SCENE_LOAD_UNOPAK_DESIGN §7）

- 2026-12-14 段 0 の調査結果。**挙動は変えていない**（読み書きの実態を洗い出して分類しただけ）。
- 対象は `<プロジェクト>/settings.json`（エディタ）と、配布ゲームの exe の隣の `settings.json`。両方とも `Application::PersistGet/PersistSet`（`core/ApplicationScene.cpp:334-383`）が読み書きする。
- 形式は「キー → 数値」だけ。`LoadPersistStore` は数値以外の値を**黙って捨てる**（`v.is_number()`）。書くのは `SavePersistStore` で、読み込んだ全キー＋追加したキーをそのまま書き戻す（未知のキーも残る）。

## 読み書きの入口

| 入口 | 場所 | 備考 |
|---|---|---|
| 読み（起動） | `Application::Initialize`（`core/Application.cpp:256-300`） | `video_vsync` とトランジションは常に読む。残りは `gameMode` のときだけ |
| 読み（プロジェクトを開く） | `Application::LoadProject`（`core/ApplicationProject.cpp:1094-1200`）、`LoadTransitionPrefs`、`ApplyBackupPolicyFromSettings` | `m_persistLoaded=false` で読み直す |
| 読み（遅延機能） | `ApplicationLazyFeatures.cpp:50`（`ReadMode`） | キーが変数経由（`feature_*`） |
| 読み（品質プリセット） | `QualityPresetApply.cpp` | `quality_preset` |
| 書き | MCP の `set_*` ツール、エディタの各窓、`display.*`/`savePersist`（Lua）、新規プロジェクト作成（`project/Project.cpp:154-165`。`shadow_quality` と `video_vsync` だけ） | |
| 配布時のコピー | `ApplicationBuild.cpp:189-201` が開発機の `settings.json` を出力フォルダへ**丸ごとコピー** | P12。開発機の設定が混ざる原因 |
| 配布ゲームの置き場所 | `PersistPath()`（`ApplicationScene.cpp:306-312`）は exe の隣の `settings.json` | D2 で `%LOCALAPPDATA%` の `settings.bin` へ移す |
| 別ファイル（この表の対象外） | `build_settings.json`（`ApplicationProject.cpp:42-83`、エディタ専用）、`input_bindings.json`、`scripting.json` / `hardware.json` / `network.json`（プロジェクト直下）、スプラッシュの利用者設定（`SplashScreen.cpp:223`、別の場所） | |

## 分類

「出荷してよい既定値」＝クック時に取り出して `.unopak` の既定値の表へ入れる（プレイヤー側の変更は `settings.bin` に保存）。「エディタ・開発専用」＝出荷しない。

### 出荷してよい既定値（許可リスト）

| キー | 範囲・既定 | 読む場所 | 読む条件 | 書く場所 | 備考 |
|---|---|---|---|---|---|
| `video_vsync` | 0/1（既定 0） | `Application.cpp:256` | エディタ・ゲーム | `ApplicationRender.cpp`（オプション・ツールバー）、Lua `display:setVSync`、新規プロジェクト | エディタの値がゲームへ引き継がれる仕様 |
| `video_mode` | 0 窓 / Borderless / Fullscreen | `Application.cpp:289,308` | ゲームのみ | Lua `display.*`、オプション | |
| `video_w`, `video_h` | px（0 = 指定なし） | `Application.cpp:290-291` | ゲームのみ | 同上 | プレイヤーの画面ごとに違う値＝既定としては 0 のまま出すのが安全 |
| `video_fps` | fps 上限（既定 = コード側の値） | `Application.cpp:265` | ゲームのみ | オプション | |
| `render_scale` | 0.x〜（既定 1.0） | `ApplicationProject.cpp`（LoadProject）、`Application.cpp:1288` | エディタ・ゲーム | 品質窓・MCP `set_render_scale` | 品質プリセットとは別軸 |
| `drs_enabled`, `drs_target_ms`, `drs_min_scale`, `drs_max_scale` | 0/1（既定 0）、ms（15.5）、倍率（0.5 / 0 = 自動。OFF のときの内部解像度まで） | `ApplicationDynamicResolution.cpp` | エディタ・ゲーム | MCP `set_render_scale` の drs 系 | 動的解像度。TAA（DLSS / TAAU なし）では `render_scale` が自動の上限になる |
| `shadow_quality` | 0..3（1024/2048/4096/8192） | `Application.cpp:277` | ゲームのみ | 影の窓・新規プロジェクト・MCP | |
| `shadow_csm_lambda` | 0..1 | `Application.cpp:281` | ゲームのみ | 影の窓 | |
| `shadow_csm_band` | 0..5 | `Application.cpp:283` | ゲームのみ | 影の窓 | |
| `shadow_depth_bias` | 0..0.05 | `Application.cpp:285` | ゲームのみ | 影の窓 | |
| `texture_compression` | 0/1/2（既定 1） | `Application.cpp:288`、`ApplicationProject.cpp:1197` | エディタ・ゲーム | 手書き | 0 は「絵が壊れたときの逃げ道」。クックの BC 方針と関係するので F 段で扱いを決める |
| `render_instancing` | 0/1（既定 1） | `Application.cpp:266` | ゲームのみ | MCP | A/B 用だが、配布でも効く既定値 |
| `instance_gpu_threshold` | 0 = 無効（既定 1024） | `Application.cpp:267` | ゲームのみ | 手書き | |
| `render_clustered` | 0/1（既定 1） | `Application.cpp:270` | ゲームのみ | 手書き | 0 は旧経路へ倒す A/B 用 |
| `render_depth_prepass` | 0/1（既定 0） | `Application.cpp:271` | ゲームのみ | MCP `set_depth_prepass` | |
| `render_occlusion_culling` | 0/1（既定 0） | `Application.cpp:272` | ゲームのみ | MCP `set_occlusion` | |
| `scene_transition_type` | 0..(型の数-1) | `ApplicationScene.cpp:391` | エディタ・ゲーム | トランジション窓・Scene Flow 窓 | シーン切替の既定演出。設計 §5.2 の `loading.json` と重なる＝C 段で統合を検討 |
| `scene_transition_dur` | 0.1..5.0 秒 | `ApplicationScene.cpp:395` | エディタ・ゲーム | 同上 | |
| `feature_dlss`, `feature_ssgi`, `feature_raytracing` | 0 無効 / 1 自動 / 2 常時（既定 1） | `ApplicationLazyFeatures.cpp:50`（`Key(f)`） | エディタ・ゲーム | 手書き | 遅延初期化の方針。キーが `Key()` の中にあるので grep では見つからない（見落とし注意） |

### エディタ・開発専用（出荷しない）

| キー | 読む場所 | 理由 |
|---|---|---|
| `quality_preset` | `QualityPresetApply.cpp` | 品質プリセットの UI / MCP はエディタだけ（配布ゲームには無い）。個々の値（影・render_scale など）は上の表のキーで出す |
| `backup_enabled`, `backup_generations`, `backup_max_mb`, `backup_interval_sec` | `Application.cpp:3582-3585`（`ApplyBackupPolicyFromSettings`） | シーンのバックアップ。ゲームでも `LoadTransitionPrefs` 経由で読まれてしまうが、使わない |
| `git_auto_fetch`, `git_checkpoint_auto`, `git_checkpoint_minutes` | Git 関連の窓 | エディタ専用 |
| `vg_auto`, `vg_auto_min_triangles`, `vg_auto_max_materials` | `resource/VgAutoCook.cpp`（`vfs::InGameMode()` では動かない） | 仮想ジオメトリの自動クック。エディタ専用 |

### ゲームが実行中に書くキー（出荷対象ではなく、プレイヤー側のデータ）

- Lua の `savePersist(key, 数値)` / `loadPersist(key, 既定)`（`ScriptEngine.cpp:2032`）が使う、**ゲーム側が決める任意のキー**（例: 音量、難易度）。
  - 現状は同じ `settings.json` の中でエンジンのキーと混ざっている。キー名の衝突を防ぐ仕組みは無い（Lua が `video_vsync` を書くこともできる）。
  - 設計での扱い: これらは「許可リスト」に載せず、プレイヤーの `settings.bin` にだけ入れる。ゲームが初期値を出荷したい場合は、`loadPersist` の第 2 引数（既定値）で足りる。
  - 開発機の `settings.json` に残っているテスト用のキー（`savePersist` の名残）が配布物に混ざるのが現状の問題（P12）。許可リスト方式にすれば混ざらない。

## 実装メモ（段 E / F のため）

1. クックの取り出しは「許可リストにあるキーだけ」を `settings` の既定値の表へ入れる。許可リストの正本はこの表（コードに持つときは `kShippedSettingKeys` のような 1 か所の定数にして、このドキュメントへのリンクをコメントに書く）。
2. 許可リストに無いキーが開発機の `settings.json` にあったら、ビルドのログに「出荷しないキー: …」と出す（失敗にはしない）。
3. `feature_*` のように **キーが変数経由で渡るもの**は grep で漏れる。許可リストのテストは「リストの各キーが `PersistGet` の呼び出しで実際に使われているか」ではなく、「ゲームモードで `PersistGet` が引いたキーを実行時に記録し、許可リストに無いキーがあれば失敗」にするのが確実（ゲームを起動する E2E で拾う）。
4. `video_w` / `video_h` / `video_mode` はプレイヤーの環境に依存する。既定としては「指定なし（0）」を出し、実値はプレイヤー側の `settings.bin` にだけ書く。
5. 数値以外の値は読み込みで捨てられる。許可リストは数値のキーだけ（文字列の設定が必要になったら、別途形式を決める）。
