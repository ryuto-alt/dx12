# LoadingOverlay 組み込みメモ（設計書 §5 / 段 C）

実装は `src/core/loading/`（`LoadingConfig.{h,cpp}` = 設定と純ロジック、`LoadingOverlay.{h,cpp}` = 窓・スレッド・描画）。

**v3.3.0 で配線済み**（`src/core/ApplicationLoadingOverlay.cpp`）。以下の「配線」の節は、その中身の説明。実際の配線は次のとおり:
- `Application::Initialize`（`m_sceneTransition` の直後）で `InitLoadingOverlay()` = `ReadLoadingConfig` + `SetLog` + `SetWaitForFirstPresent(true)` + `Attach`。
  `--headless` は hwnd を渡さず窓なし（WARP）。`--background` は重ね窓を画面外（-20000）に置く。
- プロジェクトを開いたとき（`LoadProject`）に `ReloadLoadingConfig()`。終了時（`Shutdown`、`CancelSceneLoad` の直後）に `Detach()`。
- 状態機械（`StartSceneLoad`）が `Request` する直前にゲーム領域の矩形を渡し、Lua の表があれば `SetNextLoadOptions`。読み込み中は `PumpSceneLoad` が毎フレーム矩形の変化に追従する。
- 最初のフレームの Present（`SceneLoadReveal` → `SceneLoadPipeline::NotifyFirstFramePresented`）を `LoadingOverlay::OnFirstFramePresented` が受けて重ね窓の不透明度を下げ始める。
- エディタで「シーンを開く」（`LoadRequest::runtime == false`）は既定で出さない（`SetShowForEditorOpen(true)` で出せる）。エディタの Play 中の切替は出る。
- Lua: `loadScene(path, opts)` / `fadeToScene(path, dur, opts)` / `sceneTransition(path, dur, opts)` / `transitionToScene(path, type, dur, opts)`（`scene.load` という関数は無い）。
  Trigger の `FadeToScene` は表を持てないので `loading.json` の設定だけが効く。`openTransition` は読むだけ（`SceneTransition` は閉じる・開くを同じ種類で動かす）。
- `SetCoverImage`（覆い切った最後の絵）は未配線。下地は設定の地色。
- 検証用の故障注入: 環境変数 `DX12E_LOADING_FAULT=throw` で描画スレッドに例外を起こす（重ね窓だけが閉じ、読み込みは続くことの確認）。
- ログ（Info）: `ロード画面: 出さずに終了`（150ms 未満）/ `ロード画面: 表示（…）` / `ロード画面: 終了（表示 ms、枚数、Present 間隔の最大、進捗 a→b、後戻り n 回）`。

## 構造

- メインスレッドは `ILoadListener` のコールバックで「コマンドを積んでイベントを立てる」だけ（ロックは一瞬）。
- 専用スレッドが、窓の生成・D3D11 / D2D / DWrite / WIC・DirectComposition・描画・Present を全部持つ。
  メインのスワップチェーン・キュー・ImGui・DeferredRelease には触れない。
- 出すかどうかは `ShowGate`（150ms 未満で終わるロードは一度も出さない）。`OnBeginLoading` で D3D / D2D と窓を（見えない位置で）用意し、
  静的な層を捨て描きして温めておく（出した瞬間の最初の Present が遅れない）。
- 窓は所有窓（`LoadMark` と同じ作り: 枠なし・`WS_EX_TOOLWINDOW | NOACTIVATE | TRANSPARENT | NOREDIRECTIONBITMAP`）。
  ゲーム窓が最小化・非表示のとき（`--background`）は画面の外（-20000）に置く。`gameWnd == nullptr` のときは窓を作らず、窓なしの面（WARP）へ描く（テスト・MCP）。
- スレッド内の例外・デバイス消失・DComp が使えない: 重ね窓を隠して `HasFailed()` を立て、ログを 1 行出す。読み込みは続き、プロセスは落ちない。以後このプロセスでは出さない。
- クロスフェード: 下地 = `SetCoverImage`（覆い切った最後の絵。無ければ設定の地色）。出して 180ms で様式の絵がフェードイン。
  S6 は `OnEndLoading`（または `SetWaitForFirstPresent(true)` のときは `NotifyFirstFramePresented`。来なくても 1.5 秒で自動）から
  不透明度を 250ms で 0 へ。最短表示時間と、進捗が 100% に着くまでは消さない。
- 進捗は `SceneLoadPipeline::Progress().Overall()`（atomic）をスレッドが直接読み、`ProgressEaser`（指数追従・単調・戻らない）で表示用にする。
  段の名前はメインが `OnStageChanged` で `Progress().Label()` をコピーして渡す（`Label()` はスレッド安全でないため）。

## 配線（Application 側）

```cpp
// 起動時 1 回（ウィンドウとパイプラインができたあと）
loading::LoadingConfig cfg; std::string err;
loading::ReadLoadingConfig(cfg, err);                       // assets/loading.json（無ければ既定 = gauge）。pak の中も vfs 経由
m_loadingOverlay.SetLog([](const std::string& s){ Logger::Info("{}", s); });
m_loadingOverlay.Attach(m_sceneLoadPipeline, hwnd, {x, y, w, h}, cfg);   // x,y = ゲーム領域のスクリーン座標（物理 px）

// 窓の移動・リサイズ・エディタのゲームビューの矩形が変わったとき
m_loadingOverlay.SetViewport({x, y, w, h});

// 覆い切った（S1 の遷移が閉じ切った）直後に、最後の絵を渡す（任意。無ければ地色）
m_loadingOverlay.SetCoverImage(bgra, w, h);                // 読み戻しはメイン側の既存のスクショ経路で

// 新シーンの最初のフレームを Present した直後（任意。SetWaitForFirstPresent(true) にしたとき）
m_loadingOverlay.NotifyFirstFramePresented();

// scene.load(path, {loading=, image=, transition=, tips=}) / Trigger FadeToScene の引数（次のロード 1 回だけ有効）
loading::OptionMap om; /* Lua のテーブルを OptionValue へ写す（下記） */
std::vector<std::string> warn;
m_loadingOverlay.SetNextLoadOptions(loading::ParseLoadOptions(om, &warn));   // BeginLoading より前に呼ぶ

// 遷移の種類と長さ（SceneTransition::Start の引数）。Attach 後はオーバーレイが設定の上書きを持つ
int closeKind = m_loadingOverlay.CloseTransition(projectDefaultKind);
int openKind  = m_loadingOverlay.OpenTransition(projectDefaultKind);
int closeMs   = m_loadingOverlay.CloseMs(projectDefaultMs);

// 終了時（Window の閉鎖）
m_loadingOverlay.Detach();                                   // リスナーを外してスレッドを合流
```

`LoadRequest` / `Begin` / `AdvanceTo` / `End` は L1 の `SceneLoadPipeline` が呼ぶ。`OnBeginLoading` が `staged == false`（エディタの通常の読み込み）でも呼ばれるので、
出したくない経路では呼ぶ側で `Attach` しないか `SetConfig` で `skipBelowMs` を大きくする。

### Lua の `scene.load` 第 2 引数（ScriptEngine は私の所有外。呼び出しはここ）

`loading::ParseLoadOptions(const OptionMap&, warnings*)` が受け取るキー:

| キー | 型 | 意味 |
|---|---|---|
| `loading` | 文字列 | `gauge` / `keyart` / `minimal` / `custom` |
| `image` | 文字列 | 背景画像 1 枚（assets 相対。`..`・絶対パス・ドライブ指定は拒否）。`loading` を省くと keyart になる |
| `transition` / `openTransition` | 数値 0..27 または名前（`FadeBlack` など。大文字小文字不問） | 閉じる / 開く遷移 |
| `tips` | 文字列または配列 | ヒント |
| `caption` | 文字列 | 文言 |
| `minShow` | 数値 ms | 最短表示 |

未知のキー・不正な値は `warnings` に積んで無視する（ロード自体は失敗させない）。Lua の table → `OptionMap` の写しは ScriptEngine 側
（数値は `isNumber/number`、文字列は `str`、配列は `isList/list`）。Trigger の `FadeToScene` の引数も同じ `OptionMap` に写して同じ関数へ。

## loading.json（正本）

```json
{
  "version": 1,
  "style": "gauge",                 // gauge / keyart / minimal / custom
  "images": ["ui/key.png"],         // keyart の既定は splash.json の image（Application 側で images が空のときに入れる）
  "accent": "#F0C23B",
  "background": "#000000",
  "caption": "",
  "tips": ["..."], "tipInterval": 4,
  "closeTransition": "Wipe", "openTransition": "Circle",
  "closeMs": 0, "openMs": 0,       // 0 = プロジェクトの既定
  "minShowMs": 0, "skipBelowMs": 150,
  "elements": [ { "kind": "image|text|gauge", "image": "...", "text": "{percent}%", "width": 0.2, "height": 0.2,
                  "color": "#FFFFFF", "loop": false,
                  "keys": [ { "t": 0, "x": 0.5, "y": 0.5, "scale": 1, "opacity": 1, "rotation": 0, "ease": "outCubic" } ] } ]
}
```

読み込みは `ReadLoadingConfig`（1 関数）だけ。L3 の DataDoc / UNOB へ移すときはこの関数の中身（`vfs::ReadAsset` + `ParseLoadingJson`）だけ差し替える。
検証は `ParseLoadingJson` / `ClampAndValidate`（範囲は丸めて warnings、パスの不正・キーの降順・未知の style などは errors）。

## エディタ

`src/editor/panels/LoadingSettingsPanel.{h,cpp}`（プロジェクト設定の「ロード画面」欄）。プロジェクト設定窓から次の 3 行で使う:

```cpp
static editor::LoadingSettingsPanel s_loadingPanel;       // プロジェクトを開いたときに s_loadingPanel.Load(assetsDir)
s_loadingPanel.Draw();                                    // 変更があれば検証して assets/loading.json へ原子的に保存
if (s_loadingPanel.PreviewRequested()) { /* RenderPreviewFrames の結果を窓に表示 */ }
```

## ヘッドレス / MCP（`loading_screen_preview` の元）

```cpp
loading::PreviewOptions po; po.durationMs = 3000; po.intervalMs = 16; po.width = 1280; po.height = 720;
loading::PreviewResult r = loading::RenderPreviewFrames(cfg, po);   // 窓なし。専用スレッドで描き、画像列 + 描画間隔の統計
// r.images[i].bgra（premultiplied BGRA8）。loading::WritePng で PNG に。r.renderIntervals = p50 / p99 / max（A1: p99<=20, max<=50）
```

`compositionIntervals` は窓なしでは取れない（合成クロックが無い）。実窓の合成クロックの間隔（`SummarizePresentIntervals` / `JudgeInterval`）は
実窓を出せる確認のときに限る（人が見る確認の 1 回で）。`LoadingOverlay::Stats().presentIntervals` は描画スレッドの Present の間隔。

## 既知の制限

- ゲージは起動画面（Graphite Gauge）の描画器をそのまま使うので、文字盤の周りの固定の文言（「起動シーケンス」「起動中」など）と工程名（コア / デバイス / シェーダー / アセット / ゲーム）が出る。
  ロード画面向けの文言に変えるには `SplashGaugeRenderer.cpp`（BD レーンの所有）側の変更が要る。
- DirectComposition の合成クロックでの pacing は使っていない（swapchain の waitable object + `Present(1, 0)`）。
- 実窓（DComp）の描画は、窓を出さない原則のため AI は目視していない。窓なしの面（同じ Painter）は PNG で確認済み。リリース前に人が 1 回見る。
