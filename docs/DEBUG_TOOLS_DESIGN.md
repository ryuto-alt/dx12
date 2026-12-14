# デバッグ機能の強化 設計書（DEBUG_TOOLS v1）

2026-12-15 ユーザー依頼:「AI 頼りになりすぎている。人が実際に遊んだ内容を MCP で自動でログに取り、それを見て修正・改善できたら破棄、ができるようにしたい。人間がデバッグすることもあるので、エディタの機能としてあるといいものも解析して実装して」。

## 0. 現状（2026-12-15 の解析）

| ある | 足りない |
|---|---|
| `PlaySession`（src/core/PlaySession.*）: 直近 1 回の Play だけ、メモリ上、入力エッジ・10Hz のカメラ/fps・warn 以上のログ抜粋 | 保存されない（次の Play・エディタ終了で消える）。Lua エラーの文脈（スクリプト・行・エンティティ・traceback）、ヒッチの内訳、シーン切替、物理の異常、アセット失敗、スクショが無い。人が「ここおかしい」を伝える手段が無い。直したら破棄する流れ・再発検知が無い |
| `dx12_get_play_session`（判断段 Jev つき）、`dx12_record_playtest` / `dx12_run_playtests`（人のプレイを回帰テスト化） | 複数セッションの横断、エラーの重複まとめ、解決済みの台帳 |
| Lua の traceback（ScriptEngine.cpp の `__traceback`）、ScriptBudget の `lua_sethook`（暴走検知だけ） | Lua のブレークポイント・ステップ・スタック・ローカル変数（デバッガ）。エラーで止まる |
| F1 一時停止、MCP の `step_frames` | エディタのコマ送り、時間倍率（スロー）は無い（シーケンサー内部の timeScale だけ） |
| AI の Brain 用デバッグ表示（AiDebugOverlay）、PhysicsDebugRenderer | Lua から使える汎用のデバッグ描画（線・球・箱・文字） |
| ConsolePanel（ログ表示・フィルタ） | Play 中の Lua 実行欄（REPL）、値の監視（ウォッチ）とグラフ |
| CrashHandler / CrashReport、Tracy（別ビルド） | クラッシュ時にプレイ記録を残す連携 |

## 1. 全体像

```
人が遊ぶ（エディタの Play / 開発ビルドのゲーム）
  └─ PlayRecorder（エンジン, D1）が自動で .uno/playlogs/<セッション>/ へ書き出す
       ・F8 = しおり（「ここおかしい」）＋メモ＋スクショ＋状態
       ・エラー/ヒッチ/異常は自動でスクショ（間引き）
AI（MCP, D2）: dx12_playlog_digest で要約 → 原因を直す → 確認 → dx12_playlog_resolve で生データを破棄（台帳に署名だけ残し、再発したら regression）
人（エディタ, D3/D4/D5）: プレイ記録パネルで時系列を見る・Lua デバッガで止めて見る・時間倍率/コマ送り・デバッグ描画・ウォッチ・REPL
```

## 2. 保存形式（D1 が書く。D2・D3 はファイルを直接読む）

置き場所: `<プロジェクト>/.uno/playlogs/`。新規プロジェクトの .gitignore に `.uno/` を入れる（既存プロジェクトは初回記録時に .gitignore が無い/含まないなら追記を提案するログ 1 行。勝手に書き換えない）。

```
.uno/playlogs/
  ledger.json                       # エラー署名の台帳（§2.3）
  20261215-143012-main/             # セッション ID = 開始時刻(ローカル) + "-" + 最初のシーン名(安全な文字だけ)
    meta.json
    events.ndjson                   # 1 行 1 イベント（追記。error 以上は書くたびに flush）
    samples.ndjson                  # 10Hz
    stats.ndjson                    # 1Hz
    shots/000123.4_bookmark.jpg     # t(秒, 小数 1 桁)_種類。長辺 640px、JPEG 品質 80（WIC）
    snapshots/b1.json               # しおり時点の状態（§2.4）
```

### 2.1 meta.json
```json
{ "version": 1, "sessionId": "...", "engineVersion": "3.3.0", "mode": "editor|game-dev",
  "project": "<名前>", "projectCommit": "<git HEAD or null>", "scenes": ["main", "..."],
  "startedAt": "ISO8601", "endedAt": "ISO8601|null", "durationSec": 0, "endReason": "stop|quit|crash|null",
  "machine": { "gpu": "...", "cpu": "...", "os": "..." },
  "status": "new|reviewing|resolved|discarded", "pinned": false, "note": "",
  "counts": { "errors": 0, "warnings": 0, "hitches": 0, "bookmarks": 0, "anomalies": 0 } }
```
meta は開始時・終了時・1 分ごと・しおり時に原子的に書き換える（tmp → rename）。

### 2.2 events.ndjson の 1 行
`{"t":12.34,"f":740,"k":"<種類>","sev":"info|warn|error","sig":"<署名 or 省略>","msg":"日本語 1 行","d":{...}}`

| k | d の中身 | 出す条件 |
|---|---|---|
| `input` | `{"key":"W","down":true}` / パッド | エッジのみ（既存 PlaySession と同じ） |
| `log` | `{"level":"warn","src":"..."}` | warn 以上と Lua の print/log |
| `lua_error` | `{"script":"assets/scripts/x.lua","line":42,"entity":"Player","func":"OnUpdate","traceback":"..."}` | 毎回（同じ sig は 1 秒に 1 回まで、件数は数える） |
| `scene_load` | `{"scene":"...","ms":123,"stages":{"S0":..}}` | 切替ごと（SceneLoadPipeline の段の ms） |
| `hitch` | `{"frameMs":48.2,"medianMs":16.6,"cpuScopeMs":{...},"gpuPassMs":{...}}` | フレーム時間 > max(2×直近 120 フレームの中央値, 33ms) |
| `anomaly` | `{"what":"fell_out_of_world|nan_transform|stuck","entity":"..."}` | 落下（y < killY か既定 -500）、Transform の NaN、プレイヤーが入力ありで 3 秒動かない |
| `asset_fail` | `{"path":"...","reason":"..."}` | 読み込み失敗 |
| `bookmark` | `{"id":"b1","note":"...","shot":"shots/..","snapshot":"snapshots/b1.json","by":"human|ai"}` | F8 / エディタ / MCP |
| `scene_event` | `{"name":"...","args":"..."}` | events バスの emit（1 秒 20 件まで間引き） |
| `pause` / `resume` / `step` / `timescale` | | エディタ操作 |
| `crash` | `{"report":"<CrashReport のパス>"}` | CrashHandler から（flush して閉じる） |

**署名 sig**: `k` ＋ スクリプトの相対パス ＋ 行 ＋ メッセージを正規化したもの（数字・16 進・アドレス・引用文字列の中身を `#` に）の FNV-1a 64bit を 16 桁 16 進で。純関数 `PlaylogSig.h` にしてテストする（D2 の TS も同じ式を実装し、テストで同じ値になることを確かめる。テストベクタを `tests/data/playlog/sig_vectors.json` に置いて両方が読む）。

### 2.3 ledger.json（署名の台帳）
```json
{ "version": 1, "entries": [ { "sig": "...", "k": "lua_error", "msg": "<代表の 1 行>", "script": "...", "line": 42,
  "count": 5, "sessions": ["..."], "firstSeen": "ISO", "lastSeen": "ISO",
  "status": "open|resolved|regressed|ignored", "resolvedAt": "ISO|null", "resolvedNote": "", "commit": "" } ] }
```
- エンジン: セッション終了時に、そのセッションの sig を数えて台帳へ合流（読み直してから書く・原子的）。`resolved` の sig がまた出たら `regressed`。
- MCP（D2）: resolve/ignore を書く（同じく読み直し → 原子的に書く）。

### 2.4 しおりの状態（snapshots/<id>.json）
プレイヤーとカメラの Transform、選択中/近くのエンティティ（プレイヤーから 15m 以内、最大 50 体）のコンポーネント（既存の SerializeEntity）、Lua の ScriptComponent のプロパティ値、時刻・シーン名。完全な巻き戻し用ではなく「その時の状況を読む」ためのもの。

### 2.5 保持と破棄
- 設定（project settings）: `playlog.enabled`（既定 true＝エディタの Play と開発ビルド）、`playlog.maxSessions`（既定 30）、`playlog.maxMB`（既定 1024）、`playlog.shots`（既定 true）。
- 超えたら古い順に消す。ただし `pinned` と、`new` でしおりがあるものは最後まで残す。
- `resolved` / `discarded` にしたセッションは生データ（フォルダ）を消す。台帳の署名は残る。削除は `saferm::RemoveAll(path, base=playlogs ディレクトリ)`。
- 配布ビルド（封印ランタイム）では記録しない。`--playlog` を付けた開発ビルドの起動だけ `mode:"game-dev"` で記録（置き場所は exe 隣ではなく `%LOCALAPPDATA%\<タイトル>\playlogs\`）。
- 性能: 記録は別スレッドの書き出しキュー。メインスレッドの負担は 1 フレーム 0.05ms 以下（計測して報告）。スクショは既存のスクショ経路の非同期 readback を使い、1 分 12 枚まで。

## 3. MCP（D2: tools/mcp-server）

エンジンへの依存は最小。ファイルは `ping` の `baseDir` から直接読む（playtestStore と同じ作法）。

| ツール | 内容 |
|---|---|
| `dx12_playlog_list` | セッション一覧（新しい順、status・counts・長さ・しおり数）。`status` で絞り込み |
| `dx12_playlog_digest` | 1 セッションの要約: 重複をまとめたエラー（sig・回数・初出時刻・traceback 先頭・台帳の状態・regressed 印）、ヒッチ上位（内訳）、シーン切替の ms、異常、しおり（メモ・スクショのパス・近くの状況）、困りごと（既存 jev/playJudge を samples に当てる）。既定でコンテキストに優しい長さ（〜4k token 相当）に収める。**AI が最初に呼ぶ口** |
| `dx12_playlog_window` | 時刻の前後 N 秒の生イベント・サンプル（kinds で絞る） |
| `dx12_playlog_shot` | スクショを画像で返す（しおり ID か時刻で） |
| `dx12_playlog_issues` | 台帳（open / regressed を先頭に、全セッション横断） |
| `dx12_playlog_resolve` | sig（複数可）を resolved にし、note・commit を記録。`discard:true`（既定）でそのエラーしか含まないセッションの生データを消す。消す前に何を消すか返す（dryRun あり） |
| `dx12_playlog_discard` | セッションを discarded にして生データを消す（pinned は拒否） |
| `dx12_playlog_bookmark` | AI 側から今の Play にしおりを打つ（エンジンの `playlog_bookmark`） |
| `dx12_playlog_to_playtest` | セッションの入力から既存の .playtest を作る（dx12_record_playtest の流用）＝直した後の回帰テストにする |

- 既存の `dx12_get_play_session` はそのまま動かす（D1 は PlaySession を残すか、同じ JSON を PlayRecorder から作る）。
- AGENTS.md と instructions に作業の流れを書く:「人が遊んだ後は dx12_playlog_digest → 直す → 同じ所を dx12_lua_step / playtest で確認 → dx12_playlog_resolve」。
- MCP を変えたら manifest・TS 型・docs/MCP.md を更新（publish はメインが最後にまとめて）。

### エンジン側の MCP メソッド（D1 が足す。McpReadOnly の一覧も更新）
`playlog_current`（記録中のセッション ID とパス）、`playlog_bookmark {note}`、`playlog_list`（エディタ用と同じ）、`playlog_set_status {sessionId,status,note,pinned}`。

## 4. エディタ（人が使うデバッグ機能）

### D3 プレイ記録パネル（ツール > プレイ記録）
- セッション一覧（状態の色・しおり数・エラー数・長さ）。ピン / 解決 / 破棄のボタン（破棄は確認モーダル）。
- 選んだセッションの**タイムライン**: 横軸時間、レーンごとにマーカー（エラー赤・警告・ヒッチ・シーン切替・しおり・異常）。fps の折れ線。マウスを置くとスクショのサムネイルと 1 行説明。
- イベント一覧（フィルタ・検索）。行を押すと: Lua エラー → VS Code で該当行を開く（既存の外部エディタ設定 D-9 を使う）、エンティティ名 → ヒエラルキーで選択、しおり → スナップショットの中身を表示し「このプレイヤー位置からテストプレイ」（プレイヤーとカメラをその位置に置いて Play）。
- エラーの重複まとめ表示（台帳の状態つき）。
- Play 中は「記録中 ●」をツールバーに出す。F8 で小さなメモ入力（Enter で確定、Esc でメモなし）→ しおり。ゲームがマウスを掴んでいても F8 は効く。
- 見た目は Graphite Gauge のトークン（EditorTheme / ui::Px）。文言は標準語・短く。

### D4 Lua デバッガ（ツール > Lua デバッガ）
- コアは `src/scripting/debugger/LuaDebugger.{h,cpp}`（lua_sethook の line/call/return。ScriptBudget の hook と共存させる＝1 本のフックから両方へ配る）。**後で DAP（L3 の E-07）から同じコアを使えるよう**、UI と分ける（コマンド: SetBreakpoints(file, lines, conditions) / Continue / StepOver / StepIn / StepOut / Pause、問い合わせ: Stack / Locals / Upvalues / Evaluate(expr, frame)）。
- 止まったら F1 一時停止と同じ状態にする（ゲーム時間・物理・アニメが止まる。エディタは動く）。止まっている間 Lua を走らせ続けない設計（フックの中でエディタのフレームを回すのではなく、止める位置で状態を取り、再開時にコルーチン/フックで続きから、など安全な方式を選んで設計を報告）。
- 機能: ブレークポイント（ファイル:行、条件式、ヒット回数）、**エラーで止まる**（既定 ON。止まると例外の位置のスタック）、ステップ、コールスタック、ローカル・アップバリュー・self のプロパティの木表示、ウォッチ式、ソース表示（読み取り専用の簡易ビュー。行番号の左クリックでブレークポイント）。
- ブレークポイントはプロジェクトの `.uno/debugger.json` に保存。
- フックが無いとき（デバッガを開いていない）の負担はゼロ（フックを張らない）。張っているときの Lua の遅さを計測して報告。
- MCP: `dx12_lua_debug`（ブレークポイント設定・状態取得・再開）を足す（D2 と同じ作法で toolset に。D4 の担当）。

### D5 Play 中の道具
1. **時間倍率とコマ送り**: ツールバーに倍率（0.1 / 0.25 / 0.5 / 1 / 2 / 4）、一時停止中の**コマ送り**（1 フレーム）。GameClock に `timeScale` と `RequestStep`。Lua の dt・物理・アニメ・パーティクル・オーディオのピッチ（任意）に効く。シーケンサーの既存の timeScale と衝突しないこと。記録（D1）へ `timescale`/`step` イベントを出す口は D1 の API（`PlayRecorder::Note(kind, ...)`）を使う。
2. **Lua のデバッグ描画 API**: `debug.line(a,b,color,sec)`, `debug.sphere(c,r,...)`, `debug.box(center,half,rot,...)`, `debug.arrow`, `debug.text(pos,"...",...)`, `debug.text2d`。期間指定（0=1 フレーム）、深度テストの有無。エディタの Play と開発ビルドで描く、配布では何もしない（呼んでも安全）。描画は既存の PhysicsDebugRenderer / 線描画の経路に乗せる（スクショのゴールデンに影響しないよう、表示の切替が OFF のときは一切描かない）。型定義（LuaLS の .d.lua）と API_REFERENCE・SCRIPTING を追従。
3. **ウォッチパネル**: Play 中にエンティティのコンポーネントの値や Lua スクリプトのプロパティを右クリック「ウォッチに追加」→ 値の一覧＋数値は直近 10 秒の小さなグラフ。条件（値が範囲外）で自動一時停止の任意設定。
4. **コンソールの Lua 実行欄（REPL）**: Play 中・停止中にコンソール下部の 1 行入力で Lua を実行（結果を表示、履歴 ↑↓）。Play 中のゲームの Lua 状態で動く。

### キーの割り当て（衝突させない。唯一の正は src/editor/EditorCommandTable.h）
- F8 = しおり（D3。D1 の API を呼ぶ）
- F6 = コマ送り（一時停止中のみ, D5）
- Lua デバッガ（止まっている間だけ有効, D4）: F10 = ステップオーバー、Ctrl+F10 = ステップイン、Shift+F10 = ステップアウト、F9 = 続行
- 既存の割り当てと重なったら editor_ux_test が落とすので、そのときはメインへ報告して決め直す。

## 5. レーンと統合
| レーン | ブランチ | 主な所有 |
|---|---|---|
| D1 記録コア | feature/dbg-recorder | src/core/playlog/*（新規）, PlaySession.*, Application の Play 開始/終了・Update 呼び出し, CrashHandler 連携, ApplicationMcp の新ファイル, project settings の playlog.* |
| D2 MCP | feature/dbg-mcp | tools/mcp-server/**（playlog ツール）, AGENTS.md, docs/MCP.md |
| D3 プレイ記録パネル | feature/dbg-panel | src/editor/panels/PlayLogPanel.*（新規）, ToolWindows.h, F8 のコマンド |
| D4 Lua デバッガ | feature/dbg-lua | src/scripting/debugger/*（新規）, ScriptBudget の hook の共有化, LuaDebuggerPanel |
| D5 Play 中の道具 | feature/dbg-play | GameClock, ToolbarPanel の倍率, ScriptEngine の debug.* バインド, デバッグ線描画, WatchPanel, ConsolePanel の REPL |

- 起点はすべて `release/v3.3.0`（ビルド高速化入り）。D3 は D1 のブランチを取り込んで結合確認（形式は §2 なので先に固定データで作れる）。
- Application.h は全レーンが触るので、メンバ追加は末尾に、所有レーン名のコメント付きで。重いヘッダ（Components.h/Scene.h/Application.h）の大きな変更はしない。
- 統合はメインが `feature/debug-tools` で行い、レビュー → サブPCで全体テスト。
