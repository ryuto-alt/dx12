# 描画の回帰テスト（ゴールデン画像）

固定シーン × 固定カメラを**決定論スクショ**で撮り、`tests/golden/*.png` と比べる。
実体は `tools/bench/golden.mjs`、設定は `tests/golden/golden.json`、ネイティブ解像度の画素ハッシュは `tests/golden/baseline.json`。

## 回し方（ローカル）

```
run_golden.bat                 # 純関数のテスト → 3D（core_*）+ UI を撮って比較
run_golden.bat --update        # 意図した絵の変更のときだけ基準を撮り直す
run_golden.bat --only core_pbr_spheres --repeat 2   # 決定論も確かめる
run_golden.bat --group repeat --repeat 2             # DDGI/DXR の別枠（core_new_scene_gi）
```

- exe: `DX12_ENGINE_EXE` → `build/dev/DX12Engine.exe` → `build/release/...` の順で最初にあるもの（`--exe` で明示も可）。
  起動は `tools/engine_instance.ps1` 経由（`--headless`）。exe / DLL / shaders / assets をインスタンス専用フォルダ
  （`%LOCALAPPDATA%/UnoEngine/agent-instances/golden-3d-<リポジトリパスのハッシュ>`）へコピーしてから起動するので、ビルド出力を握らず次のビルドが LNK1104 にならない。
- **`core_*`（リポジトリ内で完結）**: `tests/golden/projects/golden_core`（プリミティブと手続きの空だけ）の 5 シーン
  （PBR 球の列 / CSM / 半透明 / ポスト・発光 / ロード時の既定値 = 設定ブロックの無い手書きシーン）。別枠 `core_new_scene_gi` は実際の new_scene の結果（下記 group:"repeat"）。どの PC でも必ず回る。シーンは `gen_scenes.mjs` で再生成する。
- **手元のゲーム由来の 4 件**（perftest_ddgi_probe / perftest_stress_5000 / nocturne_hall / junction_f6）は `requiresProjectsRoot:true`。
  環境変数 `DX12_GOLDEN_PROJECTS_ROOT=<PerfTest/Nocturne/Junction の親フォルダ>` があるときだけ回し、無ければ**対象から外す**（SKIP の見かけ合格にしない）。
  基準画像は撮った PC のもの（旧 launchEngine で 1043x587）。★今の launchEngine は engine_instance.ps1 経由で 977x550 なので、そのプロジェクトがある PC で一度 `--update` して撮り直すまでは環境違い（strict では不合格）になる。
  `--only` はこの絞り込みの後に効く（環境変数なしで `--only nocturne_hall` と名指ししても「対象のシーンが無い」）。
- 既定は `--strict`（プロジェクトが見つからないシーンは不合格）。緩めるのは `--no-strict`。
- `group:"repeat"` のシーン（DDGI / DXR など決定論が崩れるもの）は通常実行に含めず、`--group repeat` で別枠に回す。今は `core_new_scene_gi` が該当: 実際の `new_scene` コマンド（Grid + Ground + Cube + DirectionalLight + MainCamera + `gi::ApplyNew` = DDGI 自動配置 / 環境光 0 / SSGI / RT 影）の結果。新規シーンの既定プリセットを変える作業はこれで検出する（`scene` ではなく `newScene:true`）。`requiresDxr:true` が付いており、インライン RT 非対応のハード（`get_dxr` の `raytracingTier` が 1.1 未満、または `highestShaderModel` が 6.5 未満）では撮らずに SKIP になる。対応ハードなのに `supported:false` のとき、または `get_dxr` が例外のときは FAIL（回帰扱い。新 GI が使えない環境の絵は基準と別物になるため）。
- **参照用（`referenceOnly:true`）**: ほかの検査が比べる相手として撮るだけで、基準を持たないシーン（`vfx_lowres_full` / `vfx_lowres_vel` / `vfx_smoke_sort_none`）。`group` も要る。
  `golden.test.mjs` は、この印の無いシーンに基準が欠けていれば不合格にする（`group` だけでは許さない）。
- 新しい `core_*` の基準は RTX 5060 で `--update --repeat 2` して撮った（同一セッションで 2 枚が 1 ビットも違わないことを確認）。ネイティブ解像度は 977x550。
- 出力は `build/golden-out/`（撮った絵・`*.diff.png`。違う画素は赤）。
- 純関数（縮小・差分・判定・プロジェクト解決）だけなら GPU 不要: `node --test tools/bench/golden.test.mjs`。

## 解像度の固定と GPU 別の基準（2026-12-16）

- 3D ゴールデンは撮影時に `--view-size 960x540 --size 960x540` を渡す（`golden.mjs` の `DEFAULT_VIEW_SIZE`。entries の `viewSize` で上書き可）。
  以前は表示矩形が（オフスクリーンの）ウィンドウの大きさで決まり、メイン機（RTX 5060）は 960x540、サブPCは 878x494 になって基準と比べられなかった。
  固定後は機械に依らず native が 960x540 になり、旧版を建て直して A/B する必要は無い。
- **別の GPU でも既定の基準と比べる**: RTX 3060 Laptop（サブPC）で v3.6.0 の 3D 19 シーンを撮ると、5060 で撮った既定の基準に対して差画素 0.000%・平均差 0.001〜0.005 で全部合格した（許容差の内）。3D には GPU 別の基準は要らない。
- **UI ゴールデンは GPU（とラスタライザ）の差で 0.18〜0.25% ずれる**（許容 0.1% 超）。そのため `tests/golden/gpu/<GPU キー>/` に GPU 別の基準を置ける:
  ```
  tests/golden/gpu/nvidia-geforce-rtx-3060-laptop-gpu/ui/<id>.png        基準 PNG（3D は <id>.png をここへ直置き）
  tests/golden/gpu/nvidia-geforce-rtx-3060-laptop-gpu/baseline/<id>.json 記録
  ```
  - GPU キー = GPU 名（`nvidia-smi`、無ければ WMI）を小文字・ハイフンにしたもの。環境変数 `GOLDEN_GPU_KEY` か `--gpu-key <キー>` で指定、`--gpu-key none` で使わない（既定 `auto`）。
  - フォルダがあれば、その中にある ID だけ既定の基準より優先する。無い ID は既定の基準で比べる。実行の先頭に `GPU: … キー=… GPU 別の基準=…` を出す。
  - 撮り直し: その GPU の機械で `node tools/bench/golden.mjs --update --gpu-update [--ui-only|--only a,b]`（書き込み先が `gpu/<キー>/` になる。既定の基準は触らない）。
  - 今ある GPU 別の基準: RTX 3060 Laptop の UI 21 件（v3.6.0 で撮影）。
- サブPCでは `pwsh tools/subpc/sp.ps1 golden -Pool pool-N`（`docs/AGENT_HARNESS.md`）。3D + UI の 40 シーンで約 4 分。

## UI v2 が既定になったあとの UI ゴールデン（v3.8.0〜）

v3.8.0 で UI v2（新しい見た目）が既定になった。UI ゴールデンは次の分担にしている。

- **既定の基準（`tests/golden/ui/`、RTX 5060 で撮影）は旧い見た目のまま。** `golden.mjs` は GPU 別の基準が無い UI シーンを `--ui-v1` で撮って、この基準と比べる。
  既存の基準をそのまま使えるので、メイン機でビルドし直して撮り直す必要が無い（旧い見た目が 1 版だけ残っている間は、これで旧い見た目の回帰を見張る）。
- **v2 の UI は GPU 別の基準で見張る。** `tests/golden/gpu/nvidia-geforce-rtx-3060-laptop-gpu/ui/`（サブPC）は v2 で撮り直した。
  `golden.mjs` は、その ID の PNG が GPU 別の基準にある UI シーンだけ `--ui-v1` を付けずに（= v2 で）撮る（`uiUsesV2`）。
  撮り直しは、サブPCで `node tools/bench/golden.mjs --ui-only --update --gpu-update`（v2 で撮り、書き込み先は `gpu/<キー>/`。既定の基準は触らない）。
- 既定の基準を v2 で撮り直すのは、RTX 5060 のメイン機でビルドできるときにやる（今回は撮っていない）。撮り直したら `uiUsesV2` の条件を外して全シーン v2 に揃える。
- 3D のゴールデンは UI v2 に影響されない（`core_*` などは UI を写さない）。v3.8.0 でも 1 回回して不変を確かめた。
- 旧い見た目で何かを確かめたいときは、起動引数 `--ui-v1`（設定 ui.v2=OFF と同じ。引数が強い）。

## 判定

1. `bitExact` … ネイティブ解像度の SHA-256 が基準と同じ（参考情報）。
2. 合否 … 640x360 へ面積平均で縮めて画素ごとに比較。違う画素 0.1% 以下かつ平均差 0.25 以下で合格。

★基準は撮った PC の GPU / ドライバに依存する。別の GPU では 1 LSB 以上ずれ得るので、
CI で回す場合は基準を撮った GPU と同じランナーで回すこと（GitHub-hosted の Windows には GPU が無く、エンジンもビルドできない）。

## UI ゴールデン（kind:"ui"。大改修の安全網）

エディタ UI（ImGui 込みの最終画面）の見た目が意図せず変わっていないかを見る。3D のゴールデンとは別枠で、`golden.json` の `kind:"ui"` のシーンが対象。

```
node tools/bench/golden.mjs --ui-only                  UI だけ基準と比べる
node tools/bench/golden.mjs --ui-only --update         UI の基準（tests/golden/ui/*.png）を撮り直す
node tools/bench/golden.mjs --ui-only --force-theme b  default のシーンを --theme-variant b で撮って比べる（差分を検出できる確認用。FAIL が正しい）
node tools/bench/golden.mjs --no-ui                    3D のゴールデンだけ回す
```

- 起動は `tools/engine_instance.ps1` 経由の **`--background`**（exe のコピー・窓は人の画面に出ない・実マウスに触れない）。データ領域と `imgui.ini` はインスタンス専用なので、人の設定に左右されず**既定レイアウト**で始まる。
- 決定論は 3 つで作る:
  1. `--ui-deterministic`: UI の時計 `ui::clock::Now()`（`src/gui/UiClock.h`）が「フレーム番号 × 1/60」になり、`io.DeltaTime` も 1/60 固定、キャレットは点滅せず、仮想カーソルは描かれない。W1-A2 の `ui::anim` もこの時計を使う。
  2. `imgui_screenshot {hideCursor:true}`: 仮想カーソル（矢印・波紋）を絵に写さない。
  3. `step_frames` で warmup（既定 120 フレーム）してから撮る。
- 同じセッションで毎回 2 枚撮り、ネイティブ解像度で **1 ビットも違わない**ことを確かめる（違えば FAIL。`build/golden-out/<name>.repeat-diff.png`）。
- 比較は 3D と同じ（640x360 へ面積平均で縮め、同じ許容差）。揺れる領域（トースト・時刻）は `masks: [[x0,y0,x1,y1]]`（0..1 の割合）で塗りつぶしてから縮める。
- 撮影用プロジェクトは `tests/golden/ui_project`（`--new-project --template empty` で作った最小構成）。実行のたびに `build/golden-out/ui_project` へコピーして使う。
- 組み合わせ: DPI 100% / 150% × テーマ default / b × レイアウト default / material / lighting の 12 通り（`golden.json` の `dpi`・`theme`・`layout`）。material / lighting は撮影前に `editor_command_run {id:"workspace.material"}` などで切り替える。material は、マテリアルグラフ窓の GPU パス（RenderGpu）が RT を戻さず ImGui が何も描かれなかった不具合の回帰検出を兼ねる（C3）。
- ★**カバーしていない範囲**: 各シーンは 3D ビューポート全面（約 31%）を `masks` で塗りつぶしている（DDGI / SSGI / RT 影のノイズが ±1 LSB 揺れるため）。ビューポート内のオーバーレイ（ライト・カメラ・音源アイコン、選択の描画）は**このゴールデンでは検出できない**。別途、決定論なシーン（GI / RT 影を切った撮影専用シーン）か、3D 画像だけを覆うマスクの検討が要る。
- 複数 worktree で同時に回しても衝突しないよう、インスタンス名は `golden-ui-<リポジトリパスのハッシュ>`。同じ worktree で 2 本同時に回すのは不可。
- 基準 PNG は 2880x1620（DPI 150% の native）などで撮っている。baseline.json の `commit` は撮影時の HEAD（dpi100 の 2 件はキャプチャ処理の追加前の親コミットを指しているが、基準画像の内容とは無関係）。
- 環境（GPU・ドライバ・フォント）が変わると基準とずれうる。ネイティブ解像度が違うときは SKIP（`--strict` で不合格）。

## CI への組み込み案（自前 GPU ランナー）

`.github/workflows/` はクラウドのセッションから push できないため、ここに案だけ置く。

```yaml
  golden-render:
    name: Golden render (self-hosted GPU)
    runs-on: [self-hosted, windows, gpu]
    steps:
      - uses: actions/checkout@v4
      - uses: actions/setup-node@v4
        with: { node-version: '24' }
      - name: Build engine
        run: |
          cmake --preset windows-release
          cmake --build --preset windows-release
      - name: Golden
        env:
          DX12_GOLDEN_PROJECTS_ROOT: D:\golden-projects
        run: run_golden.bat --strict
      - uses: actions/upload-artifact@v4
        if: always()
        with: { name: golden-out, path: build/golden-out }
```

## ルックデブ（MH-1。`lookdev_*`）

材質・ライティングの見た目を V1（既定）と V2（`UNO_SHADING_V2`）で撮り分けて検証する 4 シーン。`golden_core` に入っていて、V1 の絵は通常のゴールデンとして登録済み（`tests/golden/entries/lookdev_*.json`）。

| ID | 見るもの |
|---|---|
| `lookdev_grid` | 粗さ（7 列）x 金属度（7 行）の球、18% グレーカード、24 パッチ（ColorChecker 近似。色は線形で書く: グレーカード 0.18、パッチは sRGB から線形へ変換。エンジンは entity の color を線形の乗数として読む） |
| `lookdev_grazing` | 高タイリングの法線マップ（手続き生成）の床をかすめる角度で。スペキュラ AA・水平線。向かい風の低い太陽 |
| `lookdev_glass` | 縞の前のガラス（blend + IOR）、色つきの透過、クリアコート |
| `lookdev_emissive_room` | 太陽の無い閉じた部屋（床・天井・四方の壁。カメラは部屋の中）。発光パネル・発光球・点光源 3 灯 |

- シーンは `tests/golden/projects/golden_core/gen_scenes.mjs`、法線マップと `.dxmat` は `gen_lookdev_textures.mjs` で再生成する（外部アセットなし）。
- `pwsh tools\lookdev_check.ps1 [-Only lookdev_grid] [-Port N] [-V2RecordOnly]`: 4 シーンを V1 / V2 で撮り（各 2 回。決定論を確かめる）、
  V1 と V2 の差、輝度の統計、`perf_stats` の `gpuPassMs.mainScene` を JSON（既定 `%USERPROFILE%\dx12-scorecard\lookdev\lookdev_check.json`）に出す。
  終了コード 0 = 合格 / 1 = 不合格（決定論の崩れ・V2 が V1 から逸脱・撮影失敗）/ 2 = エラー。全機能 OFF の V2 は V1 と同じ絵（C3）なので、既定のしきい値は
  差画素 0.1% 以下・平均差 0.25 以下。MH-2 などで V2 を意図して変えたら `-V2RecordOnly` に切り替え、V1 のゴールデンはそのまま残す。
- GPU の時間は記録だけで合否に使わない（性能の合否は夜間の計測窓）。FLIP は `tools/parity` の venv（`pwsh tools\parity\setup.ps1`）があるときだけ
  V1 → V2 で計算する。FLIP の詳細は `<out>\flip\` 以下に出る。
- `-PtReference [-PtSpp 1024] [-PtFlipMax 0.08]`: 各シーンをエンジンのパストレーサー（`render_reference`、同じカメラ・撮った絵と同じ大きさ）で描いて
  `<out>\<id>.pt.png` / `.pt.pfm` を作り、最後のリビジョン（既定 V2）と FLIP（`flip_ldr_mean`）を比べて上限を超えたら不合格にする。
  1 シーン 20〜40 秒の GPU を食うので離席中に回す（既定は切）。FLIP を計算できないとき（venv 無し・基準が maxSeconds で打ち切り）は合格にせず inconclusive（終了コード 2）、比較の失敗は不合格。基準は線形の PFM に parity 側で engine_aces を掛けて比べ、ラスタ側の post 設定は JSON の `rasterPost` に残す。
  既に基準画像があるなら `-ReferenceDir`（`<id>.png`）で渡せる。
- ポートは `-Port` か `LOOKDEV_PORT` が必須（他レーンのポートを取らないため空きの自動選択はしない。無いと終了コード 2）。
- 白い炉（furnace）のシーンと異方性・sheen の撮影は W1 では持たない。MH-1 の白い炉は CPU の方向アルベド（下）で見て、
  シーン（`lookdev_furnace`、aniso / sheen 付き）は MH-2 で足す（baseline は新しい ID で）。
- CPU 側の物差し: `tests/shading_brdf_test.cpp`（`ShadingBrdfTests`）の白い炉・相反性に加え、V2 の方向アルベドを 1024² の格子で積分する（白い金属 0.97〜1.01）。
  `BrdfV2.hlsli` の中身が入る（MH-2）ときは、テストの `EvalV2` を差し替える。
- 純関数の単体テスト: `node --test tools/lookdev`。
