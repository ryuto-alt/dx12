# R4 設計: Application.h を薄くする(設計だけ。実装は R4 開始可の連絡の後)

起点: `release/v3.3.0`(139cc10c)。計画は `dx12-scorecard/program/REFACTOR_BUILD_SPEED_PLAN.md` の R4。
この文書は **実装しない**。並行レーン(release/v3.3.0 統合、loading-hookup、dbg-recorder、dbg-mcp / lua / play / panel)が統合された後に、メインが「R4 開始可」と伝えてから着手する。
挙動は変えない(純粋なリファクタリング)。1 回のコミットで動かすのは 1 サブシステムまで。

## 1. 現状(2026-12-15 の実測と読み取り)

- `src/core/Application.h` 2,585 行。`class Application` は public / private の 2 ブロック(192 行目〜、399 行目〜、1211 行目〜、1214 行目〜)に **`m_` で始まる識別子が約 570 種**(データメンバ。宣言 555 行)。
  メンバ関数の宣言も同じヘッダにあり、`RegisterMcp*Methods()` だけで 30 本以上。
- 直接 include 11 TU + `ApplicationInternal.h` 経由 59 TU。Application.h を 1 行変えると **全 Application 系 TU(約 70)** と、それを include するテスト・エディタ側が再コンパイルされる。
- Application.h の include には「値メンバで持つので完全型が要る」ものが約 20 本(`VgGpuTypes.h` / `McpDeferred.h` / `McpUndoTrack.h` / `PlaySession.h` / `ActionMap.h` / `IblSetCache.h` / `ClusteredLightCulling.h` / `DecalSystem.h` / `LightCookieSystem.h` / `ApplicationGpuInstance.h` / `SceneLoadPipeline.h` ほか)。
  これらのヘッダが変わるだけでも全 TU が再コンパイルされる。**値メンバを「サブシステムの unique_ptr(前方宣言)」へ移すのが R4 の核**。
- 既にある逃げ道(R4 はこれを広げる):
  - `core/AppAccess.h` … private に触る関数の入口。レーンごとのブロック(`lane-A..D`)へ static 関数を足す。Application.h を触らずに済む足し口の先行例。
  - 不透明ポインタ `FeatureRegistry`(`renderer/RenderStageHooks.cpp`)/ `RenderBackendExt`(`graphics/RenderBackendExt.cpp`)。Application.h は前方宣言と deleter だけを持つ。
  - 仮想ジオメトリ P4 は「データメンバを足さない = 状態は `m_vg` の中」と明記されている(`ApplicationVg.cpp`)。この形が目標。
  - MCP ハンドラ表 `m_mcpMethods`(method 名 → `McpHandler`)と `RegisterMcp*Methods()`。`Application.h` に 1 行ずつ宣言が要るのが唯一の難点。

## 2. メンバのグルーピング(サブシステム候補)

Application.h の節見出し(行番号は 139cc10c)を機能別にまとめた。右端は値のまま持っていて完全型が要る主な型。

| サブシステム候補 | 行範囲(概算) | 主なメンバ | 現在の include の理由 |
|---|---|---|---|
| Frame / Window / Core(残す) | 192〜400, 1211〜1230 | `m_window` `m_graphicsDevice` `m_swapChain` `m_srvHeap` `m_engineMode` `m_isGameMode` | Window.h / GameClock.h(軽量。残す) |
| Editor 仮想入力 / DPI / 診断フック | 237〜310 | `m_virtualInputRuntime` ほか | 小さい |
| Render 分割 / 画面分割 / CameraRT | 407〜460 | `m_camRt` `m_camRtFrameNo` `m_camRtSceneGen` | 前方宣言済み |
| **Mcp 状態** | 461〜660, 1249〜1292, 1828〜1860, 1880〜1942 | `m_mcpMethods` `m_mcpBridge` `m_mcpFinalShot` `m_mcpPerceive` `m_mcpGitJob` `m_mcpLoadReply` `m_mcpIdempotency` `m_mcpUndoRequests` `m_mcpCameraOverride` | McpDeferred.h / McpMeta.h / McpUndoTrack.h |
| **Loading / Scene 切替** | 1183〜1248, 1662〜1830 | `m_sceneLoadJob` `m_scenePreloadJob` `m_scenePreloadProgress` `m_sceneGeneration` `m_pendingScenePreloads` | SceneLoadPipeline.h / TextureLoader.h(SceneAssetRef) |
| **Project / Git / Build** | 1170〜1182, 1293〜1392, 1537〜1660 | `m_projectInfo` `m_gitAvailable` `m_gitBranchCache` `m_gitOpDone` `m_buildJob` `m_whatsNew*` | project/Project.h / GitStatusService.h |
| **Lighting(クラスタ / デカール / クッキー / IBL)** | 2277〜2360 | `m_clusteredLighting` `m_decalAtlasTex` `m_lightCookies` `m_iblCache` | ClusteredLightCulling.h / DecalSystem.h / LightCookieSystem.h / IblSetCache.h |
| **Shadow(CSM / スポット・ポイント / コンタクト)** | 1453〜1540, 2131 | `m_shadowMap` `m_shadowDsvHeap` `m_spotShadowMap` `m_contactShadowPass` | 前方宣言中心 |
| **PostFx(TAA / Upscaler / SSAO / SSR / SSGI / Hi-Z / Bloom ほか)** | 1943〜1957, 2135〜2200 | `m_taaPass` `m_upscaler` `m_ssaoPass` `m_hiZPass` `m_occlusionCull` `m_postW/H` | 前方宣言(unique_ptr)。dtor は Application.cpp |
| **RT / GI(DXR / TLAS / DDGI / PathTracer / Atmosphere)** | 1957〜1985, 2193〜2260 | `m_dxrEnabled` `m_rtScene` `m_rtReflection` `m_ddgi` `m_ptHost` `m_atmo` | 前方宣言(PtHost / AtmoHost は不透明) |
| **Terrain / Foliage / Water / VG / Probe / GpuInstance** | 1985〜2130 | `m_vg` `m_foliage` `m_water` `m_reflProbes` `m_gpuInst` | VgGpuTypes.h / ApplicationGpuInstance.h(値) |
| 透明 / 発光 instancing / 深度 MASK / 描画リスト | 1392〜1460, 2360〜2530 | `m_drawItems` `m_drawBatches` `m_instanceBuffer` `m_instanceMapped` | DrawItem.h(値) |
| 解像度(Q2 / #16) | 988〜1040, 2254〜2276 | `m_viewSizeW/H` `m_renderScale*` | 小さい |
| Play / PlaySession / 一時停止 / 決定論キャプチャ | 1860〜1880 | `m_playSession` `m_deterministicCapture` | PlaySession.h(値) / ActionMap.h(値) |
| Perf / GpuTimer | 804〜990 | `m_gpuTimer` `m_perfTotalFrames` | 小さい |
| Hardware / Network / Audio / Script / AI | 前方宣言群 | `m_hardware` `m_hwFlash` `m_networkSystem` `m_audioSystem` `m_scriptEngine` `m_aiSystem` | HwConfig.h(軽量) |
| Settings 永続化 | 2529〜 | (節見出しのみ。メンバは各所) | — |

★上の行範囲は近似。R4 の着手時に、その時点の Application.h から機械的に(節見出しで)切り直す。

## 3. サブシステムの形

- 各サブシステムは `src/core/sub/<Name>State.h`(状態 struct。**そのサブシステム専用の include を持つ**)と、必要なら `<Name>.cpp`(ロジックの受け皿)。
- Application.h には `struct XxxState;`(前方宣言)と `std::unique_ptr<XxxState, XxxStateDeleter> m_xxx;` だけ。deleter か Application の dtor を `.cpp` で定義(既存の `FeatureRegistryDeleter` と同じ作法)。
  → サブシステム内のメンバを足しても、Application.h は変わらない。変わるのは `XxxState.h` を include する TU だけ。
- 参照は `app.m_xxx->foo`(今は `m_foo`)。メンバ関数の本体は **移動せず**、`m_foo` → `m_xxx->foo` の機械置換 + ctor での確保(`make_unique<XxxState>()`)。ロジックの意味は変えない。
- 初期化順・破棄順: 値メンバの宣言順 = 破棄の逆順に依存している箇所(GPU リソースの解放順)がある。unique_ptr へ移すときは、`Application::~Application` / `Shutdown` で元の逆順に `reset()` を並べて保つ。
- 並行レーンがメンバを足している間は触れない。**移すのは「統合後に凍結したメンバ」だけ**。1 サブシステムずつ、移動前後でビルドとテスト(`golden_core` を含む)が一致することを確認する。
- 優先順(再コンパイルの重さと値メンバの完全型要求が大きい順): ① Mcp 状態(McpDeferred / McpUndoTrack / McpMeta) ② Loading(SceneLoadPipeline) ③ Lighting(Cluster / Decal / Cookie / IBL) ④ Project / Git ⑤ GpuInstance / VG ⑥ PlaySession / ActionMap。

## 4. MCP ディスパッチ 34 ファイルが使う面

`src/core/mcp/ApplicationMcp*.cpp`(+ `.inc` 2 本)。全ファイルの `m_` 使用を数えた(合計 183 種類のメンバ名)。

### 4.1 ほぼ全ファイルが使う共通の面
| メンバ | 出現数 | 使われ方 |
|---|---|---|
| `m_scene` | 373 | シーン / registry の読み書き(ほぼ全ファイル) |
| `m_editorCtx` | 274 | 選択・Undo・通知・パネル状態 |
| `m_mcpFinalShot` | 91 | スクリーンショット系の状態(Mcp / Editor / ImGui) |
| `m_camera` | 84 | カメラ(Asset / Perceive / LaneA / LaneB) |
| `m_hardware` | 70 | Hardware 専用(他は使わない) |
| `m_projectInfo` | 62 | Git / GitOps 専用 |
| `m_engineMode` / `m_isGameMode` | 50 / 22 | Play / Editor の判定 |
| `m_mcpBridge` | 37 | 遅延応答の送り返し |
| `m_sceneGeneration` | 27 | シーン世代(Entity / Terrain / Undo / Validate) |

→ **共通の面 = scene / editorCtx / camera / engineMode / sceneGeneration / mcpBridge の 6 つ**。ここだけを `McpContext`(参照の束。`Scene&` `EditorContext&` `Camera&` `EngineMode` `u64 sceneGeneration` `McpBridge*`)として見せれば、残りは各テーマ専用。

### 4.2 テーマ別(ファイル → 主に使うグループ)
| ファイル | 主な使用 |
|---|---|
| Mcp / McpAsset / McpEditor / McpEditorUi / McpEntity / McpImGui | scene・editorCtx・mcpFinalShot・camera・sceneRT・window・imguiManager・shaderManager |
| McpRender / McpLaneB | scene・ddgi・upscaler・volumetricFogPass・taaPass・postW/H(PostFx と RT/GI) |
| McpLaneA | editorCtx・scene・engineMode・graphicsDevice(AppAccess 経由が多い: 41 箇所) |
| McpLaneC | backendExt・srvHeap・deterministicCapture・swapChain(AppAccess 18 箇所) |
| McpGit / McpGitOps | projectInfo・mcpGitJob・gitOpRunning(Project / Git のサブシステム) |
| McpHardware | hardware・hwFlash・hwReads・hwToolchain(Hardware だけ) |
| McpPerceive | camera・mcpPerceive・drawItems・perceptionPass |
| McpTooling | editorCtx・networkSystem・scriptEngine |
| McpUndo | editorCtx・mcpBridge・mcpUndoRequests |
| McpMatGraph | graphMaterials・materialAssetManager |
| McpManifest | mcpMethods・mcpManifestHash・ddgi(マニフェスト生成) |
| McpTerrain / McpFoliage / McpInstanceGroup / McpNav / McpLighting / McpWater / McpReflectionProbe / McpAi / McpAudio / McpSequence / McpValidate / McpSceneBackup | scene が中心。各々 1〜3 個の専用メンバ(`m_audioSystem` `m_aiSystem` `m_sequencer` `m_reflProbes` `m_gpuInst` など) |
| McpLaneD / McpPathTracer | ほぼ使わない(AppAccess 経由 / 専用) |

→ MCP の 34 ファイルのうち **約 20 ファイルは scene + editorCtx だけ**で書ける。残りは専用サブシステム 1 個。
Application の全面を見せる必要はなく、「`McpContext` + 専用サブシステムの参照」を渡す形にできる。

### 4.3 移行の形(R4 後半)
1. `McpContext`(共通 6 参照)を作る。ハンドラ登録の関数は `void RegisterXxxMcp(McpRegistry&, McpContext&)` の自由関数にする(今は `Application::RegisterMcpXxxMethods()` というメンバ関数で、Application.h に宣言が 30 本以上ある)。
2. `Application.h` から `RegisterMcp*Methods()` の宣言を全部消し、`EnsureMcpMethodTable()` 1 つにする。登録関数の一覧は `core/mcp/McpRegisterList.inc`(レーンのアンカー形式 `==== lane-X begin ====`)へ。
   → 新しい MCP method のグループを足すときに Application.h を触らない。
3. ハンドラ本体の `m_foo` は、(a) 共通 6 つ → `ctx.scene` など、(b) 専用 → そのサブシステム struct の参照、へ機械置換。
4. AppAccess の static 関数は、対応するサブシステムの公開メソッドへ段階的に移す(AppAccess は互換用に残す)。

## 5. 足し口の形(新機能を足すときに Application.h を触らない)

| 足したいもの | 今 | R4 後 |
|---|---|---|
| 新しい状態(メンバ) | Application.h へ `m_xxx` を足す(全 TU 再コンパイル) | 該当サブシステムの `XxxState.h` へ足す(それを include する TU だけ)。新サブシステムなら `Subsystems.inc`(下)へ 1 行 |
| 新しい MCP method グループ | Application.h へ `RegisterMcpXxxMethods()` を宣言 + `EnsureMcpMethodTable()` へ 1 行 | `McpRegisterList.inc` へ 1 行 + `ApplicationMcpXxx.cpp` を足す。Application.h は変わらない |
| private に触る関数 | `AppAccess.h` のレーンのブロックへ static を宣言(include は使う TU のみ) | 変わらない(これが先行例) |
| 新しい描画パス | Application.h へ unique_ptr + 前方宣言 + include | `FeatureList.inc`(既存)/ `RenderStageHooks` へ登録。パスの状態は自分のヘッダに閉じる |

サブシステム登録の形(案):

```cpp
// core/sub/Subsystems.inc  (アンカー形式。レーンはここへ 1 行足す)
// SUBSYSTEM(Name, StateType, "core/sub/NameState.h")
SUBSYSTEM(Loading,  LoadingState,  "core/sub/LoadingState.h")
SUBSYSTEM(Lighting, LightingState, "core/sub/LightingState.h")
```

- Application.h は `struct SubsystemSet;`(不透明)と `std::unique_ptr<SubsystemSet, SubsystemSetDeleter> m_sub;` の 1 個だけ持つ。
- `SubsystemSet` の定義(`core/sub/SubsystemSet.h`)は `Subsystems.inc` を展開して各 State を値メンバで持つ。これを include するのは使う TU だけ。
- 取り出しは `app.Sub<LightingState>()`(テンプレートの特殊化は `SubsystemSet.h` 側)。Application.h は何も変わらない。

## 6. リスクと順序

- **ヘッダの巨大さそのものより「メンバを足すたびに全 TU が建て直る」ことが問題**。R4 は削減量(include の本数)でなく、足し口を作ることが成果。測るのは「Application.h に 1 メンバ足したときの増分ビルド時間」(R0 の代表ケースの 2 番)。
- `sizeof(Application)` が TU ごとに食い違う事故(`#deps 0`、CLAUDE.md の記述)が起きる構造は変わらない。R4 は各段で `#deps 0` の検査を必須にする。
- 値メンバ → unique_ptr は、コンストラクタ・デストラクタ・移動禁止の扱いを変える。`Application` が非コピー / 非ムーブである前提を保つ。
- GPU リソースの破棄順。`Shutdown()` の明示 reset の順序を移動前後で同じにする(移動前に順序を表にして残す)。
- テスト: 各サブシステムの移動ごとに、関連ターゲットのビルド + `golden_core` + UI テスト(離席中のみ)。全テストは R4 の終わりに 1 回。
- 並行レーンとの衝突: R4 はメンバの宣言行を大量に動かす。統合後に凍結しても、後から来るブランチは大きく衝突する。**移動の対応表(`docs/REFACTOR_MAP.md` に R4 の節を足す)を同じコミットで更新**し、後続レーンは「追加分を移動先へ寄せる」。
