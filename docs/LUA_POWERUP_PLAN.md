# Lua スクリプトシステム 強化計画書

作成日: 2026-12-13 / 対象: worktree `audit-security`（ブランチ `fix/audit-security`、コミット `cfa2ea21` 時点）
目的: 今の作業（サンドボックス化）が終わったあと、この文書だけを見て次の実装に入れる状態にする。

## 0. 読み方

- **【確認】** … コードを読んで確かめた事実（`ファイル:行` を付ける。行番号はこのコミット時点）。
- **【推測】** … コードや外部の仕様からの推論。エンジンを起動して再現はしていない（今回は読み取りのみの調査）。着手前に最初の確認作業を入れること。
- 前提: `fix/audit-security` の安全化（`io`/`os`/`package`/`debug`/`dofile`/`loadfile` の廃止、`load` はテキストのみ、`fs.*`、`ScriptBudget` による 3 秒上限）は**入っている前提**で計画する。強化案はこの安全化を弱めない（`require` は §4 E-06 で「プロジェクト内だけ」に限る）。
- 言語は標準の Lua 5.5（vcpkg の `lua` + `sol2`、`SOL_ALL_SAFETIES_ON`）。

---

## 1. 現状の全体像

### 1.1 構成図

```
Application                                   ScriptEngine（1 つ。Application が所有）
  ├ Play 開始 / Stop / シーン切替 / game.lua 保存 ──▶ Shutdown() → Initialize() で lua_State を丸ごと作り直す
  └ 毎フレーム Update()                          │
       ├ CallOnUpdate(dt)        game.lua の OnUpdate(dt)   + __time_tick（time.after / every / task / Tween）
       ├ UpdateAttachedScripts   各 LuaScript の OnUpdate(self, dt)
       ├ UpdateTriggers          Trigger コンポーネント（C++ 評価。Lua は EmitEvent 経由）
       └ AiSystem::Update        Brain の行動（Lua 関数）を呼び戻す

lua_State（sol::state が 1 つだけ）
  ├ globals … C++ 束縛（scene/input/camera/physics/audio/fx/ui/events/net/nav/ai/hw/save/fs/...）
  │            + prelude（約 1,100 行の Lua。C++ の生文字列として ScriptEngine.cpp:2973-4070 に埋め込み）
  │            + game.lua の定義（グローバルの OnStart / OnUpdate(dt) / 好きな関数）
  └ コンポーネントごとの sol::environment（globals を __index にした子環境）
       └ その中で `.lua` を実行 → OnStart/OnUpdate/properties が env 直下に定義される
          self テーブル（entity/name/transform/enabled + 宣言プロパティ）を LuaScript が保持
```

### 1.2 状態（lua_State）と環境

- **lua_State は 1 つ**（`ScriptEngine::m_lua`、ScriptEngine.cpp:373）。コルーチンは prelude の `task.spawn` が作る。
- **環境の分け方**【確認】
  - コンポーネントごとに `sol::environment(lua, sol::create, lua.globals())`（ScriptEngine.cpp:267）。読みは globals へフォールバックし、書きは env に閉じる。`local` なしの代入（`player = actor(...)`）もそのコンポーネントの env に入る。
  - `OnStart` / `OnUpdate` は `raw_get` で env 直下だけを見る（ScriptEngine.cpp:311, 4834）。game.lua のグローバル関数を誤って呼ばないため。module テーブル形式（`return M`）は関数が見つからず、警告のみで黙って動かない（ScriptEngine.cpp:317-324）。
  - `properties` の解析は、安全な関数だけを写した別の砂箱 env で `.lua` 全体を実行して行う（ScriptEngine.cpp:4344-4375。ファイルに文字列 `properties` が無ければ実行しない 4336）。
- **game.lua とコンポーネントの関係**: game.lua は globals に直接定義する単一のグローバルスクリプト（`scripts/game.lua` か `assets/game.lua`）。`OnStart()`（引数なし）と `OnUpdate(dt)`（`self` なし）。コンポーネントは `OnStart(self)` / `OnUpdate(self, dt)`。シグネチャが違う（ScriptEngine.cpp:4142, 4238 と 4329, 4840）。
- **共有**: コンポーネント間でデータを渡す正式な口は `events`（§1.3）、`saveNum/loadNum`（数値だけ。シーン切替をまたぐ）、`save.*`、グローバル（`_G.x`）のみ。他コンポーネントの `self` を取る API は無い（grep で確認。Trigger の SetProperty アクションだけが `self[key]=number` を書く ScriptEngine.cpp:4965）。

### 1.3 呼び出しの流れ

| 経路 | 呼ばれ方 | 根拠 |
|---|---|---|
| 初期化 | `Initialize` → `RegisterBindings` → `LoadPrelude` → game.lua 実行 → `CallOnStart` → `OnPlayStart`（コンポーネントの env/self 作成と OnStart） | ApplicationScene.cpp:1714-1724 / ScriptEngine.cpp:4678-4750 |
| 毎フレーム | `CallOnUpdate`（`__time_tick` → game.lua `OnUpdate`）→ `UpdateAttachedScripts` → `UpdateTriggers` | Application.cpp:2874-2876 |
| time / task | prelude の Lua。`time.after/every` は `time._timers`、`task.spawn/wait/waitFrames/waitUntil` はコルーチン。`__time_tick(dt)` が 1 フレーム 1 回回す（スケール済み dt） | ScriptEngine.cpp:3045-3264 |
| イベント | `events:on/off/emit/clear`（C++ の `EventBus` への薄い束縛）。UI ボタン・物理接触・アニメイベント・Sequence・Trigger の EmitEvent もここへ流れる。`emit` は Post 配信を含む | ScriptEngine.cpp:2672-2751 |
| Trigger | C++ が評価（Enter/Exit/Stay）。Lua を直接呼ぶ口は無く、`EmitEvent` → `events` 経由 | ScriptEngine.cpp:4877-5061 |
| Brain/AI | AiSystem が `InvokeAiAction` でコールバック | ScriptEngineAi.cpp |
| Sequence | `kind:"lua"` イベントが `CallGlobalFunction` でグローバル関数を呼ぶ | ScriptEngine.cpp:4156-4197 |
| 実行時間 | 外側の呼び出し口ごとに `scriptbudget::Guard`（命令 1 万ごとに時計を見る `lua_sethook`、上限 3 秒）。入れ子は外側の期限を共有 | ScriptBudget.cpp:25-91 |

### 1.4 エンティティ参照の寿命

- Lua の `Entity` は `(entt::entity, registry*)` の値（Entity.h）。entt のハンドルは世代つきなので、削除済み・再利用済みのハンドルは `IsValid()` が false になる【確認 Entity.h:55】。
- 無効なハンドルで `GetComponent` / `AddComponent` を呼ぶと C++ 例外 → sol2 が Lua エラーへ変換し、メッセージに「Check isValid() first」が付く【確認 Entity.h:19-24, 78 付近】。`hasComponent` は無効なら false。
- 寿命の最終防壁は「lua_State ごと作り直す」こと（Play 開始・Stop・シーン切替で `Shutdown→Initialize`）。シーン JSON から復元した後に古い Lua ハンドルが生き残らない。
- 穴【確認＋推測】
  - `self.entity` と `events` の `source` / `other` は**数値 id（u32）**で、世代つきの Entity に戻す API が無い（Entity は 36 メソッド、Scene は 66 メソッドあるが `entityById` 相当は無い。`scene:findEntity(name)` のみ）。
  - 【推測】`entity.transform` は `Transform&` を返す（ScriptEngine.cpp:571 付近）＝**生ポインタを持つ userdata**。`local t = other.transform` を数フレーム保持すると、その間に他のエンティティを `scene:remove` したとき、entt の swap-and-pop で別エンティティの Transform を指して**黙って書き込む**可能性がある（落ちはしない）。`self.transform` は毎フレーム張り直している（ScriptEngine.cpp:4829-4831）が、これはまさにこの危険を避けるための処置と読める。ヘッドレステスト（E-15）で再現確認すること。

### 1.5 エラーの扱い

- 例外はすべて `sol::protected_function` / `safe_script(..., script_pass_on_error)` で受け、`Logger::Error/Warn` へ。`sol::state` は既定で traceback つきのエラーハンドラを入れる（sol2 の `set_default_state`。コード側に明示設定は無い【確認 sol/state_handling.hpp】）。
- コンポーネントの `OnStart` / `OnUpdate` が失敗 → `LuaScript.loadError=true` + `errorMessage` で**そのコンポーネントだけ停止**（ScriptEngine.cpp:4841-4848）。表示先: Inspector（本文 + コピー。ScriptSection.cpp:231-243）、ツールバーの「⚠ Lua Error」（ToolbarPanel.cpp:748）、MCP `get_script_errors`（ApplicationMcpEditor.cpp:566）、Console（ログ）。復帰: Inspector の Reload / MCP `reload_scripts` / `.lua` の保存（ReloadScript が loadError を落とす ScriptEngine.cpp:4454-4469）。
- game.lua の `OnUpdate` が失敗 → `m_lastError` とログ。**通常のエラーでは止めず毎フレーム再実行**（3 秒上限に達したときだけ `OnUpdate=nil` ScriptEngine.cpp:4244-4248）。
- `time.after/every` と `task` のエラーは prelude 内の `pcall` で受けて `print("task error: ...")` / `print("time timer error: ...")` のみ。traceback もスクリプト名も無く、task は黙って消える（ScriptEngine.cpp:3170-3174, 3257-3258）。
- イベントハンドラのエラーは `Logger::Warn("イベントハンドラでエラー（名前）: …")` のみ（ScriptEngine.cpp:2718）。どのスクリプトの購読かは分からない。

### 1.6 ホットリロードの範囲

| 対象 | 検知 | 動作 | 状態 |
|---|---|---|---|
| `game.lua` | 0.5 秒ごとの `last_write_time`（Application.cpp:1823-1841） | `ReloadGameScript` = `Shutdown→Initialize→WireScriptCallbacks→LoadGameScript(Play 中だけ OnStart)`（Application.cpp:4005-4017） | **全部作り直し**。全コンポーネントの env/self・全イベント購読・time/task が消え、コンポーネントは次フレームに OnStart から再初期化 |
| コンポーネント `.lua` | 同じ 0.5 秒周期で使用中の scriptPath ごとに mtime（ScriptEngine.cpp:4471-4509、Application.cpp:1871-1877）。**Play 中もエディタ中も有効** | `ReloadScript` = `env/self` を捨てて `started=false`、全体 GC（4466）。次の `UpdateAttachedScripts` で再構築して **OnStart を再実行** | **self ごと捨てる**（`self.hp` などの実行時状態は消える）。`loadError` も消える |
| prelude | なし（C++ に埋め込み） | ビルドし直しのみ | — |
| 他ファイル（将来のモジュール等） | なし | — | — |

- Play→Stop: `OnPlayStop`（env/self 破棄、EventBus/Ai を空に）→ シーンを JSON スナップショットから復元（エンティティ id を保つ）→ `Shutdown→Initialize`（ApplicationScene.cpp:1936, 2064）。つまり **Play 中の Lua 状態はすべて破棄**され、グローバル OnStart は走らない（Editor では game.lua の定義だけが次の保存まで無い。`LoadGameScript` は Play 開始・シーン切替・プロジェクト読込・game.lua 保存の各経路で呼ばれる ApplicationScene.cpp:2110）。`saveNum/loadNum` のブラックボード・`save.*` は Play 開始時にだけクリア（ClearBlackboard）。
- ランタイムのシーン切替も `Shutdown→Initialize→LoadGameScript(OnStart あり)→…→OnPlayStart`（ApplicationScene.cpp:668-688）。

### 1.7 公開 API の範囲（概数。`new_usertype` のキー数と登録表から数えた）

| 分野 | 概数 | 備考 |
|---|---|---|
| Entity | 36 | アニメ FSM・UI アニメ・スプライト・ライト・FOV など。**コンポーネントの中身は transform と light 以外読めない**（describe_lua_api に明記） |
| Scene | 66 | spawn 系 5、UI 操作約 30、スプライト/メッシュ演出約 20、ライト/空/分割画面、`queryByTag/InBox`、`gimmicks` |
| Physics | 22 | raycast / overlap / impulse / warp / キャラ / ジョイント等 |
| Input / actions | 23 + 6 | キー・パッド・マウス・UI キャプチャ、アクションマップ |
| Camera | 15 | |
| グローバル表 | display 9 / ui 4 / fx 8 / time 7+(prelude) / Sequence 9 / shader 2 / events 4 / net 約 17 / hw 2 / nav / ai / audio / save / fs / post / taa.v2 | `bind/Post.cpp` `bind/TaaV2.cpp` だけが新方式の登録表（LuaBindList.inc）に載っている。残りは ScriptEngine.cpp（5,114 行）に集中 |
| prelude の高レベル | actor / cameraFollow / TPS・ロックオン / key・pad 系 / charge / task / wait / Tween / Flicker / Lighting / uifx / vfx / goToScene … | Lua。C++ 文字列に埋め込み |

### 1.8 型定義（`tools/lua-defs/`）の保守状況

- `dx12e.lua`（1,717 行）と `dx12e-prelude.lua`（628 行）は**手書き**。README の「API を足したら同時に更新する」という運用ルールだけで保たれている【確認 tools/lua-defs/README.md】。
- **自動検査は無い**。`tests/lua_api_doc_test.cpp` が見るのは「束縛 → `McpLuaApi()`（`describe_lua_api` の手書き辞書）」の一方向だけで、`dx12e.lua` は対象外。`McpLuaApi` 自体も手書き（ApplicationInternal.cpp:646）。
- **配布も手動**: プロジェクト作成・読込でエディタが `.dx12/lua-defs` と `.luarc.json` を置く処理は無い（`src` に `lua-defs` / `luarc` の参照が 0 件【確認 grep】）。README の手順でコピーする。
- **ずれの抜き取り結果【確認】**（`ScriptEngine.cpp` の usertype キー行を機械抽出して `dx12e.lua` と突き合わせた。Entity 36 / Scene 66 / Physics 22 / Input 23 / Camera 15 を全数）:

  | 型 | 実装にあるが `dx12e.lua` に無い |
  |---|---|
  | Entity | `id`, `light`, `addLight`, `removeLight`, `getFov`, `setFov` |
  | Scene | `sun`, `lightCount`, `getAmbient`, `setAmbient`, `getShadowsEnabled`, `setShadowsEnabled`, `getSkybox`, `setSkybox`, `setSplitScreen`, `getSplitScreen`, `setSplitView`, `getViewSize`, `getSplitRect` |
  | Physics | `warp`（`SCRIPTING.md` が「復帰処理には必ずこれ」と勧めている関数） |
  | Input | `isUiCapturingMouse`, `isUiCapturingNav` |
  | Camera | なし |

  逆方向（定義にあるが実装に無い）は Scene / Entity で 0 件。つまり「**新しく足した API が型定義に載らない**」方向のずれが体系的に起きており、LuaLS では実在する関数に波線が出る。`describe_lua_api`（MCP 辞書）の方は上の関数を載せている（ApplicationInternal.cpp:705, 775-777, 858）ので、辞書と型定義の保守も別々に流れている。
- LuaLS の `runtime.version` は 5.4（LuaLS が 5.5 未対応のため。README に記載）。

### 1.9 性能

【確認】毎フレームの呼び出し（ScriptEngine.cpp:4786-4850）:
- `UpdateAttachedScripts`: LuaScript の全エンティティを `std::vector` へ**毎フレーム写す**（ヒープ確保）。エンティティごとに `reg.valid/all_of`、`eflags::IsDisabled`、`env->raw_get<sol::object>("OnUpdate")`（文字列キー検索）、`sol::protected_function fn = fnObj`（レジストリ参照の作成と破棄）、`(*self)["transform"] = tf`（**毎フレーム userdata を作り直す**）、`(*self)["enabled"] = …`、`Guard`（`steady_clock::now()` 1 回）、`fn(*self, dt)`。
- `scene:findEntity(name)` は `NameTag` ビュー全体の**線形探索**（Scene.cpp:708-719）。prelude の `Actor:entity()` は `pos()` のたびに呼ぶ（ScriptEngine.cpp:3287）。`AiDirector.lua` も毎フレーム `find(self.player)`。
- `__time_tick` は毎フレーム `ids = {}` を 2 回作る（ScriptEngine.cpp:3209, 3251）。`events` のハンドラ呼び出しは 1 回ごとに引数テーブルを作る（2679-2688）。
- GC: 既定の incremental のまま。`collectgarbage` / `lua_gc` の調整コードは無い。全体 GC は `ReloadScript` のときだけ（4466）。**メモリ上限は無い**。`collectgarbage` は base ライブラリに残っているのでスクリプトから `collectgarbage("stop")` もできてしまう（サンドボックスは消していない ScriptSandbox.cpp:42-47）。
- 計測の粒度【確認】: Tracy ゾーンは `Lua/OnUpdate` / `Lua/Components` / `Lua/Triggers` の 3 つだけ（Application.cpp:2874-2876、Tracy ビルドのみ）。`dx12_perf_stats` の `cpuScopeMs`（CpuScope.h）に Lua の専用スロットは無く `Update` に含まれる。**スクリプト別・関数別の数字はどこにも出ない**。
- 数字（コンポーネント 1,000 個でいくら等）は未計測。**計測してから最適化する**（E-08 → E-14）。

### 1.10 MCP（AI）からの使い勝手

【確認】あるもの: `describe_lua_api`（静的辞書）、`create_lua_component`（書き込み前に構文検査 `CheckLuaSyntax`）、`attach_lua_component`、`read_lua_component`、`get_lua_component_state`（properties と errorMessage）、`set_lua_property`、`get_script_errors`（一括）、`reload_scripts`、`eval_lua`（guarded。結果は `tostring` の文字列のみ ApplicationMcpTooling.cpp:151）、`lua_step`（eval → step_frames → eval を 1 回に束ねる。docs/MCP.md:742）、`step_frames`（決定論実行）、`play_script`、`dx12_lua_step` など。
弱い点:
- 構文は検査するが**型・API 名の存在は検査しない**。存在しない関数は Play して初めて分かる。`describe_lua_api` は手書きでドリフトし得る。
- `eval_lua` は globals 側で動くので、**コンポーネントの `self`（実行時状態）は読めない**（`get_lua_component_state` は宣言プロパティのみ）。戻り値は文字列化されるのでテーブルは `table: 0x…` になる。
- ログに載るエラーの位置がファイル名にならない（P-02）。
- ゲームロジックの単体テスト用の口が無い（ヘッドレスで Lua だけ回す方法が無い）。

---

## 2. 問題点と不足

重大度: **高**=ゲームを書く人が普通に踏み、原因に気づきにくい / **中**=不便・誤解を招く / **低**=将来の足かせ。

### P-01【高・確認】game.lua の `OnStart` の効果が、Play 開始直後に消される

- 場所: ApplicationScene.cpp:1714-1724（Play 開始）と 668-688（ランタイムのシーン切替）。順序が `Initialize → LoadGameScript(callOnStart=true)`＝game.lua の `OnStart` 実行 → `m_eventBus.Clear()` → `ScriptEngine::OnPlayStart()`。後者が冒頭で `__time_reset`（time.after / every / task / Tween / time.video / 個別時計を全消去）、`m_timeScale=1`、`EventBus::Clear`、`AiSystem::Clear` を実行する（ScriptEngine.cpp:4682-4697）。
- 困る例: game.lua の `OnStart` で `events:on("start_clicked", …)`・`time.every(1, spawnEnemy)`・`task.spawn(function() wait(3); … end)`・`time.setScale(…)`・`ai.brain(…)` を書くと、**エラーも警告も出ずに全部効かない**。コンポーネントの OnStart は `OnPlayStart` の後なので動く（だから見落とされやすい）。game.lua のホットリロードは `OnPlayStart` を呼ばないので、**リロードでは動いて Play し直すと動かない**という逆転も起きる。
- 実機再現は未実施（読み取りのみ）。L1 でヘッドレステストにして確かめる。

### P-02【高・確認＋推測】エラー位置がファイル名にならない

- `safe_script(std::string(code), env, script_pass_on_error)` に**チャンク名を渡していない**（ScriptEngine.cpp:288-292 コンポーネント、4105-4106 game.lua、4123、4375 properties 解析、4568 構文検査。EvalLua は意図的に無名）。【推測】sol2 の `default_chunk_name()` は空文字（sol/stack.hpp:48 で確認）で、Lua は `[string "先頭の 1 行…"]:12:` という名前を作る。そのため traceback に `components/Door.lua:12` ではなく**ソース先頭の断片**が出る。
- 困る例: 同じ書き出し（`properties = {` など）のコンポーネントが複数あると、どれのエラーか判別できない。エディタが「該当行を開く」を作ろうにもファイル名が無い。デバッガ（E-07）のブレークポイントもファイル名で突き合わせるので**必須の前提**。
- ※ディスクモード（エディタ）の `vfs::ReadAsset` はルーズファイルのバイトを返す（Vfs.cpp:185-196）ので、エディタでも `safe_script_file` ではなく文字列経路を通る。

### P-03【高・確認】コンポーネントのホットリロードが状態を持ち越さず、イベント購読が二重になる

- `ReloadScript` は env/self を捨てて OnStart をやり直す（ScriptEngine.cpp:4454-4469）。Play 中に `.lua` を保存するたびに、敵の HP・タイマー・位置の積算など `self` 上の状態が初期化される。「Play したまま調整」の価値が半減する。
- `events:on` の購読は **所有者を持たない**（ScriptEngine.cpp:2691-2721。`EventBus::On` が返す id を誰も覚えない）。リロードや `scene:remove` で LuaScript が消えても購読は残り、**リロードのたびにハンドラが増える**（旧ハンドラは旧 `self` のクロージャを握ったまま動く）。同様に `time.after/every` / `task.spawn` も所有者なしで、旧クロージャが走り続ける。
- 回避策は `events:off(id)` を自分で保存して `OnDestroy` 相当で呼ぶことだが、**`OnDestroy` / `OnDisable` / `OnReload` というコールバック自体が無い**。

### P-04【中・確認】`events` の型が貧弱で、Entity を渡せない

- `emit` の data は bool / number / string だけ。テーブルや Entity は**黙って捨てられる**（ScriptEngine.cpp:2735-2743）。`source` / `other` は数値 id。購読する側で `Entity` に戻す手段が無く、`d.source == pl.id` のような比較か名前検索になる（AiDirector.lua:50-56）。
- 存在しないイベント名を購読/発火しても何も言わない（タイプミスが「何も起きない」になる）。警告の「EventBus が使えない」は `static bool s_warned` で**プロセス中 1 回しか出ない**（2699）。
- ハンドラのエラーはイベント名だけで、購読したスクリプトが分からない（2718）。

### P-05【中・確認】API の穴

- **親子関係**（`setParent` / `children`）、**プレハブの生成**（Lua からは `net.spawn` だけ。通常の `instantiate` が無い）、**他コンポーネントの Lua 状態の参照 / メッセージ送信**、**Entity のコンポーネント実データ**（Light・RigidBody・Collider・Camera の設定など。`hasComponent` は 40 型に答えるが中身は読めない）は無い（grep で確認）。
- Unity の `GetComponent<T>()` / `SendMessage` / `Instantiate` / `Destroy(obj, delay)` / `FindObjectsWithTag` 相当が揃っていない。ゲームを書く人は globals か events で代用し、AI は存在しない API を想像で書いて Play で初めて失敗する。
- `require` が無いため**共通処理を複数スクリプトで共有する正規の方法が無い**。選択肢は「game.lua のグローバルに置く」か「prelude（C++ 再ビルド）に入れる」の 2 つ（SCRIPTING.md:364 は「プレリュードか、コンポーネントに分ける」と案内している）。

### P-06【中・確認】型定義が実装から体系的にずれ、検出も配布もない

- §1.8 の表（Entity 6 / Scene 13 / Physics 1 / Input 2 の欠け）。検出テストが無い。プロジェクトへの自動配置も無い。
- `describe_lua_api`（辞書）・`dx12e.lua`（型）・`SCRIPTING.md` / `API_REFERENCE.md` / `docs/index.html` の**4〜5 か所を手で揃える**運用（docs/MCP.md:189 が「まだ手作業」と書いている。`lua_api.json` から生成する案 M4 は未着手）。

### P-07【中・確認】エラー体験の不足

- エラーは Inspector にテキストで出るが、**行へ飛べない**（「Open in Editor」は先頭を開くだけ ScriptSection.cpp:204-208）。Console にも `file:line` のクリック遷移が無い。
- game.lua の `OnUpdate` は普通のエラーでは止まらず、60 回/秒のエラーログが出続ける（4243）。
- task / timer / event のエラーにスクリプト名と traceback が付かない（§1.5）。
- 「このスクリプトだけ一時停止 / 再開」の UI や API が無い（`enabled` トグルは Inspector にあるが、エラー状態との関係は暗黙）。

### P-08【中・確認】計測がスクリプト単位で取れない

- §1.9。「Lua が重い」と分かっても**どのコンポーネントの OnUpdate か**を名指しできない。AI が読む `dx12_perf_stats` にも Lua の内訳が無い。Guard が既に開始時刻を取っているのに、結果を捨てている（ScriptBudget.cpp:71-81）。

### P-09【中・推測】毎フレームの無駄とメモリ・GC

- §1.9 の項目。1,000 エンティティ規模での実測は未実施。GC のスパイクは未計測。`collectgarbage("stop")` が使える・メモリ上限が無い点は、サンドボックスの穴として残っている（CPU の上限は ScriptBudget があるが、`string.rep("x", 2^31)` のような**単一の C 関数呼び出しはフックに割り込まれない**【推測。Lua のカウントフックは VM 命令でのみ発火する】）。

### P-10【中・確認】テストが薄い

- `Scripting` ライブラリ（CMake ターゲット `Scripting`、src/scripting/CMakeLists.txt）をリンクして `ScriptEngine` を動かすテストは **0 本**（`ScriptEngine` を名指しするテストは 3 本あるがコメントや写経のみ。lua_binding_registry_test は束縛の登録表、sequencer_core_test は Ease 式の写し）。prelude の `task` / `time` / `uifx` / `actor` は**一切テストされていない**。
- 既存の Lua テスト: `LuaSandboxTests`（サンドボックス・fs・予算）、`LuaJsonTests`、`LuaBindingRegistryTests`、`LuaApiDocTests`（束縛→辞書の一方向）、`ScriptUdpTests`、`ScriptPropertyUndoTests`。いずれも `sol::state` 単体か純関数。
- ゲームを書く人が自分のゲームロジックを自動テストする方法が無い。

### P-11【低・確認】ScriptEngine.cpp が 5,114 行で、prelude も同居

- 束縛の追加が同じファイルに集中し、複数レーンで衝突する。LuaBindList.inc の登録表（W05-15）は用意されているが 2 件しか移っていない。
- prelude が C++ の生文字列（MSVC の文字列長制限のため `)LUA" R"LUA(` で分割）で、**Lua として lint・差分レビュー・単体テストができない**。型定義 `dx12e-prelude.lua` は手書きの写し。

### P-12【低・確認】シグネチャの食い違いが罠になる

- game.lua は `OnUpdate(dt)`、コンポーネントは `OnUpdate(self, dt)`。`docs/SCRIPTING.md` の冒頭例（`function OnStart(self)` / `OnUpdate(self, dt)`）は**コンポーネント形式**だが「`OnStart(self)` が 1 回、`OnUpdate(self, dt)` が毎フレーム」とだけ書かれ、game.lua とは書き分けがない。game.lua に `OnUpdate(self, dt)` と書くと `self=dt`・`dt=nil` になり、`player:moveTopDown(dt)` が nil で失敗する（CallOnUpdate は `fn(m_timeDt)` ScriptEngine.cpp:4238）。
- Play 開始の `time.setScale` を含む状態が OnPlayStart でリセットされる点も未文書（P-01 と同根）。

### 2.1 他エンジンと比べて明らかに足りないもの

| 機能 | Unity (C#) | Godot (GDScript) | Roblox (Luau) | LÖVE | Defold | このエンジン |
|---|---|---|---|---|---|---|
| デバッガ（ブレークポイント・ステップ・変数） | VS/Rider | 内蔵 | Studio 内蔵 | 外部（拡張）| 内蔵（mobdebug） | **無い**（`debug` ライブラリも廃止） |
| 静的な型/エラー検査 | コンパイラ | 型ヒント・エディタ検査 | `--!strict` | LuaLS 任意 | LuaLS 任意 | LuaLS の手書き定義のみ（ずれる） |
| モジュール/共有コード | namespace/asmdef | `class_name` / preload | ModuleScript・`require` | `require` | `require` | **無い** |
| ホットリロードで状態保持 | 条件つき | 内蔵（`@tool` / 再読込） | Studio Edit | `love.load` 再実行が定番 | Hot reload（状態保持） | 状態は捨てる（P-03） |
| ライフサイクル | Awake/OnEnable/OnDisable/OnDestroy | `_ready` `_exit_tree` | Destroying / Cleanup | — | `init` `final` `on_message` | OnStart/OnUpdate のみ |
| 型つきの信号/メッセージ | UnityEvent / C# event | `signal`（型つき） | `RemoteEvent` / `BindableEvent` | — | `msg.post`（型なし） | `events`（プリミティブのみ・購読解除は手動） |
| 生成/破棄/検索 | Instantiate / Destroy(delay) / Find* | `instantiate` / `queue_free` / groups | `Clone` / `Destroy` / CollectionService | — | factory | spawn 系・remove・queryByTag のみ。プレハブ生成なし |
| スクリプト単位のプロファイラ | Profiler の関数別 | Profiler（関数別） | MicroProfiler / Script Profiler | — | Profiler | **無い**（ゾーン 3 つ） |
| ゲームロジックのテスト | Test Framework | GUT 等 | TestEZ | busted 等 | — | **無い** |
| 型つきデータの Inspector 公開 | `[SerializeField]` | `@export` | Attributes | — | `go.property` | `properties`（6 型 + entity）— 配列・enum・参照（アセット）が無い |

（他エンジンの仕様は一般的な知識による。個別機能の細部は着手前に再確認すること【推測】。）

---

## 3. 強化案の一覧

各案: 【できること】/ 効果 / 手間 / 危険・互換性 / 依存。手間は目安（大 = 1〜2 週、中 = 2〜5 日、小 = 〜1 日）。

### E-01 チャンク名の付与（エラーが `components/Door.lua:12:` になる）— P-02

- できること: 全 `.lua` の読み込みで `@<assets 相対パス>` をチャンク名にする。traceback・ScriptBudget のメッセージ・Console・MCP のエラーが**ファイル名:行**になる。エディタの「行へ飛ぶ」・デバッガ・ホットリロードの診断の前提。
- 効果: **大**（実装の割に診断が劇的に読みやすくなる）。手間: **小**（ScriptEngine.cpp の 5 か所と、チャンク名つきの `safe_script`/`load` 呼び出し。EvalLua は `=eval_lua` を付ける）。
- 危険: ログの文面が変わる（`[string "…"]` を目印にしている MCP/テストが無いか grep すること）。pak 内のパス（小文字化する `ReadAssetAbs` ScriptEngine 側の `ToLowerSlash`）とチャンク名が食い違わないよう、チャンク名は**呼び出し側が持っている scriptPath をそのまま**使う。
- 依存: なし。

### E-02 Play 開始の順序を直す（game.lua の OnStart が消えない）— P-01

- できること: ScriptEngine を `BeginPlay()`（time/task/Tween/EventBus/AiSystem のリセット、`timeScale=1`）と `OnPlayStart()`（パーティクル・Sprite・Trigger の初期化とコンポーネントの env/OnStart）に分け、Application 側の順序を `Initialize → BeginPlay → LoadGameScript(OnStart) → OnPlayStart` にする。game.lua の `OnStart` で張った購読・タイマー・タスク・Brain が生き残る。
- 効果: **大**（黙って壊れる経路が消える）。手間: **小〜中**（ScriptEngine.cpp:4678-4750 の分割と ApplicationScene.cpp:668-688 / 1714-1724 の 2 経路）。
- 危険: 挙動が変わる。「game.lua の OnStart で張ったものが今まで消えていた」ことに依存したプロジェクトは考えにくいが、既存の `tests/golden` と `hardware/lab` のスクリプトで game.lua の OnStart を使うものを確認する（今回の調査では `game.lua` は `OnUpdate` スタブのみ）。`m_eventBus.Clear()` の二重呼び出しの整理も必要。
- 依存: 検証に E-15（ヘッドレステスト）があると確実。なくても実機確認で可。

### E-03 所有者つき購読・タイマー・タスク（`OnDestroy` / `OnDisable` を足す）— P-03, P-04

- できること:
  1. ScriptEngine に「実行中のスクリプト所有者」（`m_currentOwner`、`InitializeLuaScriptInstance` と `UpdateAttachedScripts` の Guard の間だけ設定）を持たせ、`events:on` の購読 id・`time.after/every` の id・`task.spawn` の id を所有者に紐づける。
  2. `ReloadScript` / `DetachScriptFromEntity` / エンティティ削除（`on_destroy<LuaScript>` 相当）/ `OnPlayStop` で所有者の購読・タイマー・タスクを自動解除。
  3. 任意の `OnDestroy(self)`（解除の直前に呼ぶ）と、`enabled=false` / `EntityDisabled` のときに所有タイマー・タスクを**止める**（再有効化で再開）。既存スクリプトは変更不要。
- 効果: **大**（ホットリロードの二重購読を解消。後続のホットリロード改善 E-04 の前提）。手間: **中**（ScriptEngine.cpp の events/prelude の `time`/`task`、`LuaScript` に所有 id の配列を追加。ヘッダの追加は ECS の `LuaScript`（Components.h:1571）に `std::shared_ptr<void>` 等で隠蔽して持つ）。
- 危険: グローバルな timer/task（game.lua 由来）は所有者なし＝従来どおり。コンポーネントの `time.after` を「そのコンポーネントが無効でも走り続ける」前提で書いたスクリプトの挙動が変わる（無効化で止まるのは自然な変更だが、**互換性のため `time.after(…, fn, {global=true})` の逃げ道を用意**）。
- 依存: なし（E-04 の前提）。

### E-04 コンポーネントのホットリロードで状態を引き継ぐ（Play 中に直して続行）— P-03

- できること: 保存を検知したら、
  1. 新しい env で `.lua` を再実行して**新しい関数定義**を得る。
  2. 旧 `self` テーブルを**捨てずに**新 env に付け替える（実行時に `self.xxx` へ書いた状態が残る）。宣言プロパティはスキーマの差分を再注入（追加は既定値、削除は消す、型が変われば既定値）。
  3. `OnStart` は**再実行しない**。代わりに任意の `OnReload(self)` を呼ぶ（無ければ何もしない。購読/タイマーは E-03 で解除済みなので `OnReload` で張り直す。互換のため、`OnReload` が無く E-03 の購読を自動解除した場合は**警告**を出して従来どおり `OnStart` を再実行するモードをプロジェクト設定で選べる）。
  4. 構文/実行時エラーなら**旧版を保ったまま**（旧関数は動き続ける）エラーをトースト + Inspector に出す。直して保存すれば適用。
- 効果: **大**（Play を止めない調整が実用になる）。手間: **中〜大**（InitializeLuaScriptInstance の分割、`ReloadChangedScripts`、`LuaScript` に旧 env の保持。ScriptEngine.cpp:256-342, 4454-4509）。
- 危険: ファイル最上位の `local x = 0`（クロージャの upvalue）の状態は引き継がれない（**`self` に書く流儀を docs で明示**する）。型が変わったプロパティの扱い。旧・新が混在する間の挙動（途中で `OnUpdate` が差し替わる）を 1 フレーム境界で行うこと。
- 依存: E-01（診断）、E-03（購読解除）。

### E-05 game.lua のその場更新（Play を再開始しない）— P-03

- できること: Play 中に game.lua を保存したとき、`Shutdown→Initialize` で state を作り直す代わりに、**同じ state で再実行**して関数定義だけを差し替える（`Game = Game or {}` の流儀なら状態が残る）。作り直し（現行）も設定で選べる。
- 効果: **中**。手間: **中**（Application.cpp:4005-4017 と ScriptEngine に `ReloadGlobalScript()`）。
- 危険: 再実行でグローバルが二重に初期化される（`events:on` を最上位で書いている場合など）。`Game = Game or {}` の流儀を docs とテンプレートで案内する。**既定は現行（作り直し）のまま**にして opt-in にする。
- 依存: E-03（game.lua 由来の購読の扱い）。

### E-06 プロジェクト内だけを読む安全な `require` とモジュール

- できること: `require("lib.util")` / `require("lib/util")` を `assets/` 相対（`modules/`・`lib/`・`scripts/lib/` を既定の探索先にして、`..`・絶対パス・`\` を拒否）で解決。`vfs::ReadAsset` 経由なので配布ゲーム（game.unopak）でも動く。`package` / `package.loaded` / `package.path` / `package.loadlib` は出さない。
  - モジュールは**共有 globals の下**で 1 回だけ実行（`loaded` キャッシュは lua_State と同寿命）。循環 `require` はエラー（循環経路を表示）。
  - チャンク名は `@modules/util.lua`（E-01）。`load` は引き続きテキスト限定。
  - **モジュール更新の検知**: 使用元グラフ（モジュール → それを `require` したコンポーネント）を持ち、モジュール保存 → 依存コンポーネントのリロード（E-04）。
  - `fs` 同様 `FsConfig` に `readModule` を追加する形で実装し、`tests/lua_sandbox_test.cpp` の流儀でテストする（外へ出られない・循環・キャッシュ・pak）。
- 効果: **大**（ゲームの共通処理・AI が書く共通部品を置ける）。手間: **中**（ScriptSandbox.{h,cpp} に `RegisterRequire`、依存グラフは ScriptEngine。MSVC のビルドは追加なし）。
- 危険: サンドボックスの面が増える。守るべきは「プロジェクト内だけ・テキストだけ・pak と同じ vfs 経由・シンボリックリンク拒否（既存の `ResolveInsideRoot` を再利用）」。`require` を使ったスクリプトを別 PC の古いエンジンへ持っていくと動かない（新機能として当然）。
- 依存: E-01。リロード連携は E-04。

### E-07 デバッガ（ブレークポイント・ステップ・変数表示。VS Code から DAP、MCP からも操作）

- できること: 実行中の Lua を指定行で止め、ステップ実行・コールスタック・ローカル/アップバリュー/`self` の中身を見る。VS Code の「アタッチ」（DAP）と、AI 用の MCP ツール（`lua_debug {op:"break"|"continue"|"step"|"stack"|"locals"|"eval"}`）の両方。
- 実装の見取り図【推測を含む】:
  - **DAP サーバー**: エディタ内に localhost 限定の TCP（既存の MCP ブリッジと同じ流儀。`--background` でも動く）。`initialize/attach/setBreakpoints/threads/stackTrace/scopes/variables/continue/next/stepIn/stepOut/evaluate/disconnect` の最小集合。
  - **フック**: 現在の ScriptBudget は `lua_sethook` を**カウントフック 1 本**で使っている（ScriptBudget.cpp:63-66）。Lua のフックはスレッド（コルーチン）ごとに 1 つ。デバッガは行フックが要るので、**Budget とデバッガを 1 つのフックハンドラへ統合**する（`LUA_MASKCOUNT | LUA_MASKLINE | LUA_MASKCALL | LUA_MASKRET` をデバッグ中だけ追加）。コルーチンは作成時にフックを継承するが、**後から付けたフックは既存のコルーチンに届かない**ので、`task._list` を走査して各 `co` に付ける処理が要る。
  - **時間の扱い**: 一時停止中は ScriptBudget の期限を**停止**（`g_deadline` を延長）し、ゲームのフレームも止める（F1 の `EditorContext::paused` と同じ仕組みが使える。ただし Lua 呼び出しの途中で止まるので、描画/メッセージポンプを回し続けるサブループが要る。DAP は別スレッドでソケットを受け、メインスレッドは「停止中」ループで UI と DAP のコマンドを処理する）。
  - **`debug` ライブラリ**は廃止されているため、ローカル変数の取得はスクリプトからではなく **C API（`lua_getlocal` / `lua_getupvalue` / `lua_getinfo`）をデバッガ内部で使う**（サンドボックスは崩さない）。
  - **安全面**: デバッガの有効化は「エディタ + 明示のスイッチ（設定または `--lua-debug`）+ localhost + 配布ゲームでは無効（ブリッジを起動しない既存方針）」。式の評価（`evaluate`）は `eval_lua` と同じ guarded 扱い・予算つき。
- 既存部品の候補【推測。ライセンス・Lua 5.5 対応は未確認】: actboy168/lua-debug、devcat-studio/local-lua-debugger-vscode、LuaPanda。いずれも PC のプロセスに組み込む前提が異なる（`debug` ライブラリ必須のものが多い＝本エンジンのサンドボックス方針と衝突）。**自作の DAP 最小実装（約 1,500〜2,500 行を想定）を第一候補**とし、プロトコル部分だけ既存の C++ DAP ライブラリを検討する、が現実的。
- 効果: **大**（ゲームを書く人・AI ともに「printf デバッグ」から抜けられる）。手間: **大**。
- 危険: フック統合を誤ると ScriptBudget（安全装置）が壊れる。必ず `LuaSandboxTests` に「デバッガ ON でも無限ループが止まる」「ブレーク中は止まらない」を追加する。停止中にエディタが固まって見える（UI ループの維持が必要）。
- 依存: E-01（ファイル名）、E-04 があると「直して続行」が体験として完成。計測 E-08 と**フック設計を共有**するので一緒に設計する。

### E-08 スクリプトごと・関数ごとの処理時間の計測と表示

- できること:
  - **A. 呼び出し口単位（安い）**: `Guard` が既に開始時刻を取っている。デストラクタで経過時間を加算し、`(所有者=エンティティ+scriptPath, 種別=OnUpdate/OnStart/event:name/task/timer)` ごとに `count / total / max / 直近 N フレームの平均` を保持。リング（1 フレーム分）+ EMA。
     - 出力: ① MCP `perf_stats` に `luaTop`（上位 N 件: スクリプト名・エンティティ名・平均 ms・最大 ms）と `luaTotalMs`・`luaGcMs`・`luaMemKB`、② エディタの Console か「プロファイラ」ペインに表（クリックでそのエンティティを選択）、③ Tracy ビルドでは `ZoneTransientN` にスクリプト名を渡して `Lua/Components` の中を**スクリプト別ゾーン**に分解（`DX12_PROFILE_ZONE_N` は固定名のため、動的名は `tracy::ScopedZone` の transient 版が要る。Tracy ビルドのみ・既定 OFF の方針は維持）。
  - **B. 関数・行単位（統計的）**: ScriptBudget の 1 万命令フックの機会に `lua_getinfo("Sl")` で今の関数/行を**サンプル**して集計（低負荷のサンプリングプロファイラ）。「重い関数ベスト 10」が出る。E-07 のフック統合の上に載せる。
- 効果: **大**（A は特に。「どのスクリプトが重いか」が初めて名指しできる）。手間: A=**小〜中**（ScriptBudget.cpp と ScriptEngine.cpp、`CpuScope`/perf_stats の拡張 ApplicationInternal.cpp:28 付近）、B=**中**。
- 危険: 毎フレームの計測コスト（Guard あたり `now()` 1 回追加。既に 1 回取っているので差分は小さい）。Tracy のゾーン名は文字列の寿命管理が要る。**perf_stats の JSON 形は後方互換（キーの追加のみ）**。
- 依存: A は E-01（名前）のみ。B は E-07 とフック設計を共有。

### E-09 型定義の自動生成と、ずれの検出テスト — P-06

- できること（2 段階）:
  1. **検出（すぐ）**: テスト `LuaDefsDriftTests`（テキスト走査。`LuaApiDocTests` と同じ流儀で GPU・Lua 不要）。`ScriptEngine.cpp` の usertype キー行・`set_function("…")`・`create_named_table` を抜き、`tools/lua-defs/dx12e.lua` の `function Class:name` / `@field` と**双方向**に突き合わせる。例外一覧（allowlist）を明示ファイルに持つ。**先に今の欠け 22 件を埋める**。
  2. **生成（後で）**: 実行中の `lua_State` から名前を列挙（実在する API が真）し、シグネチャ・説明は**束縛の横のメタデータ**（登録ヘルパー `UNO_LUA_FN(name, "sig", "説明", fn)` や LuaBindList の新方式）から出す。出力: `dx12e.lua` / `describe_lua_api` の辞書 / `API_REFERENCE.md` の表。docs/MCP.md:189 の `lua_api.json` 構想を実体にする。**手書きシグネチャ**は残るが、名前の過不足は自動で落ちる。
  3. **配布**: プロジェクトの作成・読込時に `.dx12/lua-defs/*.lua` と `.luarc.json`（`runtime.version` 5.4、`diagnostics.disable: lowercase-global`）、`.vscode/extensions.json` を置く（`src/project/Project.cpp` のテンプレート書き出し付近）。エンジン更新で定義も更新する（バージョンを書いたヘッダコメント）。
- 効果: **中〜大**（検出は小さな手間で恒久的な効果）。手間: 検出=**小**、生成=**大**、配布=**小**。
- 危険: ほぼなし（開発支援のみ）。生成へ移行するとき `McpLuaApi()` の既存文面（日本語の注意書き）を失わないこと。
- 依存: 検出と配布は単独。生成の「実行中の state から列挙」は E-15（ヘッドレス）があるとテストできる。

### E-10 エラーをエディタで分かりやすく（行へ飛ぶ・そのスクリプトだけ止めて直したら再開）— P-07

- できること:
  1. エラー文を構造化して保持: `{file, line, message, stack[], entity, kind}`（E-01 のチャンク名から `file:line:` を取り出す。traceback の各フレームも）。MCP `get_script_errors` に `file/line/stack` を追加（既存キーは維持）。
  2. Inspector・Console・トーストの `file:line` を**クリックで開く**（`code -g file:line` を優先、無ければ既定のエディタ。起動は既存の `ShellExecuteGuarded` 経由）。外部エディタの優先順位を設定に持つ。
  3. エラー状態の表現を統一: コンポーネント（既存）に加え、game.lua `OnUpdate`・`task`・`time`・イベントハンドラも「そのスクリプトだけ停止 → 保存で自動再開」（game.lua の OnUpdate の毎フレーム連続エラーは 1 回目で停止してトースト）。再開は保存（ホットリロード）か Inspector の再開ボタン。
  4. エラーになった**エンティティ名・シーン上の位置**をログへ含める（Event ハンドラの購読元を E-03 で分かるようにする）。
  5. 同一エラーの連続はコンソール側で折りたたみ済みなので、ログ側は初回だけ詳細（既存の折りたたみ機能と重複しないよう確認）。
- 効果: **大**（体験の中心）。手間: **中**（ScriptSection.cpp / ToolbarPanel.cpp / ConsolePanel.cpp / ScriptEngine.cpp / MCP）。
- 危険: 外部エディタ起動の安全性（`ShellExecuteGuarded` 経由・パスはプロジェクト内のみ検証）。
- 依存: E-01（必須）、E-03（イベント/タイマーの所有者）。

### E-11 Luau 系の型注釈・静的チェック（導入判断の材料）

- 事実【確認】: 本エンジンは Lua 5.5 の**整数型と浮動小数型の区別**に依存している（LuaJson.h は「Lua 5.4 の整数型を保つ: 3 は 3、3.0 は 3.0」と明記）。Luau は数値型が double のみ。`sol2` の Luau 対応は限定的との理解【推測。要確認】。
- 論点:
  - Luau へ**移行**すると: 型注釈とアナライザ（`luau-analyze`）、高速な VM、サンドボックス機構（`luaL_sandbox`）、`continue` / 複合代入などの構文が得られる。反面 **VM 差し替え**＝既存の `sol2` 束縛・`LuaJson`・`goto`・整数/`//` 演算・`string.pack`・`utf8` の差、`lua_sethook` ベースの ScriptBudget（Luau は `lua_callbacks` の interrupt）・デバッガ（E-07）・全 `.lua` の検証が丸ごと必要。**大規模な移行で、今の安全化の成果も作り直し**。
  - 標準 Lua 5.5 のまま得られる近い効果: **LuaLS の `---@type` 注釈 + `lua-language-server --check` を CI/テストで実行**（型定義 E-09 が正しければ、存在しない API・引数の型違い・nil 可能性を静的に検出）。AI が書くコードの事前検査としても有効。
- **推奨: Luau へは移行しない**。E-09 + LuaLS の `--check` を「事前検査」として整備する（`dx12_check_lua` MCP ツール: ファイルを LuaLS に通して診断を返す。LuaLS 同梱は配布しないので開発者の PC のみ）。将来 Luau を検討するなら、**独立した調査スパイク（VM を差し替えたビルドで sol2 束縛が通るか、LuaJson の整数区別をどうするか）を 1 本やってから**判断する。
- 効果: LuaLS check=**中**。手間: **小〜中**（外部ツールの起動と診断の整形）。危険: 外部ツール依存（無ければスキップ）。依存: E-09。

### E-12 エンティティの安全な参照・イベントやメッセージの型付け — P-04, P-05（1.4 の穴）

- できること:
  1. `scene:entityById(id)` → `Entity`（世代込み。無効なら `nil`）と、イベントの `sourceEntity` / `otherEntity`（Entity 値）。既存の数値 `source`/`other` は残す（AiDirector など既存コードを壊さない）。
  2. `events:emit` の data に **Entity と（浅い）テーブル**を許す。受け側では Entity は Entity に戻る。送信時にテーブルを**コピー**して渡す（参照共有によるクロスコンポーネントの意図しない書き換えを避ける。大きなテーブルは警告）。
  3. **型つきイベント宣言（任意）**: `events.define("ai.sound", { source = "entity", loudness = "number" })`。開発中は emit/on のペイロードを検査し、宣言の無い名前の購読に警告（タイプミス検出）。宣言から LuaLS の型を生成（E-09 と連携）。
  4. **Transform の寿命**: Lua の `Transform` を生ポインタから `(entity, registry*)` を持つハンドルに変える（アクセスごとに引く）。API は同じ（`t.position` / `t.rotation` / `t.scale`）で、無効なら Lua エラー。§1.4 の【推測】の再現テストを先に書き、確認できたら実施。
  5. **メッセージ（コンポーネント間）**: `entity:getScript("Health")`（その `self` テーブルを返す。無ければ nil）と、`entity:send("TakeDamage", {amount = 3})`（相手の `OnMessage(self, name, data)` を呼ぶ。同フレーム内のキューで再入を避ける）。Unity の `GetComponent` / `SendMessage` 相当。
- 効果: **大**（コンポーネント間の疎結合が実用になる）。手間: **中〜大**（ScriptEngine.cpp の events・Entity・Transform 束縛、`EngineEvent::Value` の拡張 `engine/core/EventBus.h`）。
- 危険: `EventBus` は C++ の他の用途でも使われる（互換のためテーブルは Lua 側のサイドテーブルに置き、EngineEvent には id だけ持たせる等で C++ 側の変更を最小化する）。Transform の置き換えはパフォーマンスに触れるので E-08 の計測を前後で取る。
- 依存: E-03（購読の所有者）、検証は E-15。

### E-13 Lua の GC の調整（世代別 GC・フレームごとの段階的 GC）とフレームの揺れ — P-09

- 方針: **計測 → 調整**の順。
  1. 計測（小）: `lua_gc(LUA_GCCOUNT)` を `perf_stats` に（`luaMemKB`）、GC の所要時間を `lua_gc(LUA_GCSTEP)` の呼び出し前後で測る（`luaGcMs`）。Play 中のフレーム時間の p99 と GC の相関を取る。
  2. 調整（中）: 候補を**ヘッドレスのベンチ**（E-15）で比較してから既定を決める。
     - (a) 世代別（`LUA_GCGEN`）: 短命なテーブル（イベント引数・Vec3・ids テーブル）が多い用途に向く。5.4 系の世代別 GC は不具合修正が重ねられてきたが、**5.5 での安定度は実測で確認**【推測】。
     - (b) 自動 GC を止め（`LUA_GCSTOP`）、毎フレームの末尾に**時間予算つきの `LUA_GCSTEP`**（例 0.3〜0.5 ms）+ メモリが閾値を超えたら通常動作へ戻す安全弁。シーン切替・Stop は state を作り直すので全回収の機会は既にある。
     - (c) 現状維持（incremental の `pause/stepmul` 調整のみ）。
  3. 上限（中）: 割り当て関数に**メモリ上限**（既定 512MB 程度、設定可）を持たせ、超過は `LUA_ERRMEM` で Lua エラーにしてスクリプトを止める。`collectgarbage` はスクリプトに「count」「step」だけ許し、`stop` / `generational` / `incremental` などの**モード変更は拒否**する薄いラッパーに差し替える（サンドボックスの拡張。`sol::state` を `lua_newstate` の割り当て関数つきで作る方法は sol2 側の対応を要確認【推測】）。
- 効果: 計測=中、調整=**中（効くのは大量スクリプトのとき）**、上限=**中**（サンドボックスの完成）。手間: 計測**小**、調整**中**、上限**中**。
- 危険: GC 停止方式は設計を誤るとメモリが膨らむ（安全弁必須）。世代別は不具合時に切り戻せる設定にする。
- 依存: E-08（計測の出力先）、E-15（ベンチ）。

### E-14 毎フレームの呼び出しの軽量化と `findEntity` の索引 — P-09

- できること: ①コンポーネントの `OnUpdate`（と `OnStart`）の関数参照を初期化時に 1 回だけ取り出して保持する（`raw_get` と `protected_function` の毎フレームの構築をやめる）、②`self.transform` は E-12 のハンドル化で毎フレームの再代入を不要にする、③`targets` ベクタをメンバで再利用、④`scene:findEntity(name)` を**名前 → entity の索引**（`Scene` の NameTag 追加・変更・削除で更新。同名は最初のものを返す現行仕様を維持）に、⑤prelude の `__time_tick` の一時テーブルを使い回す。
- 効果: 数字次第（**計測前は「中」と見込む**）。手間: **中**（ScriptEngine.cpp:4786-4850、Scene.cpp、prelude）。
- 危険: 名前索引は `NameTag` のリネーム経路（エディタ・MCP・Lua・Undo）すべてを漏れなく通す必要がある（`scene:findEntity` の誤答は致命的）。→ **名前索引は後回しにし、まず計測 E-08 で本当に問題かを確認**する。
- 依存: E-08（先に計測）、E-12（Transform ハンドル）。

### E-15 テストの仕組み（ゲームのロジックを Lua で単体テストする・ヘッドレス実行）

- できること（3 層）:
  1. **ScriptEngine ヘッドレス・フィクスチャ**: CMake の `Scripting` ターゲット（src/scripting/CMakeLists.txt）にリンクする `LuaGameTests`。`Scene`（CPU のみ・`registry` だけ使う）+ `ScriptEngine::Initialize(scene, nullptr, nullptr, nullptr, nullptr, assetsDir)` で最小限を起動し、`CallOnUpdate`/`UpdateAttachedScripts` を決まった `dt` で回す。**実現性は L1 の最初の確認作業（スパイク）で確かめる**: `Initialize` が `input/camera/audio/physics` の null を許すか、`scene:spawn` が cmdList を要るか（`net.spawn` のコメントは InstantiatePrefab が cmdList を要すると書いている ScriptEngine.cpp:2860）。通らなければ**フォールバック**として prelude を `.lua` ファイルへ外出し（P-11）し、素の `sol::state` + スタブ束縛（`scene`/`input` のモック）で prelude とゲームのロジックをテストする。
  2. **Lua 側のテスト記法**: `assets/tests/*.test.lua`（`describe/it/expect/spy` を持つ小さな `test` モジュール。E-06 の `require` で供給）。`time.step(n, dt)`（決定論の時間送り）、`input.press("W", frames)`（仮想キー。MCP の `key_down` と同じ仕組み）、`expect(entity.transform.position.x):near(5, 0.01)`。
  3. **実行口**: `DX12Engine.exe --lua-test <project>`（既存の `--validate` と同様のヘッドレス。GPU を使わない範囲）と、MCP `dx12_lua_test {path?}`（結果 JSON: passed/failed/errors[file:line]）。ctest には golden のサンプルプロジェクトを回す 1 本を載せる。
- 効果: **大**（P-01/P-03/P-04 の再発防止、E-12/E-13 の検証にも必須。docs の例がコンパイルされる cookbook も実現）。手間: 1 層目=**中（スパイク含む）**、2 層目=**中**、3 層目=**中**。
- 危険: ScriptEngine が `Application` 側のコールバックを大量に前提している場合、モックが肥大する（スパイクで見極め）。
- 依存: なし（他案の検証基盤になる）。

### E-16 新しい人向けのテンプレートと、よくある書き方のスニペット

- できること:
  1. **プロジェクトテンプレートの game.lua / コンポーネントの雛形**を整える（現状は `OnUpdate(dt)` の空スタブ。Project.cpp:98 のテンプレートが `templates::GetFiles` から出す）。P-12 のシグネチャの違いを雛形のコメントで明示。
  2. **コンポーネント雛形集**（`assets/components/` か「新規スクリプト」ダイアログの選択肢。Ctrl+L の `ctx.showNewScriptDialog` EditorCommands.cpp:275 に載せる）: `Pickup`（取る → events + SE）、`Door/Switch`、`Health + TakeDamage`（E-12 のメッセージ）、`Patrol`（nav）、`Spawner`（task + 生成）、`Checkpoint`、`HudScore`（UI）、`Timer/Cooldown`。すべて `properties` 宣言つき。
  3. **スニペット**: VS Code の `.code-snippets`（`on-start`、`component`、`task-sequence`、`events-on`、`prop-float` …）を `.dx12/lua-defs/` と一緒に配布（E-09 の配布と同じ経路）。
  4. **AI 向けクックブック** `docs/LUA_COOKBOOK.md`: 各レシピ（短い完全なコンポーネント）を **E-15 のヘッドレステストで実行して検証**する（文書が実装とずれない）。
- 効果: **中**。手間: **小〜中**。危険: ほぼなし。依存: 雛形の検証に E-15、スニペット配布に E-09(3)、メッセージ系の雛形に E-12。

### E-17 API の穴埋め（親子・プレハブ生成・破棄・検索・コンポーネントの読み取り）— P-05

- できること: `entity:setParent(p)` / `entity.parent` / `entity:children()`、`scene:instantiate("prefabs/X.prefab", pos, rot?)`（フレーム境界で生成。戻りは非同期になるので `scene:instantiate(path, pos, function(e) … end)` か `Entity` のプレースホルダ）、`entity:destroy(delay?)`、`scene:findAll(name|tag)`、`entity:get("light" | "rigidBody" | "boxCollider" | "camera"…)`（読み取り専用のスナップショットテーブル。書き込みは既存の専用メソッド）。
- 効果: **大**（ゲームを書く人・AI が最初にぶつかる壁）。手間: **大**（各 API 個別。**新規は `bind/*.cpp` + LuaBindList.inc の登録表へ追加し、ScriptEngine.cpp は増やさない**）。
- 危険: プレハブ生成は cmdList を要するのでフレーム境界キュー（`pending*` の既存方式）に乗せる。Undo・Play 中の生成のシーン JSON スナップショットへの影響（Stop で消える）は既存の `scene:spawn*` と同様のはず【推測】。
- 依存: E-09 検出（追加したら型定義が必須になる）、E-19。

### E-18 エラー時の安全網の拡充（サンドボックスの仕上げ）

- できること: ① C 関数の暴走対策: `string.rep` / `string.format` / `table.concat` / `string.gsub` の**結果サイズ上限**をラッパーで課す（フックが届かない関数）、② `string` のメタテーブルや `_G` の書き換えを**コンポーネント間で干渉しにくく**する（共有 string メタテーブルの変更を禁止。`setmetatable` はそのまま）、③ E-13 のメモリ上限と `collectgarbage` の制限。
- 効果: **中**（配布物・AI 生成コードの安全性）。手間: **小〜中**（ScriptSandbox.cpp と `LuaSandboxTests` に追加）。危険: 正当な大きな文字列処理（セーブの JSON など。`LuaJson` は C++ 側）を止めないよう、上限を十分大きく（既定 64MB）、設定可にする。依存: E-13(3)。

### E-19 ScriptEngine.cpp の分割と prelude の外出し — P-11

- できること: ①新規 API は `bind/*.cpp` + `LuaBindList.inc`（既に仕組みあり）へ。②既存の束縛も分野ごと（scene/entity/physics/input/camera/time/events/net…）に**機械的に**移す（挙動を変えない）。③prelude を `src/scripting/lua/prelude/*.lua` に外出しし、CMake の組み込みスクリプト（`.lua` → `.inc` 生成）で埋め込む。これで prelude を LuaLS で lint でき、素の `sol::state` でテストでき、diff が読める。
- 効果: **中**（他案の前提の一部・衝突削減）。手間: **大**だが機械的（数日に分割できる）。危険: 移動のみで挙動は変えない方針。ODR（`SOL_ALL_SAFETIES_ON` を TU 間で揃える。bind/Post.cpp の static_assert を踏襲）。
- 依存: なし。E-15 のフォールバック（prelude 外出し）と共通。

---

## 4. おすすめの進め方

三段階。各段階は独立して価値があり、前の段階の成果が次の前提になる。ビルドが重いので、各項目は「関連テストだけ」を回し、統合時に全体を 1 回回す。

| 段階 | 主題 | 含む案 | 目安 |
|---|---|---|---|
| **L1** | 黙って壊れる所を直し、診断を読めるようにし、テストの足場を作る | E-01, E-02, E-03（購読とタイマー・タスクの所有者）, E-09(1)(3) 検出と配布, E-15 の 1 層目（スパイク + 最小フィクスチャ） | 約 1〜1.5 週（coder 2 体並行可） |
| **L2** | Play 中に直して続行できる開発体験 + 計測 + 通信 | E-04, E-06, E-08(A), E-10, E-12, E-15 の 2・3 層目, E-16, E-17 の一部, E-19 の新規分 | 約 3〜4 週 |
| **L3** | デバッグと性能の仕上げ | E-07, E-08(B), E-13, E-14, E-18, E-09(2) 生成, E-11 の LuaLS check, E-05 | 約 3〜4 週 |

### 4.1 L1（すぐ実装の依頼に使える細かさ）

目標: 「P-01〜P-03 の黙って壊れる所を直し、エラーの出処がファイル名になり、型定義のずれが CI で落ち、Lua のゲームロジックをテストできる足場がある」。

**作業の順序と並列**: L1-0（スパイク）→ L1-A（チャンク名）→ L1-B/L1-C は L1-0 の成果（テスト基盤）を使って並列。L1-D は独立で、最初から並列に走らせてよい。

#### L1-0 ヘッドレス・フィクスチャのスパイクと最小テスト基盤（E-15 の 1 層目）

- 目的: `ScriptEngine` を CPU のみで起動して、P-01/P-03 を再現し、以降の修正のテストにする。**まず「できるか」を 0.5〜1 日で確かめ、結果を計画書に追記**。
- 触るファイル:
  - 追加: `tests/lua_game_test.cpp`、`tests/lua_game_fixture.h`（`LuaGameHost`）。
  - 変更: `tests/CMakeLists.txt`（`if(TARGET Scripting)` で `LuaGameTests` を追加。`PhysicsSystemTests`（tests/CMakeLists.txt:907-916）と同じ作法。リンクに `Scripting` と、必要なら `Scene`/`ECS`）。
- インターフェース案:
  ```cpp
  // tests/lua_game_fixture.h
  class LuaGameHost {
  public:
      LuaGameHost();                                  // Scene（CPU のみ）+ ScriptEngine + EventBus を作る
      Entity AddEntity(const std::string& name);      // NameTag + Transform
      void   Attach(Entity e, const std::string& scriptPath, const std::string& luaSource);  // 一時 assets/ に書いて LuaScript を付ける
      void   LoadGameLua(const std::string& source);  // 一時 game.lua
      void   Play();                                  // Application の Play 開始と同じ順序を再現（E-02 の後は BeginPlay→LoadGameScript→OnPlayStart）
      void   Step(int frames, float dt = 1.0f / 60);  // CallOnUpdate → UpdateAttachedScripts → UpdateTriggers → m_eventBus.Flush
      std::string Eval(const std::string& code);      // EvalLua
      ScriptEngine& Engine();
  };
  ```
  `Play()` の順序は Application と**同じ関数を共有**するのが理想（`ScriptEngine` の入口を 1 関数 `ScriptEngine::BeginGame(...)` にまとめ、Application とテストの両方から呼ぶ）。スパイク段階では Application の手順を写してよい。
- スパイクで確かめること: ①`Initialize` が input/camera/audio/physics の null を許すか、②`WireScriptCallbacks` が要るか（最小の `SetEventBus` だけで足りるか）、③`Scene` が cmdList なしで `registry` とエンティティ作成だけ使えるか、④一時ディレクトリへ書いた `.lua` を `vfs`（ディスクモード）が読むか（`PathResolver::AssetsDir()` の設定）。
- 通らなかったとき: フォールバック = prelude の外出し（E-19 の 3 のみ）+ 素の `sol::state`（`ApplySandbox` + `RegisterFs` + `scriptbudget::Install` + スタブ `scene`/`events`）。この場合 P-01 の再現は Application 側の順序のテストにならないため、E-02 は実機確認 + コードレビューで担保し、その旨を明記する。
- 受け入れ条件: `ctest -R LuaGameTests` が通る。最初のテスト 3 本（下記）が**現状のコードで失敗する**ことを確認してから L1-B/L1-C で緑にする（先に赤を見る）。
  1. `GameLuaOnStartSubscriptionsSurvive`: game.lua の `OnStart` で `events:on("x", f)`、`time.after(0.1, g)`、`task.spawn(h)` を張る → `Play()` → `events:emit("x")` と `Step(10)` で `f`/`g`/`h` が動く（P-01。現状は赤）。
  2. `ComponentReloadDoesNotDuplicateSubscriptions`: コンポーネントの `OnStart` で `events:on("x", …)` → `ReloadAllScripts()` → `Step(1)` → `emit("x")` で呼ばれる回数が **1 回**（P-03。現状は 2 回で赤）。
  3. `ErrorMessageContainsScriptPath`: 実行時エラーの `errorMessage` が `components/Foo.lua:N:` で始まる（P-02。現状は `[string "…"]` で赤）。
- 手間: **中**（スパイク込み。0.5〜1 日で可否判断、通れば +1〜2 日）。
- **スパイク結果（2026-12-13）: できた。フォールバック不要。**
  - ①`ScriptEngine::Initialize(&scene, nullptr, nullptr, nullptr, nullptr, assetsDir)` は input / camera / audio / physics の null で通る（束縛は null ポインタを nil として登録するだけ）。②`WireScriptCallbacks` は不要。`SetEventBus(&bus)` だけで `events:*`・`__time_tick`・`task` が動く（`Logger::Init` も不要＝ログは無音）。
  - ③`Scene` は `std::make_unique<Scene>()` だけで registry とエンティティ作成（`reg.create()` + `NameTag` + `Transform`）が使える（cmdList / device 不要）。`scene:remove(e)` も registry の destroy だけで動く。コンパイルには `renderer/Mesh.h` の先読みが要る（Scene のメンバ `unique_ptr<Mesh>` の破棄）。
  - ④一時ディレクトリ（`%TEMP%/luagame_*/assets,scripts`）に `.lua` を書き、`PathResolver::Initialize(false)` + `SetProjectRoot(dir)` で vfs（ディスクモード）がそこから読む。`PathResolver::GameLuaPath()` も効く。
  - `ScriptEngine::AttachScriptToEntity` は `m_scene` を使うので、Play 前にも 1 度 `Initialize` が要る（エディタ起動時と同じ）。
  - 実装: `tests/lua_game_fixture.h`（`LuaGameHost`）+ `tests/lua_game_test.cpp`（`LuaGameTests`。CMake は `LuaBindingRegistryTests` と同じ `if(TARGET Scripting)` の作法で `Scripting` をリンク）。
  - `Play()` の順序は **Application の写し**（`ApplicationScene.cpp` の Play 開始と同じ `Initialize → SetEventBus → BeginPlay → LoadScript+CallOnStart → OnPlayStart`）。`WireScriptCallbacks` / `LoadGameScript` が `Application` のメンバなので `ScriptEngine::BeginGame` のような共通入口にはできなかった（順序を変えるときは両方を直す。フィクスチャ冒頭のコメントにも明記）。
  - 赤の確認: 最初の 3 本（`GameLuaOnStartSubscriptionsSurvive` / `ComponentReloadDoesNotDuplicateSubscriptions` / `ErrorMessageContainsScriptPath`）は修正前のコードでそれぞれ失敗した（P-01: 全部 0、P-03: 購読 2 回、P-02: `[string "…"]`）。

#### L1-A チャンク名の付与（E-01）

- 触るファイル: `src/scripting/ScriptEngine.cpp` の以下の読み込み箇所（行は調査時点）:
  - 288-292 `InitializeLuaScriptInstance`: `lua.safe_script(code, *env, sol::script_pass_on_error, "@" + ls.scriptPath)`（`safe_script_file` の経路も同様。`safe_script_file` は自動で `@ファイル名`）。
  - 4105-4106 `LoadScript`（game.lua。相対化したパス `scripts/game.lua` か `game.lua`）、4123 `LoadScriptFromString`（`chunkName` 引数を今は無視している → 使う）、4375 `ParsePropertySchema`、4568 `CheckLuaSyntax`（`m_lua->load(code, "=syntax-check")`）、EvalLua（`=eval_lua`）。
  - prelude（4071）は `=prelude`。
- 受け入れ: L1-0 のテスト 3 が緑。ScriptBudget の「長時間戻らない」メッセージの `where` が従来どおり（`label` 優先）で変わらないこと（`LuaSandboxTests`）。`grep '\[string'` で依存した箇所が無いこと（MCP の TS 側と tests）。
- 手間: **小**（半日）。

#### L1-B Play 開始順序の修正（E-02）

- 触るファイル:
  - `src/scripting/ScriptEngine.{h,cpp}`: `BeginPlay()` を新設（`m_timeElapsed…=0`、`__time_reset`、`m_eventBus->Clear()`、`m_aiSystem->Clear()` を `OnPlayStart` の冒頭から移す）。`OnPlayStart` は残りのみ（パーティクル/Sprite/Trigger の初期化とコンポーネント初期化）。
  - `src/core/ApplicationScene.cpp`: Play 開始（1714-1724）とランタイムのシーン切替（668-688）の呼び順を `Initialize → WireScriptCallbacks → BeginPlay → LoadGameScript(true) → m_eventBus.Clear() の削除（BeginPlay が担当）→ OnPlayStart`。`m_uiSystem->ResetRuntimeState` など他の初期化の位置は動かさない。
- 受け入れ: L1-0 のテスト 1 が緑。実機（MCP の `lua_step` / `play`）で game.lua の `OnStart` に `events:on` + `time.every` を書いたプロジェクトが Play 開始から動く。`tests/golden` の UI テストと `hardware/lab` のスクリプトに回帰が無い（`run_ui_tests.bat`）。
- 危険と確認: game.lua の `OnStart` が `time.setScale` を呼ぶ現行プロジェクトの有無（調査時点の `.lua` 25 本に該当なし）。
- 手間: **小〜中**（1 日）。

#### L1-C 所有者つき購読・タイマー・タスク（E-03）

- 触るファイル:
  - `src/ecs/Components.h`（`LuaScript` に所有物の記録。`std::shared_ptr<void>` で隠すか、`std::vector<uint32_t> ownedSubs` のような純データ。シーン保存の対象外であること＝ランタイム専有欄）。
  - `src/scripting/ScriptEngine.{h,cpp}`: `m_currentOwner`（`entt::entity`）。`InitializeLuaScriptInstance`・`UpdateAttachedScripts` の Guard 周辺で設定/復元。`events:on`（2691）の購読 id を所有者へ記録。`ReloadScript`（4454）・`DetachScriptFromEntity`・`OnPlayStop`・`Shutdown` で `EventBus::Off`。
  - prelude の `time.after/every`・`task.spawn` に `__owner()`（C++ が `m_currentOwner` の整数 id を返す）を使った owner フィールドを追加し、`__time_cancel_owner(id)` / `task.cancelOwner(id)` を C++ から呼べるようにする。`time.after(sec, fn, opts)` の `opts.global=true` で所有者なしにする。
  - 任意の `OnDestroy(self)` を、解除の直前に呼ぶ（無ければ何もしない）。
  - エンティティ削除時の解除: `registry.on_destroy<LuaScript>().connect<…>`（entt のシグナル）か、`UpdateAttachedScripts` の毎フレーム掃除。**まずシグナル方式を試し、`ls.env` の破棄順（Shutdown の既存コメントにある lua_State との破棄順問題 ScriptEngine.cpp:5070-5083）に触れないこと**。
- 受け入れ: L1-0 のテスト 2 が緑。追加テスト `RemovedEntityTimersStop`（`scene:remove(e)` 後に所有 `time.every` が止まる）、`DisabledScriptPausesOwnedTimers`（`enabled=false` で止まり再有効化で再開）、`GlobalTimersAreNotOwned`。`dx12_get_script_errors` と `ReloadAllScripts` の従来動作が変わらない。
- 手間: **中**（2〜3 日）。

#### L1-D 型定義のずれ検出テストと配布（E-09 の 1 と 3）

- 触るファイル:
  - 追加: `tests/lua_defs_drift_test.cpp`（`LuaApiDocTests`＝tests/lua_api_doc_test.cpp の `CollectUsertypeKeys` を共通化するか写す。**双方向**: ①`ScriptEngine.cpp`/`ScriptEngineAi.cpp`/`ScriptAudioBindings.cpp`/`ScriptSaveBindings.cpp`/`bind/*.cpp` の usertype キー・`set_function("名")`・`create_named_table("名")` が `dx12e.lua` に在る、②`dx12e.lua` の関数・フィールドが実装に在る）、`tools/lua-defs/drift_allowlist.txt`（意図的な例外。理由つき）。
  - 変更: `tests/CMakeLists.txt`（`LuaApiDocTests` の隣に追加。CMake に `ctest -R LuaDefsDrift`）。
  - 変更: `tools/lua-defs/dx12e.lua` に §1.8 の欠け 22 件を追加（型・説明は `describe_lua_api` の文面〔ApplicationInternal.cpp:705, 775-777, 858〕を流用）。`README.md` の運用ルールに「テストが落ちる」旨を追記。
  - 配布: `src/project/Project.cpp`（テンプレート書き出し付近 80-125 行）に、`.dx12/lua-defs/` へ 2 ファイルをコピーする処理（エンジンの `tools/lua-defs` はビルド成果物へ同梱する必要がある。`installer/build.ps1`・CMake の post-build コピーを確認）と `.luarc.json` / `.vscode/extensions.json` の出力。既存プロジェクト向けに「ツール > Lua の型定義を配置」のコマンドを追加（`EditorCommandTable.h` に登録）。
- 受け入れ: ①今の `dx12e.lua` を直す前は `LuaDefsDriftTests` が欠け 22 件を名指しして**落ちる** → 直して通る。②新規プロジェクトを作ると `.dx12/lua-defs/dx12e.lua` が在る（`tests/` の project 作成テスト or 手元確認）。③意図的に `ScriptEngine.cpp` へダミー束縛を足すと落ちる。
- 手間: **小〜中**（1.5〜2 日）。

#### L1 の統合と完了条件

- 統合時に 1 回: `LuaGameTests` `LuaSandboxTests` `LuaJsonTests` `LuaApiDocTests` `LuaBindingRegistryTests` `LuaDefsDriftTests` `ScriptUdpTests`、`run_ui_tests.bat`（golden）、`DX12Engine.exe --validate` のサンプル。
- ドキュメント: `docs/SCRIPTING.md`（Play 開始順序・`OnDestroy`・`time.after` の所有者・シグネチャ表）、`docs/SCRIPT_COMPONENTS.md`、`docs/API_REFERENCE.md`、`docs/MCP.md`（エラー文面）、`tools/lua-defs/README.md`。
- 片づけ: 一時プロジェクト（テストが `%TEMP%` に作る assets）はテスト終了時に削除（`saferm::RemoveAll` を使う。CLAUDE.md の規約）。

### 4.2 L2 の見取り図（詳細は L1 完了後に別途分解）

| 順 | 内容 | 受け入れの目安 |
|---|---|---|
| 1 | E-04 状態を引き継ぐホットリロード | ヘッドレステスト: 状態つきコンポーネントを `Step` 後に差し替え → `self.hp` が残る・構文エラー時は旧版が動き続ける・`OnReload` が呼ばれる。実機: MCP で Play 中に `.lua` を更新 |
| 2 | E-06 `require` | `LuaSandboxTests` に追加: 外へ出られない（`../`・絶対・`\`・リンク）・循環検出・キャッシュ・pak（game.unopak）から読める。モジュール更新で依存コンポーネントが再読込 |
| 3 | E-08 A 計測 + perf_stats の `luaTop` | `dx12_perf_stats` に `luaTop[]`。Console の表。サンプルプロジェクトで「重いスクリプトを名指しできる」を MCP から確認 |
| 4 | E-10 エラー体験 | `get_script_errors` に `file/line/stack`。Inspector/Console の `file:line` クリック。game.lua の OnUpdate の連続エラーが 1 回で止まり、保存で再開 |
| 5 | E-12 Entity/イベント/メッセージ | `scene:entityById`、`sourceEntity`、`emit` のペイロード、`entity:getScript`/`send`。Transform ハンドル化の前後で E-08 の数字が悪化しない |
| 6 | E-15 の 2・3 層目 | `--lua-test` と `dx12_lua_test`。golden に 1 本。cookbook の例がテストで実行される |
| 7 | E-16 テンプレート・スニペット・cookbook | 新規プロジェクトの雛形に `properties` つき部品が揃う。cookbook の全レシピが緑 |
| 8 | E-17 API 穴埋め（親子・instantiate・destroy・findAll） | 各 API にヘッドレステスト + 型定義 + 辞書 + docs（E-09 が落とす）|

#### 4.2.1 L2a（実行時）の実装記録（E-04 / E-06 / E-12 / E-17 と呼び方の統一）

- **設定の置き場所（D-4 / D-5）**: `.dx12proj` は `Project::Save` が既知のフィールドだけを書き直すので、別ファイル **`assets/scripting.json`**（`{"hotReload":"preserve"|"restart","modulePaths":[...]}`）にした。assets の中なので配布（game.unopak）でも vfs で読める。**無い = restart（既存プロジェクトは挙動不変）**。新規プロジェクトは `Project::CreateDefaultStructure` が `{"hotReload":"preserve"}` を書く。読み込みは `ScriptConfig.{h,cpp}`（純関数）。
- **E-04 の購読・タイマー・タスク（L1-C の所有物）の扱い — 決定**: preserve では旧版の関数を握ったクロージャが残る（古いコードのまま動く = 「直したのに効かない」）。選択肢は ①常に全解除して自動で `OnStart` 相当を再実行 / ②常に残す / ③`OnReload` の有無で分ける。**③を採用**: 新しい版に `OnReload(self)` が**ある**ときは所有物を**全解除**してから `OnReload` を呼ぶ（張り直しは利用者が書く。`OnStart` と同じ内容を関数にまとめれば済む）。**無い**ときは残す（旧版のコードで動き続ける。`OnUpdate` など毎回 env から引く関数だけ新しくなる）。理由: 「何が起きるか」が `OnReload` の有無という 1 点で説明でき、①のように `OnStart` を暗黙に再実行すると状態を保つ意味（二重初期化）が壊れる。トップレベルで張られた購読は、`OnReload` が無い版では取り消す（旧版の分と二重になるため）。構文・実行時エラーは旧版を動かし続け、トップレベルが途中まで張った購読も取り消す。`OnStart` 前・`loadError`・パス無しは preserve できないので従来の作り直しへ落とす。Inspector の Reload ボタンと `ReloadAllScripts` は常に作り直し。実装は `ScriptEngineModules.cpp`（`ReloadScriptPreserving`）。
- **E-06 `require`**: `ScriptRequire.{h,cpp}`（エンジン非依存。`LuaSandboxTests` が直接ビルドして検証）。探索先は `modules/` → `lib/` → `modulePaths`。名前は `.` と `/` が区切りで、空の要素（`..`・絶対・前後の区切り）・`\`・`:`・制御文字を拒否し、`ValidateAssetRelPath` を通す。読み込みは vfs（pak 可）+ `AssetPathStaysInside`（シンボリックリンク拒否）。キャッシュは Lua レジストリ（assets 相対パスがキー）。モジュール → 使うコンポーネント / 別モジュールの逆引きをエンジンが持ち、`ReloadChangedScripts` で mtime を見て、更新されたモジュールとそれに依存するモジュールのキャッシュを捨て、使うコンポーネントを preserve / restart の設定に従ってリロードする。
- **E-12**: `events:emit` は Entity・Vec3・浅いテーブルを受け、テーブルは `ScriptPayload` でコピーして受け手ごとに作り直す（整数は整数のまま）。`source` / `other` に Entity を入れる・C++ が `source` / `other` を付けると `sourceEntity` / `otherEntity` が付く（数値 id は従来どおり）。`scene:entityById`（世代つき）、`entity:getScript(name?)`、`entity:send` + `OnMessage`（キューに積み、`UpdateAttachedScripts` と `OnPlayStart` の最後に配信）。
- **E-17**: 既存と同等のものは作らず名前だけ揃えた（`destroy` は `scene:remove` と同じ後始末、`findAll` は `queryByTag` の Entity 版）。`setParent/getParent/children` は `xform::Reparent`（エディタと同じ式）。`scene:instantiate` はプレハブ生成に cmdList が要るのでキューに積み、`Application` がフレーム境界（`net:spawn` の隣）で `ProcessPendingInstantiates()`。
- **呼び方の統一**: `bind/CallStyle.cpp` の `ApplyDualCallStyle`（prelude の後に 1 回）。ドット流儀のモジュール（`hw` `actions` `time` `Sequence` `shader` `nav` `ai` `fs` `save` `post` `ssao` `taa`〔`taa.v2` 含む〕`task` `Lighting` `FX` `vfx` `uifx` `Anim` `Flick`）は先頭が自分自身なら捨て、コロン流儀（`display` `ui` `fx` `events` `net`）は先頭が自分でなければ足す。関数を包むだけで C++ 側は変えない。**新しいモジュールを足したらこの表にも足す**。`LuaRuntimeTests` の `ModulesAcceptBothCallStyles` が両方の呼び方を見張る。`scene` `input` `camera` `physics` `audio` はユーザー型のメソッドなので従来どおりコロンのみ。
- **L1 の食い違いの解消**: `save.read` の戻り値（成功 `data, info` / 失敗 `nil, err, info`）を docs と型定義に明記。`audio:playSpatial` が ID を返す（`playSpatialId` と同じ。互換）。`taa.v2` を `LuaDefsDriftTests` の型検査の対象にした（`create_named` の入れ子テーブルと `TaaV2Api` の対応）。

### 4.3 L3 の見取り図

| 順 | 内容 | 受け入れの目安 |
|---|---|---|
| 1 | E-13 GC の計測と調整、メモリ上限 | ベンチ（ヘッドレス）で既定案 (a)(b)(c) を p99 フレーム時間と GC 時間で比較し、既定を決める。メモリ上限で `string.rep` 暴走が Lua エラーになる |
| 2 | E-14 軽量化（関数参照の保持・索引） | 計測の前後で 1,000 エンティティの `Lua/Components` ms が下がる。`findEntity` の索引は Undo/リネーム経路のテストつき |
| 3 | E-07 デバッガ（DAP + MCP） | VS Code の「アタッチ」でブレーク・ステップ・変数・`self` が見える。ブレーク中に ScriptBudget が誤作動しない。デバッガ ON でも無限ループが止まる。MCP の `lua_debug` で AI がスタックと変数を取れる |
| 4 | E-08 B サンプリング・プロファイラ | 「重い関数ベスト 10」と行が出る |
| 5 | E-18 サンドボックスの仕上げ | `string.rep` 等のサイズ上限、`collectgarbage` の制限のテスト |
| 6 | E-09(2) 型定義の生成 | `dx12e.lua` / 辞書 / docs の表が 1 つの元データから生成され、手書きと差異が出ない |
| 7 | E-11 LuaLS `--check` の MCP ツール（`dx12_check_lua`） | AI が書いたコンポーネントの API 名・引数の誤りを Play の前に検出 |
| 8 | E-05 game.lua のその場更新 | opt-in の設定。`Game = Game or {}` の流儀で状態が残る |

---

## 5. 決めてもらうこと

| # | 論点 | 選択肢 | 推奨 | 理由 |
|---|---|---|---|---|
| D-1 | Lua の系統 | (a) 標準 Lua 5.5 のまま / (b) Luau へ移行 / (c) 5.5 のまま、静的検査は LuaLS | **(c)** | 整数型の区別（LuaJson・セーブ）・sol2 束縛・ScriptBudget・今回の安全化が全部 Lua 5.5 前提。Luau は VM 差し替えで影響が大きい。型注釈の恩恵は LuaLS の `---@` + `--check` で近い所まで取れる。Luau は別途スパイク 1 本で再評価（E-11） |
| D-2 | デバッガ | (a) 自作 DAP（最小集合）/ (b) 既存のデバッガ部品を組み込む / (c) 作らず printf と MCP の `lua_step` / `eval_lua` で済ませる | **(a)**（L3） | 既存部品は `debug` ライブラリ必須のものが多くサンドボックス方針と衝突。DAP の最小集合は規模が見える。(c) は L1〜L2 の間の暫定として既に成立 |
| D-3 | game.lua OnStart の順序変更（E-02） | (a) 直す（OnStart の効果を残す）/ (b) 現状を仕様として文書化 | **(a)** | 黙って効かないのは仕様として説明できない。変更で壊れる既存プロジェクトは今回の調査範囲では見当たらない。**他のプロジェクト（ユーザーのゲーム）に game.lua `OnStart` の依存が無いか、着手前に確認してほしい** |
| D-4 | コンポーネントのリロード時の `OnStart`（E-04） | (a) 再実行しない・`OnReload` を呼ぶ（状態を保つ）/ (b) 現状どおり再実行 / (c) プロジェクト設定で選べる | **(c)、既定は (a)**（新規プロジェクトだけ。既存は (b)） | 互換と体験の両立。既存の「保存すると初期化される」を前提にしたスクリプトを壊さない |
| D-5 | `require` の探索先とモジュールの環境 | (a) `modules/`・`lib/` を既定 + 設定で追加 / (b) assets 全体を許す。モジュールは (i) 共有 globals（状態共有）/ (ii) モジュールごとに隔離 env | **(a) + (i)** | 配布（pak）・誤読込の防止・Lua の慣習に合う。(ii) は共有ユーティリティが使いにくい |
| D-6 | 計測の常時オン | (a) 常時 ON（Guard の差分のみ）/ (b) 「プロファイラ」ペインを開いたときだけ ON | **(a) 軽量版（A）常時 + (b) サンプリング版（B）** | A は既に取っている時刻の差のみで常時でも軽い見込み。B はコストがあるのでオンデマンド |
| D-7 | GC 方針 | (a) incremental 調整のみ / (b) 世代別 / (c) 自動停止 + 時間予算つき手動ステップ | **まず計測、結論は L3 のベンチで決める**（仮の本命は (c)、ただし安全弁と上限つき） | 5.5 の世代別の安定度と、このエンジンの実負荷が未計測 |
| D-8 | メモリ上限の既定 | 256MB / 512MB / 1GB / 無制限 | **512MB**（設定可） | VRAM 8GB クラスの PC を想定すれば十分大きい。暴走だけ止めたい。どの値が妥当かはクックブックやサンプルの実測で補正 |
| D-9 | エラー時の外部エディタ | (a) VS Code（`code -g`）優先で無ければ既定 / (b) 既定のエディタのみ / (c) 設定で選ぶ | **(c)**、既定は (a) | 行ジャンプができるのが `code -g`・Rider・Notepad++ 等。既定のエディタは行を指定できない |
| D-10 | ScriptEngine.cpp の分割（E-19）の時期 | (a) L2 の頭に一気に / (b) 新規 API だけ新方式、既存は触った所から / (c) やらない | **(b)** | 機械的でも差分が巨大になり他のレーンと衝突する。新規は `bind/*.cpp` に逃がすルールを決めれば増えない。prelude の外出しだけは E-15 のフォールバックとして必要になったら実施 |
| D-11 | `events` のペイロード拡張の範囲 | (a) Entity と浅いテーブルのコピー / (b) Entity のみ / (c) 現状維持 | **(a)** | Entity を渡せれば数値 id 比較が不要。テーブルはコピーで安全性を保つ |

---

## 付録 A. 調査で見たもの・見ていないもの

- 見た: §1〜§2 に出てきたコードと文書のほか、`src/scripting/` 全体（`ScriptEngineAi.cpp`・`ScriptAudioBindings.cpp`・`ScriptSaveBindings.cpp`・`LuaJson.cpp` は構造と登録の概観のみで、各 API の中身までは読んでいない）、`assets/components/*.lua`・`hardware/lab/*/assets/components/*.lua`（AiDirector・GroveKart ほか。**実コードの書き方の傾向**として、`properties` + `OnStart(self)` / `OnUpdate(self, dt)`、`events:on` を OnStart で張る、毎フレームの `scene:findEntity`、`self.xxx` に状態を持つ、が主流）、`tests/golden/ui_project/scripts/game.lua`（`OnUpdate(dt)` スタブ）。
- 見ていない（着手前の確認事項）:
  - **実機での再現**: P-01（game.lua OnStart）・P-02（チャンク名の実際の表記）・§1.4 の Transform 寿命。いずれもコードの読みからの結論で、L1-0 のテストで確かめる。
  - `ScriptEngineAi.cpp` / 音 / セーブの Lua 束縛の個別の問題。`describe_lua_api` の他の節の正確さ。
  - エディタの Console の `file:line` 処理の有無は grep で見つからなかった（未実装と判断）が、コードの全文は読んでいない。
  - 性能の実測値（コンポーネント数 vs ms、GC の p99）。
  - 他のエンジンの比較表は一般的な知識による。
- 数え方: API の数は `new_usertype` ブロック内の「行頭の `"名前",`」を機械抽出した概数（`LuaApiDocTests` と同じ手法）。ずれの表（§1.8）は Entity/Scene/Physics/Input/Camera の全数を `tools/lua-defs/dx12e.lua` と突き合わせた結果で、Audio・Save・Ai・グローバル表（`display`/`ui`/`fx`/`net` など）は対象外。
