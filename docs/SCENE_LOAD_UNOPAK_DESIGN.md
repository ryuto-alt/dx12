# シーン切替の高速化・止まらないロード演出・JSON 廃止・.unopak 設計書（r2）

- 2026-12-14 作成。r2 ではコード照合レビューの 29 件を反映した。
- 起点は統合後の `feature/ml-integrate`。着手時にリポジトリの `docs/SCENE_LOAD_UNOPAK_DESIGN.md` としてコミットする。
- 行番号は ml-integrate 時点の `src/` からの相対。

---

## 0. 目的

1. シーン切替で画面が固まらないようにし、切替そのものも速くする。
2. ロード演出をしっかり付ける。演出は読み込みの重さに関係なく、毎フレーム動き続ける。
3. 配布物とエンジン内部から JSON をなくす。
4. `.pak` を `.unopak` に改名して改善し、ビルド出力を最小限にする（`.bat` は廃止する）。
5. MCP をすべての変更に合わせて強化し、dx12-mcp にも反映する。
6. 全部が終わったら、エンジンのリリースを出す。

## 1. 決定事項（2026-12-14 のヒアリング。すべて推奨案）

| # | 項目 | 決定 |
|---|---|---|
| D1 | JSON の範囲 | 編集用の正本（シーン・プレハブ・各アセット）はテキストのまま残し、ビルド時にバイナリへ変換して `.unopak` に入れる。エンジン内部の受け渡し（Undo・Play の復元・コピペ・複製・プレハブの差分）もバイナリにする。MCP の JSON-RPC・GitHub API・MCP クライアント設定は対象外。 |
| D2 | プレイヤー側のファイル | 設定・キー割り当て・セーブを全部バイナリにする。保存先は `%LOCALAPPDATA%`（exe の隣には置かない）。旧形式は自動で移行する。 |
| D3 | 「非同期」の意味 | ロード演出が止まらないこと。演出は専用スレッドで描き、読み込み本体も裏のスレッドに移す。アニメ全般の並列化は範囲外。 |
| D4 | ロード演出 | 既定は Graphite Gauge のダイヤル型ゲージと進捗。ゲームごとに背景画像・色・文言・フェードを設定でき、自作もできる。 |
| D5 | `.unopak` | 安全性・堅牢性と読み込み速度を改善する。パッチ／DLC と zstd は今回やらない。 |
| D6 | 出力フォルダ | 最小限にする：`<ゲーム名>.exe`・`game.unopak`・`D3D12/`・`licenses/`。`.bat` を廃止し、開発機の設定が混ざる問題も直す。 |
| D7 | MidnightLive | 配布スクリプトと説明文を合わせて直し、切替を実測する。配布ビルドは作らない。 |
| D8 | 完了 | 新ブランチで実装・レビュー・実機確認をしたら origin へ push し、dx12-mcp にも反映する。 |
| D9 | MCP | 既存ツールを新仕様に合わせる。加えて (a) 切替の計測 (b) ロード演出の設定と確認 (c) `.unopak` とビルドの検査 を作る。 |
| D10 | リリース | 全部が終わったら出す。版番号、プレリリースか Latest か、master へのマージは、公開直前で止めて確認する。 |

`docs/SCENE_FORMAT_DESIGN.md` §1 のうち、「実行用バイナリは後段」と「Play のスナップショットは JSON のまま」は D1 で上書きする。「正本はテキスト」は変えない。

## 2. 現状の問題（調査結果）

| # | 問題 | 根拠 |
|---|---|---|
| P1 | 段階ロードの 6ms 予算は、アセット 1 件を処理し終えた後にしか確認しない。FBX 1 個に 3.1 秒、BC7 1 枚に数秒かかった例がある。 | `core/ApplicationScene.cpp:1237-1246`、`resource/ModelSceneCache.h:7` |
| P2 | 構築（再パース・全エンティティ生成・Lua 作り直しと OnStart・物理作り直し・メッシュコライダー）が 1 フレームに全部入っている。 | `ApplicationScene.cpp:643-753` |
| P3 | 環境マップが同じでも、切替のたびに IBL を焼き直す。その前後で WaitIdle を 2 回する。 | `ApplicationScene.cpp:749-750`、`ApplicationRender.cpp:2975-2987` |
| P4 | 配布ゲームではモデルのキャッシュが無効。初めて読むモデルは Assimp と meshopt をメインで実行する。 | `ModelSceneCache.cpp:55`、`renderer/Mesh.cpp:177-233` |
| P5 | pak の中のシーンは、ディスク上のサイズによる「大きいシーン」判定が効かない。 | `ApplicationScene.cpp:1178-1182` |
| P6 | ランタイムの切替では、PSO の事前生成が動かない。shadingRevision が違うと、WaitIdle してから PSO を作り直す。 | `ApplicationPipeline.cpp:1178,1219-1249,2149` |
| P7 | 汎用のジョブシステムが無い。読み込みの重い処理がすべてメインスレッドで動く。 | — |
| P8 | ロード画面はメインスレッドの ImGui で描くので、重いフレームでは一緒に止まる。 | `ApplicationScene.cpp:1368-1406` |
| P9 | Info ログのたびに、ファイルへ同期フラッシュする。 | `core/Logger.cpp:106` |
| P10 | 用途が Unknown のテクスチャは、初回に毎回 CPU でミップを作る。 | `TextureLoader.cpp:1212-1254` |
| P11 | pak について：AAD が無く TOC も未認証、鍵が全ゲーム共通、読むたびに暗号の準備をやり直す、書き込みが原子的でない、16B 境界、重複を除去しない、版は完全一致のみ、ファイル名がハードコード。 | `core/vfs/*` |
| P12 | 出力フォルダ：`.bat`、DLL 13 個以上、開発機の `settings.json`、コピー失敗を無視している。 | `ApplicationBuild.cpp:93-121,189-203,655-663` |
| P13 | 切替の途中で WaitIdle が通りうる場所が IBL と PSO のほかにもある。 | `ApplicationCameraRt.cpp:19`、`ApplicationClouds.cpp:66,123`、`ApplicationPipeline.cpp:767,786,1178,1236`、`ApplicationLazyFeatures.cpp:317`、`ApplicationRender.cpp:2971`（SyncLightCookies） |

**再利用する既存の部品**（r2 で追加。重複して作らない）

| 部品 | 場所 | 使い道 |
|---|---|---|
| `SplashPresenter`（DComp、専用スレッド） | `core/SplashPresenter.h:32-80` | ロード演出の描画器 |
| `SplashGaugeRenderer` / `SplashGaugeMotion` / `SplashGaugeTokens`（D2D/DWrite の Graphite Gauge） | 同名のヘッダー | ゲージ |
| `SplashProgress`（重み付きの進捗） | `core/SplashProgress.h` | 進捗の集計 |
| `SummarizePresentIntervals` / `JudgeInterval` | `SplashPresenter.h:136-209` | A1 の判定 |
| `LoadMark`（所有窓） | `core/LoadMark.h` | 重ね窓の作り方の手本 |
| `SceneTransition`（28 種類、`TransitionCurtain.hlsli`） | `SceneTransition.h:20-55` | 閉じる・開くの画面遷移 |
| `OffscreenPresenter` | — | MCP で演出を撮影する |
| `CommandQueue::WaitIdleCount()` | `CommandQueue.h:33-34` | A4 の計測 |
| `LoadProfile` / `LoadTimings`（loadprof） | `LoadProfile.h` | 切替の計測 |
| `AtomicFile` | `AtomicFile.h` | セーブ・設定・pak の原子的な書き込み |
| `LuaJson` の Hooks（循環検出・関数除外） | `scripting/LuaJson.*` | セーブの符号化 |
| `MeshShapeStore` | `physics/` | メッシュ形状のキャッシュ |

## 3. 全体の構成

```
 Lua / Trigger / Editor ─→ SceneLoadPipeline（メイン、状態機械）
                              S0 受付。閉じる遷移（既存28種、メインがライブで描く）
                              S1 覆い切ったら LoadingOverlay を表示 → 旧シーンを破棄 → Loading 状態
                              S2 準備（ワーカー: unopak → .unoscene / Prepare* でアセット）
                              S3 登録（メイン: Commit* を 1 フレーム 4ms 予算で、UploadRing へ）
                              S4 構築（メイン: エンティティを m_scene へチャンク単位で生成）
                              S5 仕上げ（IBL・PSO 先作り・物理・Lua OnStart）
                              S6 最初のフレームを描いたら LoadingOverlay を消し、開く遷移へ
 JobSystem（ワーカー、優先度つき）           LoadingOverlay（専用スレッド・重ね窓・D2D/DComp）
                                             メインは Present を毎フレーム続ける（裏は暗幕）
```

要点：**メインのスワップチェーンには一切手を出さない。** 演出はゲーム窓の上に重ねた別の窓に、別のスレッドで描く。メインはロード中も、軽いフレーム（暗幕だけ）を Present し続ける。

## 4. シーン切替の高速化

### 4.1 JobSystem（新規 `src/core/jobs/`）
- **ワーカー数**：`論理コア数 - 2`（最低 2）。
- **優先度**：`Critical`（いま待っている読み込み）・`Normal`・`Background`（先読み・PSO）。
- **API**：`jobs::Submit(fn, prio) -> JobHandle<T>`、`Then`、`WhenAll`、`IsDone()`。メインはポーリングし、ブロックしない。
- **例外**：ジョブの例外は JobHandle に入れて、メインで受け取る（ワーカーの外へ投げない）。
- **ユーザー操作中**：Background は最大 1 本にする（SlotLock の離席判定）。
- **作り直し**：`AssetPrewarmer` と `AssetPrefetch` を JobSystem の上に載せ直す。
- **テスト**：`jobs_test`（順序・取り消し・例外の伝播・終了時の join）。

### 4.2 読み込みの二段化：Prepare（ワーカー）／Commit（メイン）（P1・P4・P7・P10）
- 今は `ModelLoader::LoadFromFile(…, cmdList, ResourceManager&)`（`ModelLoader.h:157-161`）と `GetOrLoadTexture(…, cmdList)`（`ResourceManager.h:74-84`）が、CPU 処理と GPU 登録を 1 回の呼び出しで行っている。これを 2 段に分ける。
  - `PrepareTexture(path) -> PreparedTexture`／`PrepareModel(path) -> PreparedModel`：ワーカーで動く。読み出し・復号・展開・デコード・ミップ・BC・Assimp・接線・meshopt・Jolt の形状まで。**GPU、SRV、ResourceManager のキャッシュには触らない。**
  - `CommitTexture/CommitModel(prepared, cmdList)`：メインで動く。SRV の確保（`DescriptorHeap::AllocateIndex` はロック無し）、キャッシュへの登録、`UploadRing` への投入。
- **既存 API との関係**：既存の `GetOrLoad*` は「Prepare → Commit を同期で呼ぶ」薄い包みとして残す。互換を保ち、エディタの他の経路はそのまま動く。
- **ResourceManager**：`m_pendingUploads` と `m_pendingMeshUploads` を触るのはメインだけにする。ワーカーの結果は lock-free のキューでメインへ返す。
- **BC 圧縮の並列度**：BC 圧縮は `TEX_COMPRESS_PARALLEL`（全コア）を使っている。ジョブの中ではこれを外し、BC 圧縮は専用の Background 1 本に流す（スレッド数の爆発を防ぐ）。
- **UploadRing の詰まり**（64MB、溢れると専用 staging を作る。`UploadRing.h:83-85`）：Commit 側に上限を設ける。上限を超えたら次のフレームへ回す。
- **メッシュの VB/IB**：バッファごとの UPLOAD コミット（`graphics/Buffer.cpp:20-30`）をやめ、UploadRing の部分割り当てにする。
- **配布ゲーム**：§6.3 の `.unomesh` を読むので、Assimp も LOD 生成も走らない。
- **Unknown のテクスチャ**：クック時に「RGBA8 のまま、ミップだけ焼く」。BC にするのは `*.import.json` で指定したものだけにする（A5 のビット一致を守る）。

### 4.3 構築の分割（P2）。差し替え方式はとらない
- 生ポインタとシグナルが多い（`ScriptEngine.h:401,445`、`AiSystem.h:184`、`SequencerHost.h:290`、`UndoSystem.h:77`、`Entity.h:87`、`GuidIndex.cpp:44-46`）。また新旧を同時に持つと VRAM と Jolt のボディ数が倍になる。このため「準備用のレジストリに作って入れ替える」方式はとらない。
- **流れ**：
  - S1 で古いシーンを破棄する（今と同じ順序）。
  - S4 で `m_scene` に直接、チャンク単位（1 フレーム 4ms）で生成する。
  - その間は **Loading 状態** にして、Lua・物理・アニメ・AI・ネット・シーケンサーの Update と、シーンの描画を止める（暗幕だけ描く）。
- **`m_currentSceneRel`**：S6 で初めて設定する（ネットの SceneReady 判定が見ている。`NetworkSystem.cpp:374-388`）。
- **Lua**：
  - まずコンパイルの時間を実測する。
  - 効果があれば、バイトコードのキャッシュを**メモリ上だけ**に持つ（サンドボックスは `load` をテキストに限っている。`ScriptEngine.cpp:466`）。ディスクや pak のバイトコードは読まない。
  - `OnStart` は S5 で呼ぶ。
- **物理**：
  - まず `Shutdown`/`Initialize` の時間を実測する。
  - 重ければ `ResetWorld()` を作る。スレッドプールと一時メモリは残し、`prevBody`・`bodySig`・`trackList`・`contactCount`・`characters`（`PhysicsSystem.cpp:300-356`）を全部空にし、Lua から変えた重力なども既定値に戻す（`:443-448`）。
  - メッシュ形状は `MeshShapeStore` のキャッシュを使う。キャッシュが無いものは Prepare 段で作る。
- **ml-integrate との関係**：既存の L1 の順序変更と、ml-integrate の「開始シーンの先読み」「PSO 並列」は、統合後のコードを読んでから合わせる（§14）。

### 4.4 IBL・PSO・WaitIdle（P3・P6・P13）
- **IBL**：
  - パスが変わったときだけ焼き直す（`clear()` をやめる）。
  - 焼いた IBL は、パスとパラメータのハッシュをキーにして、最大 3 セットを VRAM に保持する（LRU）。
  - 焼き直しは **Direct キューのまま**行う（Compute キューはエンジンに無い）。空いているセットに焼き、フェンスで完了を判定する。古いセットは DeferredRelease で解放する。WaitIdle は使わない。
  - HDR/EXR のデコードとハッシュはジョブで行う。
- **PSO**：
  - クック時に、そのシーンが「使う機能の一覧」（スキンの有無、アルファ、水、地形、デカール、パーティクルの種類など）を `.unoscene` に入れる。PSO のキーは実行時の条件（出力形式・品質・DLSS・shadingRevision）と組み合わせて実行時に作る。
  - PSO の先作り専用の世代番号 `m_psoPrewarmGeneration` を新設する。`m_sceneGeneration` は MCP の STALE_SCENE 検出に使われているので、ランタイムの切替では進めない（`ApplicationScene.cpp:1313`、`ApplicationPipeline.cpp:2149-2170`）。
  - shadingRevision やシャドウ設定による PSO の作り直しは、WaitIdle ではなく遅延解放にする。DeferredRelease を `IUnknown` も預かれるように広げ、フェンスで判定する（`DeferredRelease.h:41`）。
- **WaitIdle 全般**：段 0 で「ロード区間の中で `WaitIdle` が呼ばれたら呼び出し元をログに出す」計測を入れる（`WaitIdleCount()` を使う）。見つかった呼び出し元（P13）は、それぞれフェンスと遅延解放に置き換える。リサイズ（`Application.cpp:1819`）は、ロード中なら S6 まで遅らせる。

### 4.5 細かい修正（P5・P9）
- **`vfs::Size()`**：新設する（今は無い）。シーンの同期経路は「参照 0 件の空シーン」だけにする。
- **Logger**：
  - `flush_on(warn)` と spdlog の `flush_every(1s)` に変える。
  - クラッシュハンドラーでは spdlog を flush しない（ロックを持ったまま落ちているとデッドロックする）。代わりに、ロックの要らない既存のリングバッファを書き出す。
  - 読み込みの 1 件ごとのログは Debug に下げ、要約を 1 行だけ出す。
- **`OutputDebugStringA`**：`IsDebuggerPresent()` のときだけ呼ぶ。
- **音声**：シーンが参照するクリップを S2 でデコードする。

### 4.6 先読み（Lua）
- `preloadSceneAsync` を、S2（Prepare）だけを走らせる形に作り直す。Commit は本番の切替のときに行う。
- `scene.preload(path)`、`scene.isPreloaded(path)`、`scene.cancelPreload(path)` を足す。既存の名前は残す。
- `sceneflow` の「次に行きうるシーン」を、Background 優先度で自動的に先読みする（設定で切れる）。
- 先読みの結果はメモリの上限を設けた LRU に置き、上限を超えたら古いものから捨てる。

### 4.7 ロード中のメインスレッドの決まり（r2 で追加）
- Loading 状態の間に来た `loadScene` は「最後の 1 件だけ残す」（今のロードが終わったら続けて行う）。
- 窓を閉じた場合：ジョブを取り消し → LoadingOverlay を止める → 通常の終了処理。
- LoadingOverlay の描画スレッドで例外やデバイスの消失が起きた場合：重ね窓だけを閉じ、メインに通知する。読み込みはそのまま続け、暗幕のまま切り替える。プロセスは落とさない。
- メインはロード中もメッセージポンプと入力を回し、軽いフレームを Present し続ける。

## 5. 止まらないロード演出

### 5.1 LoadingOverlay（新規 `src/core/loading/`、既存の部品を流用）
- **窓**：ゲーム窓の上に、所有窓（`LoadMark` と同じ作り）を重ねる。エディタでは、ゲームビューの矩形にだけ重ねる。
- **描画**：既存の `SplashPresenter`（DComp・専用スレッド）と、D2D/DWrite の描画器で描く。
  - ゲージは `SplashGaugeRenderer`。
  - キーアートは WIC の画像と D2D。
  - 文字は DWrite（ImGui のフォントは使わない）。
- **メインのスワップチェーン・キュー・ImGui・DeferredRelease には触らない。** これらは別スレッドから触れない作りになっている（`CommandQueue.cpp:62-79`、`SwapChain.cpp:32-73`）。
- **クロスフェード**：重ね窓の不透明度で行う。S1 では、覆い切った遷移の最後の絵を重ね窓に取り込んでから出し、S6 では新シーンの最初のフレームが Present されたことを確かめてから不透明度を下げる。
- **進捗**：各段が `ILoadProgress`（段 A で口を決める）に報告し、`SplashProgress` で重み付けして集計する。表示は単調増加で、イージングをかける。
- **表示のしかた**：
  - 読み込みが 150ms 未満で終わるときは重ね窓を出さず、遷移だけにする（ちらつきを防ぐ）。
  - 最短表示時間はゲームごとに決められる（既定は 0ms）。
- **撮影**：MCP 用に、同じ描画器を `OffscreenPresenter` で画像に描ける口を作る。

### 5.2 演出の種類と設定
- **流れ**：「閉じる」「開く」は既存の `SceneTransition` の 28 種類を、メインがライブのシーンに重ねて描く。LoadingOverlay は「覆い切っている間」だけを受け持つ。今の `SetHold` の流れ（`Application.cpp:1855-1859`）と、Lua の `fadeToScene` / `sceneTransition` の互換は保つ。
- **設定ファイル**：`assets/loading.json`（正本）。クック時にバイナリにする。エディタではプロジェクト設定の「ロード画面」欄で編集する。
- **`style` の種類**：
  - `gauge`（既定）：Graphite Gauge のダイヤル、進捗 %、図番風の文言。
  - `keyart`：全面の絵と、下部の進捗バー。`splash.json` の image を既定値として使う。
  - `minimal`：暗幕の上に小さな回転マーク。
  - `custom`：画像・文字・ゲージに簡単なキーフレーム（位置・拡大・不透明度・回転、イージング）を付けたもの。`.uianim` は使わない。
- **共通の項目**：背景画像（複数ならランダム）、アクセント色、文言、ヒントの文章の一覧、閉じる／開くの遷移の種類（28 種類から）と時間、最短表示時間。
- **シーンごとの上書き**：`scene.load(path, { loading = "keyart", image = "ui/chapter2.png", transition = "..." })`。Trigger の `FadeToScene` にも同じ引数を足す。

## 6. JSON の廃止（クックと内部のバイナリ化）

### 6.1 シリアライザの抽象化
- `ComponentSerializer` と `RuntimeComponentRegistry` のシグネチャを `Archive&` に変える（`include/engine/ecs/ComponentRegistry.h:25`、`scene/ComponentSerializerRegistry.h:12`）。
  - `JsonArchive`：正本用。今の出力とビット一致させる。
  - `BinaryArchive`：クック済み・内部用。
- `MakeReflectedInfo<T>`（33 型）は、両方の Archive に対応させる。
- 手書きの分岐（`SceneSerializer.cpp:619-1170`）は、リフレクションへ移すか、Archive 版を書く。
- X マクロ（`DX12E_POST_FIELDS` など）には、Archive 版の展開を 1 つ足す。

### 6.2 クック済みシーン `.unoscene`
- **ヘッダ**：magic `UNOS`、版、最小の読み手の版、依存のハッシュ。
- **中身**：
  - 文字列テーブル
  - アセット参照テーブル（パスのハッシュとサイズ。S2 の先読みに使う）
  - 「使う機能の一覧」（§4.4）
  - エンティティ表（guid・親の index・名前）
  - コンポーネント種類ごとのチャンク（SoA）
- **依存のハッシュ**：正本と、そのシーンが読むプレハブ・分割保存のセル（`foo.parts/cell_*.json`）・`.inst`・既定値の表・シリアライザの版を、すべて合わせたハッシュ。
- **分割保存のシーン**：クック時に 1 つの `.unoscene` にまとめる。
- **エディタ**：同じ形式をキャッシュとして使う（`.dx12/cache/scenes/<依存のハッシュ>.unoscene`）。
- **古い版**：拒否して、再クックを求める（配布物は必ずビルド時に作る）。

### 6.3 そのほかのアセット
- **`.unomesh`**：`ModelData` / `CachedModel` をまるごと直列化する独自の形式。modelcache の assbin はボーンのあるモデルに対応していないので流用しない。
  - 中身：頂点、LOD、meshlet、マテリアルのスロット、スケルトン、アニメのクリップ、当たり判定用の CPU 頂点、埋め込みテクスチャの参照、メタ。
  - Assimp の後処理を通した結果をそのまま保存し、A5 のビット一致を守る。
- **UNOB 形式**：小さな JSON 系アセットを、共通の形式（magic `UNOB`、版、元の種類、型付きのバイナリの木）に変換する。各ローダーは `DataDoc` という読み口から読み、テキストとバイナリのどちらも受け付ける。
- **JSON 系の拡張子は登録制にする**。登録済み：`.json`（シーン・セル・sceneflow・splash・loading・network/hardware/scripting・input_bindings）、`.dxmat`、`.dxmg`、`.uvfx`、`.dxseq`、`.uianim`、`.spranim`、`.animfsm`、`.terrainlayers`、`.prefab`、`.inst` の jsonl、`*.import.json`、pak の `__manifest__`、`scene_defaults_v2.json`（埋め込み）。登録されていない JSON が assets にあればビルドを失敗させる（ゲーム側ツールの JSON は除外リストで明示する）。
- **論理パス**：pak の TOC のキーは今の論理パス（例：`scenes/x.json`）のままにする。Lua・sceneflow・Trigger のパス指定は変えない。中身の種類は、先頭の magic で判別する。

### 6.4 エンジン内部の受け渡し
- **Play/Stop のスナップショット、Undo（`UndoSystem.cpp` の 7 箇所、`McpUndoTrack.cpp`）、コピペ・複製・`SwapEntityModel`**：`BinaryArchive` にする。
  - エンティティ ID の保持（`preserveEntityIds`、`SceneSerializer.cpp:2543,2651`）と、読めなかったモデルのデータの書き戻し（`MissingModel`）を保つ。A6 の検査に入れる。
- **プレハブの差分・Apply・Revert**（`SceneSerializer.cpp:4616,4701`）：リフレクションのプロパティパスの差分にする。
- **対象外**：git のマージドライバー（`SceneMerge`・`SceneDiff`）、`RewriteAssetPathRefsInFiles`、MCP の通信、診断の出力。どれも正本や外部を扱う道具なので残す。

## 7. プレイヤー側のファイル（D2）

- **保存先**：今と同じ `%LOCALAPPDATA%\<タイトル>\`（`UserData.cpp:47-75`）。会社名の階層は足さない（フォルダの移行が要らないように）。
  - 中身：`settings.bin`、`input.bin`、`saves\<slot>.sav`、ログ（今のまま）。
- **既定値**：pak の中に入れる。
  - プロジェクトの `settings.json` からは、許可リストのキー（`video_*`・音量・`scene_transition_*` など。段 0 で一覧を決める）だけを取り出してクックする。エディタ用のキーは入らない。
- **セーブの形式**：magic `UNSV`、版、本文、HMAC-SHA256。
  - 本文は Lua の値の型付きバイナリ。`LuaJson` の Hooks（循環の検出・関数の除外）を流用する。
  - HMAC の鍵は §8.1 のゲームごとの秘密から導く。
  - 改ざんを見つけたら読み込みを拒否し、Lua にエラーを返す。
  - 書き込みは `AtomicFile` で行う。
- **移行**：初回に、旧 `.sav`（JSON）、exe の隣の `settings.json`、`input_bindings.json` を読んで、新形式で保存する。旧ファイルは `*.migrated` に改名して残す。
- **Lua API**（`save.*`・`savePersist`）の見た目は変えない。

## 8. `.unopak`（D5・D6）

### 8.1 形式 v2
- **名前**：`game.unopak`。定数 `kPakFileName` を置き、ハードコードをすべて置き換える。
- **ヘッダ**：
  - magic `UNOP`
  - `formatVersion=2`、`minReaderVersion`、flags
  - pak ごとの salt（32B）
  - **ファイル全体の長さ**、blob 領域の長さ
  - TOC の位置・長さ・nonce・tag
- **ゲームごとの秘密**：コピーした exe の予約領域（32B、リソースかセクション）に、ビルド時にゲームごとの乱数を書き込む。
  - 鍵は HKDF(エンジンの埋め込み秘密 ‖ ゲームの秘密, salt) で導く。
  - HKDF は HMAC-SHA256 で RFC 5869 を自前で実装し、テストベクタで確かめる。
  - 別のゲームの exe では pak を開けない。
  - ただし鍵は exe から導けるので、強さは「難読化と改ざん検知」であり、本格的な DRM ではない。設計書と説明文にもそう書く。
- **TOC**：AES-256-GCM で暗号化・認証する。AAD は「ヘッダから TOC の nonce と tag の欄を除いた全体」。
  - 開くときにファイル全体の長さを照合するので、途中で切れたファイルは開いた時点で検出できる。
- **エントリ**：
  - AAD は「中身のハッシュ」。TOC の認証と重なるが害は無い。実行時に SHA-256 を検証し直すことはしない（遅くなるため）。
  - 中身の SHA-256 が同じエントリは、1 つの blob を共有する（重複除去）。
  - 1 エントリの上限は u64。
  - 0 バイトのファイルも入れる。
  - `AddBlob` の戻り値を検査する。
- **境界合わせ**：64KB 以上の blob は 4KB 境界に、それ未満は 16B 境界にする。
- **書き込みの順序**（テクスチャの焼き込みは、出来上がったゲームを走らせて行う。`ApplicationBuild.cpp:455-474,547`）：
  1. 一時フォルダに 1 回目の pak と exe を置き、そこで焼き込みを走らせる。
  2. 焼いた結果を含めて、最終の pak を 1 回で書く（`AtomicFile`：`.tmp` → `FlushFileBuffers` → `MoveFileExW`）。
  3. `OpenAppend` は廃止する。
  - 出力先のゲームが起動中で上書きできないときは、「ゲームを閉じてください」というエラーを出す。

### 8.2 読み込みの速度
- アルゴリズムは疑似ハンドル `BCRYPT_AES_GCM_ALG_HANDLE` を使う。鍵ハンドルと展開器は、スレッドごと・pak ごとにキャッシュする（今は毎回 Open している。`Crypto.cpp:38,104`、`Compression.cpp:51`）。
- `vfs::ReadAsync(path) -> JobHandle<Bytes>` と `vfs::Size()` を足す（担当は段 F。§12）。
- 起動時の先読み（`Vfs.cpp:190-268`）は ReadAsync の上に載せ直す。
- 列挙：列挙が要るフォルダ（BGM など）だけ、クック時に一覧表を入れる（`getBGMList` が空になる問題を直す）。

### 8.3 旧 `game.pak`
- 実行時は読まない。
- エディタのビルドは、前回の出力に旧 `game.pak` と `<製品名>.bat` があれば消す（`ApplicationBuild.cpp:630` の判定に旧名も含める）。

### 8.4 出力フォルダの最小化
- `.bat` の生成（`ApplicationBuild.cpp:655-663`）を消す。開発機の `settings.json` のコピーもやめる。
- **DLL を exe にまとめる**：段 0 でスパイクを行う。vcpkg の全面ビルドで重いので、ユーザーの離席中か夜間に低優先度で回す。
  - vcpkg の triplet を `x64-windows-static` にし、FetchContent（assimp など）の前で `CMAKE_MSVC_RUNTIME_LIBRARY` を全体に設定する。
  - 確かめること：
    - vcpkg の全再ビルドの時間
    - エディタ・テスト・Agility との相性
    - exe のサイズ
    - `directx-dxc` は DLL でしか提供されない（エディタだけが使う。GameRuntime は遅延ロード済み）
    - 静的にリンクしたライブラリのライセンス表記を `licenses/` に揃えること（`third_party/NOTICE`、FreeType など）
  - 駄目なときの代案：残る DLL を `D3D12/` に移し、`SetDefaultDllDirectories`・`AddDllDirectory`・遅延ロードで読む。
- **`dxil.dll`**：既存のコメントは「D3D12 が読む」としているが、推測にすぎない。スパイクで「無くても起動し、PSO が作れるか」を試す。必要なら `D3D12/` に置けるかを試す。
- **`nvngx_dlss.dll`**：DLSS を使うときだけ入れる。探索パスを `D3D12/` に向けられるかを試し、駄目なら exe の隣に置く。
- **目標**：`<ゲーム名>.exe`、`game.unopak`、`D3D12/`、`licenses/`。DLSS を使うときだけ DLL が 1 個増える。
- DLL が残る場合は、コピーに失敗したらビルドも失敗にする。

## 9. MCP（D9）

- manifest 類（`ApplicationMcpManifestData.inc`・`manifest.snapshot.json`・`schemaDrift.test.ts`・`tools/lua-defs/dx12e.lua`・`docs/MCP.md`）は**段 G だけが編集する**。各レーンはハンドラーだけを足す。

| ツール | 内容 |
|---|---|
| `scene_switch_profile`（新） | 引数：scene、mode（runtime / editor）、runs、cold／warm。戻り値：S0〜S6 の実時間と CPU 時間、IBL・PSO・Lua・物理、メインの最長フレーム、LoadingOverlay のフレーム間隔の p50/p99/最大と判定（`JudgeInterval`。背面の窓では RecordOnly）、ロード中の WaitIdle の回数と呼び出し元、重いアセットの上位 N 件、キャッシュの当たり外れ。 |
| `scene_preload`（新） | 先読みの開始・状態・取り消し。 |
| `loading_screen_get` / `loading_screen_set`（新） | `loading.json` の読み書き（検証つき）。 |
| `loading_screen_preview`（新） | 疑似ロード（時間を指定）を走らせ、`OffscreenPresenter` で撮った連続画像と、描画スレッドのフレーム間隔の統計を返す。 |
| `unopak_inspect`（新） | エントリ数、種類別のサイズ内訳、重複除去で減った量、圧縮率、改ざん検査（全エントリと TOC）、JSON の中身が 0 個であること（中身で判定）。 |
| `build_verify_output`（新） | 出力フォルダに想定外のもの（`.bat`、余計な DLL、`settings.json`、旧 `game.pak`）が無いか確かめる。 |
| `build_game`（更新） | 説明を新仕様に合わせる。戻り値に、クックの結果（失敗と理由）、出力の一覧、`unopak_inspect` の要約を足す。 |
| 既存の更新 | シーン・セーブ・設定に関わるツールの説明と引数を合わせる。 |
| 公開 | エンジンのブランチを push するときに、`tools/mcp-server/publish.ps1` で dx12-mcp に反映する。 |

## 10. MidnightLive（D7）

- 次のファイルを新しい出力に合わせる：`tools/package_build.mjs`、`tools/build_dist_v7.py`（`.bat` の書き直しと、サニタイズ済み settings の処理をやめる）、`build_dist.ps1`、`docs/PLAY.txt`、`tools/v7_dist_README.txt`、`README.md`。
- シーンの Python 生成はそのまま使う。
- 計測：
  - 配布しない一時フォルダ（このPC の `%TEMP%\uno-measure\`）にゲームをビルドし、GameRuntime で `v7_proto`・`midnight`・`main` の間の切替を測る。
  - 変更前と変更後で同じ道具（段 0 の計測）を使う。
  - 終わったら一時フォルダを消す。
- 作業場所：このPC の MidnightLive（統合エンジン用のコピーは fe3d3a71 セッションに確認する）。

## 11. 合格の基準

**計測の条件**
- **cold**：プロセスを起動した直後に行う初回の切替。OS のファイルキャッシュは消さない。この旨を記録に残す。
- **warm**：同じプロセスの中で、一度読んだシーンへ戻る切替。
- **窓**：窓は出さない（[[dx12-no-window-no-mouse]]）。サブPCは 2026-12-14 から学校用になったので使えない。A1 は、背面の窓でも取れる値（描画スレッドの合成クロックの間隔と、Present の呼び出し間隔）で判定する。`JudgeInterval` が RecordOnly を返したときも、この 2 つで合否を決める。目で見る最終確認は、リリース前にユーザーに 1 回だけお願いする（そのときだけ見える窓で動かす）。

| # | 基準 |
|---|---|
| A1 | ロード中の LoadingOverlay のフレーム間隔が p99 ≤ 20ms・最大 ≤ 50ms。背面の窓で取れる値で判定し、最後にユーザーが目で 1 回確認する。 |
| A2 | ロード中のメインスレッドの最長フレームが 50ms 以下（入力を受け付け、窓が「応答なし」にならない）。 |
| A3 | MidnightLive の主要シーンの切替時間が、cold で変更前より 40% 以上、warm で 70% 以上短い。 |
| A4 | 同じ環境マップのシーンの間では、IBL の焼き直しが 0 回。ロード区間の中で WaitIdle が 0 回（呼び出し元をログで確かめる）。 |
| A5 | 既定経路の描画結果がゴールデンとビット一致する（クックの前後で同じ絵になる）。 |
| A6 | 「正本 → クック → 読み込み」と「正本 → 読み込み」の結果が、エンティティ単位で一致する。Play/Stop・Undo・コピペでも、ID の保持と MissingModel が壊れない。 |
| A7 | 配布の pak に JSON の中身が 0 個。出力フォルダが §8.4 の目標どおりで、`.bat` が無い。 |
| A8 | pak の改ざん（1 バイトの書き換え、エントリの入れ替え、TOC の書き換え、途中で切ったファイル、別のゲームの exe で開く）をすべて検出する。 |
| A9 | 旧形式のセーブと設定が自動で移行される。改ざんしたセーブは拒否される。 |
| A10 | 全テスト（エンジンの ctest、MCP の vitest、schemaDrift）が緑。 |

## 12. 段取り（レーン）

ワークフローは使わず、coder エージェントを並行で動かす（[[release-without-ultracode]]、12/01 の教訓）。

- 2026-12-14 からサブPCは使えない。編集・ビルド・テストはすべてこのPCで行う。
- ビルドは、他のセッション（ml-integrate）と合わせて**同時に 1 本まで**とし、低い優先度で走らせる（ユーザーが操作中のため）。
- build/ は 1 本で約 22GB になる。build/ を持つのは統合用の木 1 本だけにし、レーンでは編集だけを行う。レーンの変更は統合用の木に取り込んでからビルドする。
- 着手前に C ドライブの空きを確かめる（12/14 時点で 150GB）。

| 段 | 内容 | 依存 | レーン |
|---|---|---|---|
| 0 | ①計測の本体を基準のコミットに入れ、変更前の値を取る（要求から最初の Present までの時間、フレーム間隔、loadprof の実時間と CPU 時間、ロード区間の WaitIdle とその呼び出し元、Lua のコンパイル時間、物理の作り直しの時間）②settings の許可リストを決める ③静的 triplet と dxil/NGX のスパイク（vcpkg の全面ビルドになるので、ユーザーの離席中か夜間に低優先度で行う。それまでは A〜E を先に進める） | — | 単独 |
| A | JobSystem、Logger、共通の口（`ILoadProgress`、`BeginLoading`/`EndLoading`、`SceneLoadPipeline` の状態機械の骨組み） | 0 | L1 |
| B | 切替の高速化（§4.2〜4.7）。持ち場：`ApplicationScene.cpp`・`ResourceManager`・`ModelLoader`・`TextureLoader`・IBL・PSO・WaitIdle の各所。S4 の各コンポーネントの読みは D の Archive を使う | A。S4 は D の読み手 | L1 |
| C | LoadingOverlay と演出（§5）。持ち場：`core/loading/`・`SceneTransition`・`Application.cpp` の Run ループの Loading 状態・`ApplicationRender.cpp` の暗幕のフレーム | A | L2 |
| D | Archive・`.unoscene`・UNOB・`.unomesh`・内部のバイナリ化（§6）。持ち場：`SceneSerializer`・`ComponentMeta`・`UndoSystem`・`PlaySession` | 0 | L3 |
| E | プレイヤー側のファイル（§7）。持ち場：`core/save/`・`LuaJson`・settings の読み口 | 0（クックの入口だけ F） | L5 |
| F | `.unopak` v2、`vfs::ReadAsync`・`Size`、出力の最小化、`.bat` の廃止、クックの入口（§8）。持ち場：`core/vfs/`・`ApplicationBuild.cpp` | 0（スパイクの結果） | L4 |
| G | MCP（§9）。manifest 類はここだけが触る | B・C・D・E・F | L1 |
| H | MidnightLive の対応と計測、合格基準の全項目の確認 | G | 単独 |
| I | 統合ブランチで最終のレビュー → push → dx12-mcp に反映 | H | 単独 |
| J | リリース（版の更新・リリースノート・zip）。公開直前で止めて確認する | I | 単独 |

- 各段の中では、関連するテストだけを回す。全体のテストは統合のときに 1 回だけ。
- レビューは段ごとに、別の目（Opus）で差分を見て、直してから統合する。

## 13. 片付け（受け入れ条件）

- マージが済んだら、このPCの worktree を消す（このPCではビルドしない）。
- このPCの統合用の `build/` は、リリースが終わったら消すかどうかをユーザーに確認する（メインの `C:\Users\ryuto\dx12\build` は残す）。スパイクの静的ツリー、`%TEMP%\uno-measure\`、`agent-instances`、scratchpad の一時物は消す。
- 完了報告に、消した物と空いた容量を書く。

## 14. 未決（着手時に決める）

- ml-integrate の「開始シーンの先読み」「PSO 並列」と、§4 とがどう重なるか。統合後のコードを読んで決める。
- スパイクの結果によって、§8.4 の方式（静的化か、DLL のフォルダ分けか）と、`dxil.dll` を置くかどうかを決める。
- Lua のバイトコードキャッシュと物理の `ResetWorld` を作るかどうか。段 0 の実測で決める。
- リリースの版番号（今の master は v3.1.0-pre、Latest は v3.0.1）。公開直前に確認する。

## 15. 統合の実装メモ（L3 クック + L4 pak をビルドへ繋いだ結果）

- **ビルドのクック**（`ApplicationBuild.cpp` の `PackAssets`）: `assets/` と `engine/` のアセットを `cook::ClassifyAssetForShipping` で分け、
  シーン → UNOS、登録済み JSON → UNOB、モデル → `.unomesh`（UNOM）にして `game.unopak` へ入れる。論理パスは変えない
  （`scenes/x.json` も `models/x.glb` も同じ名前のまま、中身だけクック済みのバイト列）。
- **モデルのパス対応**: クック済みモデルは**元と同じ論理パス**（例 `models/x.glb`）で pak に入る。実行時の `ModelLoader::LoadFromFile` は
  ゲームモード（`vfs::InGameMode()`）でだけ pak のバイト列を読み、先頭が `UNOM` なら `cook::LoadCookedModel`（Application が
  `ModelLoader::SetCookedModelLoader` で登録するフック。Resource ライブラリは Scene へ依存できないため）で復元する。`UNOM` でなければ従来どおり Assimp。
- **キャッシュ**: モデルのクック結果は `<プロジェクト>/.dx12/cache/meshes`（キー = クッカー版 + モデルのバイト + `.import.json`）。2 回目以降のビルドは読み込むだけ。
  GPU が要るクックは `ModelCookSession`（窓なし・別デバイス）を最初のキャッシュ外れで 1 回だけ作る。
  ★ワーカースレッドの別デバイスの解放要求がメインの `DeferredRelease` キューへ積まれるとクラッシュするので、`DeferredRelease::ScopedImmediate`（スレッド単位の即時解放）で包む。
- **フォールバック**: クックできないモデルは元のファイルのまま出荷し、`cookSummary.fallbackModels` と warnings に出す（ビルドは成功）。
  アニメ元として別モデルから読まれるファイル（`.animfsm` の `extraClips`、`models/human/sneakWalk.gltf`）は Assimp が読むのでクックせず元のまま入れる（`keptSourceModels`。`.gltf` は JSON 文字列なので `jsonTextEntries` から差し引く）。
- **登録されていない JSON はビルドエラー**。ゲーム側ツールのメタデータなどは `assets/build_exclude.txt`（1 行 1 グロブ、`#` はコメント、`audio/_gen/**` のように書く）で出荷から外す。
- **ゼロ JSON の確認**: pak を書いた後に `InspectPak(sniff)` を走らせ、`jsonTextEntries` が許可分（ソースの `.gltf`）を超えたらビルドを失敗にして該当パスを列挙する。
- `__manifest__` も UNOB（読み手は `vfs::ReadBootConfig`）。`loading.json` / `splash.json` は UNOB でも読める。
- シーンの準備（`PrepareSceneData` / `ValidateSceneText`）は JSON と UNOS の両方を受け付け、壊れたシーンは S1 より前に拒否する。デコード済みの木は `PreparedScene::root` に残す（構築段で再読込しない。S4 を `BeginLoad` へ切り替えるのは Task B）。
