# ゲームスクリプト API ガイド（Lua）

このエンジンのゲームロジックは Lua で書く。エンティティに `.lua` をアタッチすると、
`OnStart(self)` が1回、`OnUpdate(self, dt)` が毎フレーム呼ばれる。

### ライフサイクルとシグネチャ（game.lua とコンポーネントは別物）

| | `game.lua`（プロジェクトに 1 つ。グローバル） | コンポーネント（エンティティにアタッチ） |
|---|---|---|
| 開始 | `function OnStart()`（引数なし） | `function OnStart(self)` |
| 毎フレーム | `function OnUpdate(dt)`（`self` なし） | `function OnUpdate(self, dt)` |
| 終了 | なし | `function OnDestroy(self)`（任意） |
| 差し替え後 / メッセージ | なし | `function OnReload(self)` / `function OnMessage(self, name, ...)`（任意。下の「ホットリロード」「コンポーネントどうしのやり取り」） |
| 購読・タイマー・タスクの所有者 | なし（Play 停止まで残る） | そのコンポーネント（削除・リロード・Play 停止で解除） |

`game.lua` に `OnUpdate(self, dt)` と書くと `self` に dt が入り `dt` は nil になるので注意。

**Play 開始の順序**: シーンを読み込み → Lua を作り直す → 前回の持ち越し（`time.after` / `task` / `Tween` / `events` の購読 /
`ai` / `time.setScale`）を消す → **`game.lua` の `OnStart()`** → 各コンポーネントの `OnStart(self)`。
`game.lua` の `OnStart` で張った `events:on` / `time.every` / `task.spawn` / `ai.brain` / `time.setScale` は、そのまま生き残る。

**`OnDestroy(self)`**（任意）: コンポーネントが外れる直前に 1 回呼ばれる（エンティティの削除・コンポーネントのリロード・
`.lua` の差し替え・Play 停止）。`self` は旧インスタンス。ここで UDP を閉じる・外部に登録したものを外す。
`events:on` / `time.after` / `task.spawn` の解除は自動なので、ここで書かなくてよい。
アプリ（ゲーム）の終了では呼ばれない。

消す経路ごとの扱い（`OnDestroy` は、まだ何も壊れていない「消す前」に呼ばれる。`OnDestroy` の中で `scene:remove` したり
別のエンティティへ何かを足したりしても安全）:

| 経路 | `OnDestroy` | 購読・タイマー・タスクの解除 |
|---|---|---|
| `scene:remove(e)`、エディタ / MCP の削除（Undo / Redo を含む） | 呼ばれる（消す直前） | される |
| コンポーネントのリロード・`.lua` の差し替え（ホットリロード含む。`"hotReload": "restart"` と Inspector の Reload） | 呼ばれる（旧 self） | される |
| 状態を保つホットリロード（`"hotReload": "preserve"`） | **呼ばれない**（`self` を引き継ぐので終わらない。代わりに `OnReload(self)`） | `OnReload` がある版は全解除 → `OnReload` で張り直す / 無い版は残る |
| Play 停止 | 呼ばれる（全コンポーネントを 1 つの時間予算で） | される |
| ランタイムのシーン切替（`goToScene`、Play 中の MCP `open_scene`） | 呼ばれる（旧シーンを消す前に全コンポーネント） | される |
| registry の直接 destroy、Play 中の `LuaScript` の差し替え（Undo など） | **呼ばれない** | される |
| アプリ（ゲーム）の終了 | **呼ばれない** | （プロセスごと消える） |
| `game.lua` のホットリロード | **呼ばれない**（`game.lua` に `OnDestroy` は無い） | `game.lua` が張ったものは所有者なしなので、この経路では解除の対象外 |

エラーの位置は `components/Door.lua:12:`（コンポーネント）/ `scripts/game.lua:7:`（game.lua）の形で出る。

### エラーの見かた・直しかた（file:line・traceback・外部エディタ）

- **どこに出るか**: コンポーネントの `OnStart` / `OnUpdate` が失敗すると、そのコンポーネントだけが止まる（Inspector に赤字、ツールバーに「Lua Error」）。
  `task.spawn` / `time.after` / `events:on` のハンドラのエラーは、コンポーネントを止めずに **ログ（Console）と MCP の `asyncErrors`** に出る。
  どれも `file:line:` と `stack traceback:`（呼び出しの連なり）が付く。`task` / `time` / `events` のエラーには、購読・予約したスクリプト名も付く。
- **クリックで該当行を開く**: Inspector のエラー（`components/Door.lua:12` のボタン）と、Console で行を選んだ詳細ペインの `file:line` ボタンを押すと、外部エディタでその行が開く。
  開くのはプロジェクト内（assets / プロジェクトのルート）の既存ファイルだけ。
  - 既定は「自動」: **VS Code があれば `code -g file:line`**（PATH の `code` か既定のインストール先から探す）。無ければ既定のアプリで開く（行は指定できない）。
  - 変える場所: メニュー「表示 > エンジン設定」の **「スクリプトエディタ」**（保存先は `editor_state.json` の prefs `script.editor` / `script.editorCmd`）。
    選べるのは 自動 / VS Code / Rider（`--line N file`）/ Notepad++（`file -nN`）/ 既定のアプリ / カスタムコマンド。
    カスタムは実行ファイルと引数を 1 行で書き、`{file}`（絶対パス）と `{line}` が置き換わる。例: `"C:\Tools\ed.exe" --goto "{file}:{line}"`。
  - AI が操作している間（仮想入力モード・`--background`）は、エディタを前面に出さない。組み立てたコマンドだけがログに出る（`[外部エディタ] "…\Code.exe" -g "…\Door.lua:12"`）。
- **同じエラーを毎フレーム出さない**: `game.lua` の `OnUpdate` が 1 回でもエラーになったら、ログを 1 回出して **その `OnUpdate` だけを止める**
  （コンポーネントや他の仕組みは動き続ける）。`game.lua` を**保存し直すと**、Lua を作り直して再読込するので自動で再開する。
  止まっているかは MCP `dx12_get_script_errors` の `globalError.updateStopped`。コンポーネントは従来どおり `.lua` の保存か Inspector の Reload で再開。
- MCP: `dx12_get_script_errors` は `errors[]`（コンポーネント）に `file` / `line` / `stack[]` を足し、`asyncErrors[]`（task / timer / event）と `globalError`（game.lua）も返す。

このドキュメントは **人間（プランナー）の入門書** であり、同時に
**Claude Code がスクリプトを生成するときの参照**でもある。まずは「高レベルAPI」だけ
覚えれば、たいていのゲームは書ける。低レベルAPIは細かい制御が要るときだけ使う。

---

## いちばん短い例（レベル1相当）

```lua
local done = false

function OnStart(self)
    player = actor("Player", { speed = 9, solid = { "Wall1", "Wall2" } })
    goal   = actor("Goal")
end

function OnUpdate(self, dt)
    if done then return end
    player:moveTopDown(dt)                                   -- WASD移動＋壁の当たり判定
    cameraFollow(player, { height = 13, back = 8, pitch = 55 })  -- 見下ろし追従
    if player:reached(goal, 1.4) then
        done = true; goToScene("scenes/clear.json", 0.7)    -- ゴールでクリアへ
    end
end
```

ポイント:
- `player` や `goal` は `OnStart` で `local` を付けずに代入する → `OnUpdate` でも使える。
- 1回だけ走らせたい処理（シーン遷移など）は `done` のようなフラグで囲う。

---

## 高レベル API（まずこれだけでOK）

### actor — 名前付きエンティティを操作する
シーン内のエンティティを「名前」で掴むラッパー。

```lua
player = actor("Player", {
    speed = 9,                  -- moveTopDown の移動速度（既定 5）
    solid = { "Wall1", "Wall2" },-- 当たり判定する相手の名前（1個なら "Wall1" でも可）
    half  = 0.5,                -- 自分の当たり判定半径（XZ・既定 0.5）
})
```

| メソッド | 説明 |
|---|---|
| `a:moveTopDown(dt)` | WASD で XZ 平面を移動。`solid` の相手に当たると軸ごと止まる（壁沿いにスライド）。矢印キーにするなら `a:moveTopDown(dt, "Arrows")` |
| `a:pos()` | 現在位置 `Vec3` を返す（`.x` `.y` `.z`） |
| `a:setPos(x, y, z)` | 位置を直接セット |
| `a:reached(other, radius)` | 別の actor に近づいたか（XZ距離 < radius）。`radius` 既定 1.0 |
| `a:valid()` | エンティティが存在するか |

### cameraFollow — 見下ろしカメラ追従
`CameraComponent` を持つエンティティ（既定名 `GameCamera`）を、対象の上から追わせる。

```lua
cameraFollow(player, { height = 13, back = 8, pitch = 55 })
-- name=追従させるカメラ名(既定 "GameCamera"), height=高さ, back=後ろ距離, pitch=見下ろし角
```

### 入力
```lua
if keyDown("W")     then ... end   -- 押している間ずっと true
if keyPressed("ESC")then ... end   -- 押した瞬間だけ true
```
使えるキー名: `W A S D E Q  UP DOWN LEFT RIGHT  SPACE SHIFT TAB ENTER ESC`

### ゲームパッド（Xbox コントローラー）
```lua
if padDown("A")     then jump() end        -- 押している間ずっと true
if padPressed("RB") then dash() end        -- 押した瞬間だけ true
if padReleased("A") then release() end     -- 離した瞬間だけ true（チャージ攻撃向け）

local lx, ly = padStick("left")            -- 左スティック(-1..1)。移動入力に使う
local rt = padTrigger("right")             -- 右トリガー(0..1)。アクセル/ADS等

padVibrate(0.6, 0.3, 0.2)                  -- 低周波0.6・高周波0.3の振動を0.2秒だけ
```
使えるボタン名: `A B X Y  LB RB  BACK START  LSTICK RSTICK  DPAD_UP DPAD_DOWN DPAD_LEFT DPAD_RIGHT`
2台目以降は各関数の最後に `pad` 引数（0始まり）を渡す: `padDown("A", 1)`。`padConnected(pad?)` で接続確認。
低レベルAPI（`input:isPadButtonDown` 等、`PAD_*` 定数）は下記§と API_REFERENCE.md の Gamepad セクション参照。

### 入力アクション（キーボードとパッドを同じ名前で）
`actions` にキー・マウス・パッドのボタン・スティックの方向を混ぜて割り当てると、ゲーム側は名前だけ見ればよい。
プレイヤーの再割り当て（`actions.rebind` と `actions.saveUserBindings()`）もこの名前のまま効く。API の一覧は API_REFERENCE.md の「アクション」節。

#### レシピ 1: キーボードとパッドの両対応の移動
```lua
function OnStart()
  -- WASD と矢印キー（x が左右、y が前後）
  actions.bind("move", KEY_D, 1, 0, 0)    actions.bind("move", KEY_A, -1, 0, 0)
  actions.bind("move", KEY_W, 0, 1, 0)    actions.bind("move", KEY_S, 0, -1, 0)
  -- 左スティック（斜めも自然に。デッドゾーンは 0.2）
  actions.bindAxis("move.x", { axis = PAD_LX })
  actions.bindAxis("move.y", { axis = PAD_LY })
  -- ジャンプはスペース / A ボタン / 右クリック
  actions.bind("jump", { KEY_SPACE, PAD_A, "MOUSE_RIGHT" })
end

function OnUpdate(dt)
  local x, y = actions.vector("move")          -- 長さは最大 1（キーの斜めでも速くならない）
  self.transform.position = self.transform.position + Vec3.new(x, 0, y) * 5.0 * dt
  if actions.pressed("jump") then jump() end
end
```
左右だけ欲しいなら `actions.bindAxis("steer", { neg = KEY_A, pos = KEY_D, axis = PAD_LX })` と書いて `actions.axis("steer")`（-1..1）で読む。

#### レシピ 2: ボタン表示を切り替える
```lua
local prompt = ""

local function refreshPrompt()
  -- 今使っているデバイスの名前が返る（キーボードなら "Space"、パッドなら "A"）
  prompt = "[" .. actions.glyph("jump") .. "] ジャンプ"
end

function OnStart() refreshPrompt() end
-- 使うデバイスが変わった瞬間だけ呼ばれる（持っていなければコストはかからない）
function OnInputDeviceChanged(dev) refreshPrompt() end

function OnUpdate(dt)
  ui:text(0.05, 0.9, prompt, 24, 1, 1, 1, 1)
end
```
パッドを 1 度でも触れば `"gamepad"`、キーかマウスを動かせば `"keyboard"` に戻る。`input:lastDevice()` で今の値も読める。

### シーン遷移
```lua
goToScene("scenes/clear.json", 0.7)  -- フェード付きで指定シーンへ（秒数省略可）
win()                                -- sceneflow の「次のシーン」へ
```

### 時間（time）
```lua
time.now()                           -- Play開始からの経過秒
time.setScale(0)                     -- ポーズ（0.5=スローモ, 2=早送り, 1=通常）
time.after(2.0, function() ... end)  -- 2秒後に1回実行
local id = time.every(1.0, spawn)    -- 1秒ごとに繰り返し
time.cancel(id)                      -- 解除
```
**所有者**: コンポーネントの中で呼んだ `time.after` / `time.every` / `task.spawn` / `events:on` は、そのコンポーネントのものになる。
エンティティを消す・コンポーネントをリロードする・Play を止めると自動で解除され、コンポーネントを無効にしている間は
タイマーとタスクが進まない（有効に戻すと続きから）。コンポーネントが消えても動かし続けたいときは
`time.after(2, fn, { global = true })` / `events:on("x", fn, { global = true })` / `task.spawnGlobal(fn)` と書く。
`game.lua` から呼んだものは所有者なし（Play を止めるまで残る）。

`time.scale` は読み取り専用で、エディタのツールバーの「時間倍率」（0.1〜4x）を返す。この倍率は Lua の dt だけでなく物理・アニメ・
パーティクルにも掛かり、`setScale` とは別（最終的な dt は両方の積）。一時停止中の「▶|」（F6）は 1/60 秒だけ進める。

デバッグ描画（Play 中のエディタだけ。配布では何もしない）:
```lua
debug.line(a, b, {1,0,0}, 0)        -- 色 {r,g,b}、秒（0 = 1 フレーム）、最後の引数 true で深度テスト
debug.sphere(c, r) / debug.box(c, half, rotDeg) / debug.arrow(from, to)
debug.text(pos, "msg") / debug.text2d(x, y, "msg")
```
詳細は API_REFERENCE の「debug」。Lua 標準の debug ライブラリとは別物。

`setScale` は `OnUpdate` の dt に掛かるので、既存の移動コードはそのままスローモ/ポーズに追従する。
ポーズ中も動かしたい処理（メニュー等）は `time.realDt()` / `time.realtime()` を使う。

```lua
-- 共有ビデオ時計: ステージに1本流れる"動画時間"。ギミックは t の純関数で動きを書く
time.video.start(10, { skipCost = 1.0 })   -- 10秒。skip すると残り時間も減る
local t = time.video.localTime(self)        -- 動画時間 + 自分のオフセット
time.video.skip("Wall1", 1.0)               -- Wall1 だけ1秒先送り(-1.0 で巻き戻し)
time.video.remaining()                      -- 残り時間(HUD / time.video.finished() でゲームオーバー)

-- 個別時計: オブジェクト単位で進む/止まる/スキップ
time.localTime(self)                        -- 自分の経過秒
time.scaleEntity("Enemy1", 0)               -- Enemy1 だけ停止(負で逆再生)

-- チャージ計測(弓を引く等): c:update() を毎フレーム、離した瞬間 c:released() が量を返す
local c = charge.new("E", { max = 2.0 })
```
詳細は API_REFERENCE.md の time セクションを参照。

### シーケンス（Sequence）— 時間軸の演出を流す
カメラワーク・カット・イベントなどをタイムライン（`assets/sequences/<名前>.dxseq`）で作り込んで、Play 中に流す。台本は実時間で進む（`time.setScale` の影響を受けない）。
```lua
local id = Sequence.play("Intro")                       -- 頭から再生（失敗は nil, エラー文）
Sequence.play("Ambient", { loop = true, rate = 0.5 })   -- ループ・半速
events:on("Intro:done", function() goToScene("scenes/level1.json") end)   -- 終わると <名前>:done が飛ぶ
Sequence.stop("Ambient")                                -- 止める（"*" で全部）
if Sequence.isPlaying("Intro") then print(Sequence.time("Intro")) end
```
シーケンスの中のイベント（`emit` / `lua` / `log`）はここで受ける（`events:on("boom", fn)` / グローバル関数 `OnBoom(...)`）。
一発の反応（被弾で揺れる等）は `Tween` / `Trigger`、**時間軸で作り込んで残す演出は Sequence**。詳細は API_REFERENCE.md の Sequence セクションと `docs/DXSEQ_FORMAT.md`。

### ライティング演出（Lighting / Tween / Flicker）
ライトは**プロパティを素直に読み書き**する。時間変化は**汎用 `Tween` 1 本**、明滅は **lightstyle 文字列**。
この 3 つだけ覚えれば、ロウソクも時間帯変化も雷も書ける（Play 開始で全部自動クリアされる）。

```lua
-- ① ライトを掴んで直接いじる（point/directional/spot の区別なく同じプロパティ名）
local lamp = findLight("Lamp")        -- scene:findEntity("Lamp"):light() と同じ
lamp.intensity = 8
lamp.color     = Vec3.new(1, 0.7, 0.3)
lamp.range     = 12

-- ② 汎用トゥイーン（数値でも色でも。target はテーブル/Light/Transform/Post どれでも可）
Tween(lamp, "intensity", 0, 1.5, { ease = "inOutQuad", onComplete = function() log("消えた") end })
Lighting.pulse(lamp, 0.8, 0.5, 4.0)   -- min..max を往復し続ける（呼吸/鼓動）

-- ③ 明滅は Quake 由来の lightstyle 文字列（1文字=1/10秒、'a'=消灯 'm'=等倍 'z'≒2倍）
Flicker(lamp, "candle")               -- candle/fluorescent/broken/pulse/storm/strobe...
Flicker(lamp, "mmnmmommonqnmmo", 14)  -- 生の文字列でも可
stopFlicker(lamp)                     -- 元の明るさへ戻す

-- ④ 時間帯（太陽 = 最初の DirectionalLight の向き/色/強度/環境光を駆動）
Lighting.setTimeOfDay(6)              -- 朝
Lighting.tweenTimeOfDay(22, 20)       -- 20 秒かけて夜へ
Lighting.lightningFlash({ power = 8 })-- 雷の閃光
Lighting.fadeToBlack(1.0, function() goToScene("assets/scenes/next.json") end)

-- ⑤ シーン全体・ポストプロセス（項目名は post.names() で一覧できる）
scene:setAmbient(0.05)                -- 影の明るさ
scene:setShadowsEnabled(false)        -- 影パスごとスキップ（軽量化）
post.setMany{ bloomOn = true, bloom = 0.8, vignetteOn = true }
log(scene:lightCount().total)         -- 上限 1024 灯（maxTotal も返る）。超過分は無言で落ちるので確認用
```
サンプル: [`assets/components/LightShowDemo.lua`](../assets/components/LightShowDemo.lua)（フリッカ+フェード+時間帯変化）。
詳細は API_REFERENCE.md の「ライティング演出」セクションを参照。

> **エディタで作った空気感を Lua で動かす流れ**
> 1. `ツール > ライティング` でプリセット（昼/夕暮れ/夜/屋内/ホラー/スタジオ）を当てて土台を決める。
>    ビューポートで **`L` 押しっぱなし + マウス移動**（太陽を回す）・**ライトの丸ハンドル**（コーン角/距離）で見ながら詰める
> 2. その状態を `Ctrl+S` でシーンに保存する（＝ Lua が触る前の「初期値」になる）
> 3. Lua は**その初期値を動かすだけ**にする。パネルの時刻カーブと `Lighting.setTimeOfDay` は同じ式なので、
>    パネルで見た絵がそのまま `Lighting.tweenTimeOfDay(22, 20)` の終着点になる
> 4. `Flicker` / `Tween` / `Lighting.*` は **Play 開始で全部自動クリア**される＝ Stop すれば手で詰めた状態に戻る

**地形（`.hf`）とスカルプト（`.smsh`）の当たり判定も Lua からそのまま使える。**
地形は Jolt の `HeightFieldShape`、彫った異形は `MeshShape` として登録されるので、
`physics:raycast` / `physics:overlapSphere` / キャラコンの斜面登坂が普通のコライダーと同じに効く
（例: `physics:raycast(pos, Vec3.new(0,-1,0), 50).point.y` で足元の地面の高さを取る）。作り方は
[`AUTHORING.md`](AUTHORING.md) の 10.5 / 10.6 節。

### アニメーション（キャラクター）

**素朴な使い方 — クリップを直接切り替える。** モデルをロードすると `SkeletalAnimation` が
自動で付くので、そのまま再生できる。

```lua
local e = scene:findEntity("Player")
e:playAnimByName("Walk", 0.25)   -- 0.25 秒かけてクロスフェード
e:setLooping(true)
e:setAnimSpeed(1.5)              -- 移動速度に合わせて足の回転を速める
log(e:getAnimCount(), e:getAnimName(0))
```

**データ駆動の使い方 — ステートマシン（`.animfsm`）。** キャラに `AnimatorController` を
付けて `.animfsm` を割り当てると、ステート・遷移・ブレンドツリー・レイヤー・足音イベントを
**アセット側（JSON）**で組める。Lua が触るのは**パラメータだけ**になる。

```lua
function OnUpdate(self, dt)
    local e = self.entity
    local vx, vz = ...                                  -- ゲーム側の移動速度
    e:setAnimFloat("speed", math.sqrt(vx*vx + vz*vz))   -- 歩き↔走りが自動でブレンドされる
    e:setAnimBool("grounded", physics:isGrounded(e))
    if jumpPressed then e:setAnimTrigger("jump") end
end
```

読み出し / 制御:

```lua
e:getAnimStateName()          -- "Locomotion" など。レイヤー番号を渡せる
e:getAnimNormalizedTime()     -- 0..1。攻撃の当たり判定窓に使う
e:playAnimState("Jump", 0.1)  -- 強制遷移（デバッグ / カットシーン）
e:setAnimLayerWeight(1, 0.5)  -- 上半身レイヤーを半分だけ効かせる
```

**足音などのアニメイベント**は `.animfsm` の `clipEvents` に時刻を書くと EventBus に流れる。
1 周にちょうど 1 回だけ鳴る（二重発火も取りこぼしも無い）:

```lua
events:on("footstep", function(ev)
    audio:play("audio/sfx/foot_" .. ev.string .. ".wav")   -- ev.string = "left"/"right"
end)
```

**フット IK（接地補正）** は `FootIK` コンポーネントを付けるだけ。斜面や段差で足が
めり込まず浮かなくなる。ボーン名は一般的な命名から自動推定される。**Play 中のみ動く**。

```lua
e:setFootIKWeight(0.0)        -- 崖から落ちる演出などで一時的に切る
if e:isFootGrounded() then ... end
```

`.animfsm` のスキーマ・ブレンドツリー・レイヤー・落とし穴の一覧は
[`ANIMATION.md`](ANIMATION.md) にまとめてある。

### 音（BGM / SE / 空間音）
```lua
audio:playBGM("audio/bgm/field.mp3")      -- BGM（同じパスでも必ず頭出しする）
-- シーンをまたいで同じ曲を流し続けたいときは、鳴っているか見てから呼ぶ
if audio:getCurrentBGM() ~= "audio/bgm/field.mp3" then audio:playBGM("audio/bgm/field.mp3") end
audio:setBGMRate(0.5)                     -- スローモ演出（ピッチ連動 0.05〜2.0）
audio:playSFX("audio/se/coin.wav")        -- 撃ちっぱなしの 2D SE
audio:setListener(px, py, pz)             -- 空間音のリスナーをプレイヤーへ（毎フレーム）
audio:playSpatial("audio/se/hit.wav", x, y, z, 2, 30)   -- 距離減衰つき 3D SE

-- ★ループする音（環境音・機械の唸り・炎）は【ID を返す版】で鳴らす。
--   撃ちっぱなしの playSFX / playSpatial で鳴らすと stopAllSFX しか止める手が無く、
--   他の音まで巻き添えで消える。
local hum = audio:playSpatialId("audio/se/generator.wav", x, y, z, 3, 40, 0.8, true)
audio:moveVoice(hum, x, y, z)             -- 音源が動くなら毎フレーム更新
audio:setVoiceVolume(hum, 0.3)            -- フェードアウト
audio:setVoicePitch(hum, 0.6)             -- スピンダウン（0.1〜2.0）
if audio:isVoicePlaying(hum) then audio:stopVoice(hum) end   -- その 1 本だけ止める
audio:stopVoice(hum, 1.5)                 -- 1.5 秒でフェードアウトしてから止める
```
ID は世代つきなので、鳴り終わってスロットが使い回された後の古い ID は無視される（他人の音を誤って止めない）。

#### ミキサー（バス・優先度・スナップショット・リバーブ・ストリーミング）
音は必ずどれかの**バス**（XAudio2 のサブミックス）を通る。既定は
`master ← music / sfx / ambience / voice / ui`（＋リバーブの戻り `reverb`）。
`setMasterVolume / setBGMVolume / setSFXVolume` は `master / music / sfx` の別名。
```lua
-- 汎用の再生口。オプションは全部省略可（pos を渡すと 3D 空間音）
local id = audio:play("audio/se/step.wav", {
    bus = "sfx", volume = 0.8, pitch = 1.0, loop = false,
    priority = 200,                      -- 0..255。上限に達したら低い方から奪われる
    pos = Vec3.new(x, y, z), minDistance = 1, maxDistance = 25,
    reverb = 1.0,                        -- リバーブへの送りの倍率
})

-- バス（オプション画面・演出）
audio:createBus("monster", "sfx")        -- sfx の子バス（子は親の音量・ミュートの影響を受ける）
audio:setBusVolume("ambience", 0.6)
audio:setBusMute("voice", true)
audio:setBusLowpass("sfx", 1200)         -- こもらせる（0 = 無し。上限は出力サンプルレート/6）
local peakDb, rmsDb = audio:getBusLevel("sfx")   -- メーター（dBFS、-120 = 無音）

-- 同時発音数: 実ボイスは全体 32 本（既定）。超えた分と「遠くて聞こえない音」は仮想ボイスになり、
-- 位置だけ進めて、聞こえる/空きができたら続きから鳴る（isVoicePlaying は仮想中も true）。
audio:setMaxVoices(24)
audio:setBusVoiceLimit("ambience", 6)
local real, virt = audio:getVoiceCount()

-- スナップショット: バス設定の組に名前を付け、時間を掛けて切り替える。
-- 値はユーザー音量（setBusVolume）に掛ける補正なので、オプション画面の値とぶつからない。
audio:defineSnapshot("chase",  { music = {volume = 1.0}, ambience = {db = -9} })
audio:defineSnapshot("hidden", { sfx = {lowpass = 900, volume = 0.7}, ambience = {lowpass = 1500} })
audio:setSnapshot("hidden", 0.8)         -- 0.8 秒で遷移（'default' = 補正なし）

-- リバーブ: 部屋ごとの響きは AudioReverbZone コンポーネントで置く（下の表）。
-- ゾーンの外で使う既定の響き:
audio:setReverb("outdoor", 0.2)          -- getReverbPresets() で一覧

-- BGM: .ogg は自動でストリーミング（丸ごとデコードしない）。フェードつき切り替え:
audio:playBGM("audio/bgm/chase.ogg", true, 1.5)   -- 1.5 秒でクロスフェード
audio:setBGMLoopPoints(12.0, 96.0)       -- イントロ付きの曲（OGG の LOOPSTART/LOOPLENGTH タグでも可）
local amb = audio:playStream("audio/amb/rain.ogg", {volume = 0.5, fadeIn = 3})  -- 長い環境音
audio:fadeVoice(amb, 0.2, 1.0)           -- 止めずに 1 秒で 0.2 へ（ダッキング）
```
- **AudioReverbZone**（Inspector「✚ コンポーネント追加 > Audio Reverb Zone」）: `preset`（none / generic /
  closet / room / smallroom / largeroom / bathroom / stoneroom / hallway / stonecorridor / hall / cave /
  sewer / hangar / forest / city / outdoor / underwater）、箱（`halfExtents`）か球（`radius`）、
  `fadeDistance`（形の外側この幅で響きが 0 へ）、`wet`（響きの量）、`priority`（重なったら大きい方が内側）。
  リスナーが入ると響きが補間で切り替わる（時間方向にも 0.35 秒でならす）
- リバーブへの送り量 = バスの `reverbSend`（既定 sfx/ambience 1、voice 0.6、music/ui 0）× `play{reverb=}`
  × √(距離減衰)。遠い音ほど響きの割合が増える＝距離感が出る。バスのミュート・ローパスは響きにも掛かる
- Play を止めると、スナップショット・既定の響き・ゾーンは初期状態へ戻る（バスの音量はそのまま）
- 何がどれだけ鳴っているかは **ツール > オーディオミキサー**（メーター・フェーダー・鳴っている音の一覧）と、
  AI からは MCP `audio_state`（数値だけ）で見る

### エフェクトを鳴らす / シェーダーを動かす

置いてある放出器（Inspector や `dx12_vfx_apply` で組んだ炎＋煙＋火の粉）は `fx:play` で鳴らす。
`fx:burst` は「その場で撒く」別物なので、**組んだ設定を使いたいなら `fx:play`**。

```lua
fx:play("Explosion")               -- 全レイヤーを最初から
fx:play(enemy, "Sparks")           -- レイヤー名を指定（Entity でも名前でも）
fx:stop("Rain")                    -- 止める（出ている粒は寿命で消える）
fx:layers("Torch")                 -- レイヤー名の一覧 {"Flame","Smoke","Sparks"}
```

ワンショット（`looping=false`）は置いただけでは鳴らない。**Trigger の PlayEffect か `fx:play`** で鳴らす。

斬撃や爆発の `.uvfx` を好きな瞬間に出すのは `fx:spawn`。終わったら自動で消え、当たりの時刻に関数が呼ばれる（キーの一覧は `API_REFERENCE.md` §6）:

```lua
function Slash(self)
  local p = self.transform.position
  fx:spawn{ asset = "p_slash_arcane", x = p.x, y = p.y, z = p.z, yaw = self.yaw,
            onEvent = function(hit) log(hit.name, hit.x, hit.y, hit.z, hit.radius) end }
end
```

カスタムシェーダーは**割り当てただけでは全部 0**（波の高さ 0 の水面になる）。値を入れて動かす:

```lua
shader.set("Sea", { effect = 0.4, p1 = 0.6 })   -- 渡した項目だけ書く
local s = shader.get("Sea")                      -- { path, effect, p1..p4, b1..b3 }

function OnUpdate(self, dt)                      -- 時間で動かす（溶ける / 水位が上がる）
  self.t = (self.t or 0) + dt
  shader.set("Sea", { effect = math.min(self.t / 3.0, 1.0) })
end
```

各値の意味はシェーダー自身のヘッダコメントにある。

### カメラの映像をテレビ・モニターに映す（レンダーターゲット）

別のカメラの絵を**毎フレーム画像に描き**、メッシュの材質に貼る。カメラのエンティティで出力先を決め、材質のテクスチャに
`"rt:<名前>"` を書く（レシピは [`EFFECT_RECIPES.md` §7](EFFECT_RECIPES.md)、仕様は [`AUTHORING.md` §6.3](AUTHORING.md)）。

```lua
local cam = scene:findEntity("StudioCam")          -- Camera コンポーネントを持つエンティティ（isActive は false のままでよい）
cam:setRenderTarget("tv_kitchen", 512, 384)        -- 名前, 幅, 高さ（既定 512x384。8〜2048 に丸める）。4 つ目に everyNFrames
cam:setRenderTargetEnabled(false)                  -- 描画を止める（最後の絵は貼られ続ける）。true で再開
cam:setRenderTargetEvery(2)                        -- 2 フレームに 1 回だけ描く（重いシーンの間引き。1 = 毎フレーム）
local info = cam:getRenderTarget()                 -- {name, width, height, enabled, every, rendered, ready} / 無ければ nil
cam:clearRenderTarget()                            -- 出力先を外す（RT を解放。貼った材質は黒に戻る）

local tv = scene:findEntity("KitchenTV")
scene:setMaterialTexture(tv, "emissive", "rt:tv_kitchen")   -- slot: albedo | normal | metalRoughness | emissive
scene:setMaterialTexture(tv, "albedo",   "rt:tv_kitchen")   -- submesh を省略すると全サブメッシュ
scene:setMaterialTexture(tv, "emissive", "")                -- 上書きを外す（元の材質に戻る）
```

- Play と配布ビルドだけ描く。同時に使えるのは **8 本**。TAA / SSAO / SSR / ブルーム / フォグ / パーティクルは RT には掛からない。
- 本画面が読むのは**前フレームまでの絵**（1 フレーム遅れ）。テレビがテレビを映しても落ちない。
- `emissive` は貼っただけでは光らない: `emissiveIntensity`（シーン JSON の `material` / Inspector）も上げる。
- `setRenderTarget` は同じ値で毎フレーム呼んでも資源を作り直さない（大きさを変えたときだけ作り直す。作り直しは一瞬止まる）。

### その他
```lua
log("hp:", hp)                       -- ログ出力（任意個・任意型を tostring 連結、[Lua] 接頭辞）
logWarn("弾切れ")                     -- 警告ログ（黄色）
logError("想定外:", state)            -- エラーログ（赤）
print("同上")                         -- log と同じ経路に出る（素の print はどこにも出ない）
ui:text(x, y, "HUD text", size, r, g, b, a)   -- 画面に文字（再生中のみ）
```
`log`/`logWarn`/`logError`/`print` の出力はエディタの **コンソールパネル**（アセットブラウザの隣タブ）にリアルタイムで出る。
重大度フィルタ（情報/警告/エラー、既定は警告+エラーのみ表示）・テキスト検索・同一メッセージの折りたたみ・行クリックで詳細ペインがある。
下部の入力欄からは Lua を1行その場で実行できる（`scene`/`fx`/`camera` などそのまま使える簡易コンソール）。
入力中は**予測変換**が出る: `time.` や `scene:fi` まで打つと候補がポップアップし、Tab で確定・↑↓ で選択・クリックで挿入できる（候補は実際の Lua 環境から動的に列挙されるので自作のグローバルも出る）。

### 使えない Lua 関数と、代わりの `fs`（ファイル）

スクリプトから OS のコマンドを動かされたり、プロジェクトの外のファイルを読み書きされたりしないよう、
次のものは**使えない**（呼ぶと「nil を呼んだ」エラー）。

| 使えない | 代わり |
|---|---|
| `io.*`（`io.open` / `io.popen` / `io.lines` …） | `fs.read` / `fs.write` / `fs.exists` / `fs.list` |
| `os.*`（`os.execute` / `os.getenv` / `os.remove` …） | なし（時間は `time.*`、乱数は `math.random`） |
| `dofile` / `loadfile` / `package` | なし（共通処理は `require` のモジュールか、コンポーネントに分ける） |
| `require` | **プロジェクトの中だけ**の `require`（下の「モジュール（`require`）」）。標準の `require` ではない |
| `debug.*` / `string.dump` | なし |
| `load(chunk)` でバイトコードを読む | `load` は**テキストのチャンクだけ**（mode は `"t"` 固定。`"b"` を指定しても読めない） |

```lua
-- 読む: assets 相対のパス（配布ゲームでは game.unopak の中を読む）
local text = fs.read("kart/track.txt")          -- 文字列。無ければ nil, エラー文
if fs.exists("bgm/1.mid") then ... end
for _, name in ipairs(fs.list("bgm")) do ... end   -- フォルダは末尾が "/"。assets の一覧は開発中のみ（配布ゲームでは空）

-- 書く: "saves/" の中だけ（セーブ置き場。配布 = %LOCALAPPDATA%/<ゲーム名>/saves、エディタ = <プロジェクト>/.dx12/saves）
local ok, err = fs.write("saves/notes/memo.txt", "こんにちは")   -- true / false, エラー文
local memo = fs.read("saves/notes/memo.txt")                    -- "saves/" 始まりはセーブ置き場から読む
```
- パスは `/` 区切りの相対パス。**絶対パス・`..`・ドライブ指定（`C:`）・`\`・制御文字・予約名（`con` など）は拒否**し、
  シンボリックリンク / ジャンクションでプロジェクトの外へ出る指定も拒否する（`nil, エラー文` / `false, エラー文` が返る。例外にはならない）。
- 書き込みは `saves/` の中だけ。assets へは書けない（配布ゲームの assets は game.unopak の中で読み取り専用）。1 回 16MB まで。
- ゲームの進行データは、まず `save.write` / `save.read`（セーブスロット）を使う。`fs` は「テキストを置く・読む」だけの薄い API。
- MCP の `eval_lua` もコンソールの Lua 入力欄も、同じサンドボックスで動く。

### セーブ（`save`）の戻り値

`save.*` は `.` でも `:` でも呼べる。**`save.read` だけ戻り値が成功と失敗で違う**ので注意:

```lua
local data, info = save.read(1)          -- 成功: data = 保存した値、info = { slot=, savedAt=, meta=, ... }
if not data then
  -- 失敗: nil, err(文字列), info。info.status が "missing"（スロットが無い）/ "bad_json"（壊れている）
  local _, err, failInfo = save.read(1)
  log("読めない:", err, failInfo and failInfo.status)
end
```
`save.write(slot, data, opts?)` は `true` か `false, err`。`save.list()` は全スロットの要約の配列。

### モジュール（`require`）

共通の処理は `assets/modules/` か `assets/lib/` に `.lua` として置き、`require` で読む。

```lua
-- assets/modules/util.lua
local M = {}
function M.clamp(x, lo, hi) return math.max(lo, math.min(hi, x)) end
return M

-- components/Player.lua
local util = require("util")            -- modules/util.lua（無ければ lib/util.lua）
local v    = require("math.vec")        -- '.' も '/' も区切り: modules/math/vec.lua（無ければ modules/math/vec/init.lua）
```
- **探す順**: `assets/modules/` → `assets/lib/` → `assets/scripting.json` の `"modulePaths"`（例 `["shared/"]`）に書いた追加フォルダ。
- **プロジェクトの外へは出られない**: `..`・絶対パス・`\`・ドライブ指定（`C:`）・空の要素・シンボリックリンクはエラー。配布ゲームは `game.unopak` の中から読む。
- **1 回だけ実行**して戻り値を覚える（`return` が無ければ `true`）。同じ名前は何度 `require` しても同じ値。失敗（構文・実行時エラー）は覚えないので、直して保存すれば次の `require` で読み直される。
- **グローバルは全コンポーネントと共有**（モジュールごとの隔離はしない）。状態を持たせたいときは、モジュールのテーブルに入れるか `self` に置く。
- **循環** `require` はエラー（`modules/a.lua -> modules/b.lua -> modules/a.lua` と経路が出る）。
- エラーの位置は `modules/util.lua:7:`（チャンク名 = assets からのパス）。
- **モジュールを書き換えて保存**すると、それを `require` しているコンポーネント（別のモジュール経由も含む）が自動でリロードされる（下のホットリロードの設定に従う）。`game.lua` が読んだものはキャッシュだけ捨てられ、`game.lua` は再実行されない。

### ホットリロード（Play 中に `.lua` を直す）

`assets/scripting.json` で、保存したときの挙動を選ぶ。

```json
{ "hotReload": "preserve", "modulePaths": ["shared/"] }
```
| 設定 | 挙動 |
|---|---|
| `"restart"`（**既存プロジェクトの既定**。ファイルが無い・書いていない） | 従来どおり。`OnDestroy` → `self` を捨てて作り直し → `OnStart` からやり直す |
| `"preserve"`（**新規プロジェクトの既定**。新規作成時にこのファイルが作られる） | **`self` を残したまま、関数だけ差し替える**。`OnStart` は呼ばない。新しい版に `OnReload(self)` があれば 1 回呼ぶ |

`preserve` のとき:
- 実行時に変わった `self.hp` などの値はそのまま残る。宣言した `properties` は差分だけ反映（追加は既定値・消したものは除去・型が変わったものは既定値）。
- **構文エラー・実行時エラー**のときは**古い版がそのまま動き続け**、エラーだけ記録される（Inspector・ログ・`get_script_errors` の `reloadFailed`。ファイル名つき）。直して保存すれば適用される。
  そのリロードで新しく張られたタイマー・タスク・購読は取り消される（旧版の分は残る）。
- **`OnReload` の中のエラー**は、新しい版の `OnUpdate` などは動き続ける（エラー状態にはならない）。エラーは `reloadFailed` として Inspector と `get_script_errors` に出る。次に保存したときも引き続き `preserve` で適用される（`self` は失われない）。
- 保存の途中（**0 バイト**・書き込み中）のファイルは「読めない」として旧版のまま。変更は、続けて 2 回のポーリングで更新時刻とサイズが同じになってから適用する。
- 新しい版に、旧版にあった `OnUpdate` / `OnStart` が**無い**ときは警告をログに出す。
- `OnStart` で `self.util = require("util")` のように **`self` に入れたモジュールは、`preserve` では旧モジュールのまま**（`self` を引き継ぐため）。モジュールの書き換えを反映したいときは `OnReload(self)` で取り直す（`self.util = require("util")`）。
- モジュール（`require` したファイル）を書き換えたとき、読み直しに失敗したら**旧モジュールを使い続ける**。成功したときだけ差し替える。空のモジュールはエラー（キャッシュしない）。大文字小文字の違う名前（`Util` と `util`）は同じモジュール。`scripting.json` の `modulePaths` は最大 16 件。
- ファイルの一番上の `local x = 0` のような**ローカル変数の値は引き継がれない**。残したい状態は `self` に書く。
- **購読・タイマー・タスク（`events:on` / `time.every` / `time.after` / `task.spawn`）の扱い**:
  `OnStart` で張ったものは**古い版の関数を握ったまま**なので、そのままだと「保存したのに効かない」ことになる。そこで:

  | 新しい版 | 購読・タイマー・タスク |
  |---|---|
  | `OnReload(self)` が**ある** | **全部解除**してから `OnReload` を呼ぶ。張り直しは `OnReload` に書く（`OnStart` と同じ内容でよい） |
  | `OnReload` が**無い** | そのまま残る（古い版のコードで動き続ける）。`OnUpdate` など毎回引き直す関数だけ新しくなる |

  ```lua
  function OnStart(self)
    self.hp = 100
    self:bind()                      -- 張る処理は 1 つの関数にまとめる
  end
  function OnReload(self) self:bind() end   -- 保存のたびに張り直し（古い購読は自動で外れている）
  ```
  ファイルの一番上（関数の外）で `events:on` などを呼ぶのは避ける（保存のたびに実行される。`preserve` では二重にならないよう取り消されるが、そのコンポーネントの購読にはならない）。
- `game.lua` の保存は今までどおり Play のやり直しが要る。「`OnDestroy` を呼んで全部作り直す」Inspector の Reload ボタンは、どちらの設定でも従来どおり（`self` ごと作り直す）。
- `OnStart` が終わっていない・エラーで止まっているコンポーネントは、引き継ぐ状態が無いので設定に関わらず作り直す。

### コンポーネントどうしのやり取り（`getScript` / `send` / events の型）

```lua
-- 別のコンポーネントの状態を読む（self テーブルがそのまま返る）
local h = scene:findEntity("Enemy"):getScript("Health")    -- "Health" / "Health.lua" / "components/Health.lua"
if h then h.hp = h.hp - 10 end

-- メッセージを送る: 相手の OnMessage が、同じフレームの更新の最後に呼ばれる
scene:findEntity("Enemy"):send("damage", 25, { source = self.name })
-- 受け側（Health.lua）
function OnMessage(self, name, amount, info)
  if name == "damage" then self.hp = self.hp - amount end
end

-- events: Entity と浅いテーブルを渡せる（数値 id の比較が要らない）
events:emit("hit", { source = self_entity, damage = 5, pos = Vec3.new(1, 2, 3), tags = { "fire", "crit" } })
events:on("hit", function(d)
  if d.sourceEntity:isValid() then log(d.sourceEntity.name, d.damage) end   -- source（数値 id）も従来どおり届く
end)
local e = scene:entityById(some_id)   -- 数値 id から Entity。削除済みは nil
```
- `send` の引数と `emit` の `data` の値は number / string / bool / Entity / Vec3 / 浅いテーブル（1 段）。テーブルは**コピー**して渡す（受け手が書き換えても他に見えない）。入れ子のテーブル・関数・userdata は警告して落とす。
- 物理接触など C++ が出すイベント（`engine.contact.*`）にも `sourceEntity` / `otherEntity` が付く。
- `e:destroy(delay?)` と `scene:remove(e)` は**子孫も一緒に消す**（子 → 親の順。子にも `OnDestroy` が呼ばれ、消えた親を指す子は残らない）。`delay` に数値以外を渡すとエラー。`send` / `scene:instantiate` は 1 フレームに 4096 件まで（超えると Lua エラー）。`getScript` は読み込みエラー中のコンポーネントには nil を返す。
- 親子・破棄・検索・プレハブ: `e:setParent(p)` / `e:getParent()` / `e:children()` / `e:destroy(delay?)` / `scene:findAll(名前またはタグ)` / `scene:instantiate("prefabs/enemy.prefab", pos, rot, function(e) ... end)`（生成はフレーム境界。コールバックで受ける）。

### 実行時間の上限（無限ループで固まらない）

`OnStart` / `OnUpdate` / イベント・RPC のハンドラ / コルーチン（`task.spawn`・`time.after`）/ `eval_lua` は、
**1 回の呼び出しが約 3 秒を超えると中断**される（`while true do end` など）。

- 監視スレッド方式なので、普段の実行速度には影響しない（フックを張るのは期限を過ぎたときだけ。判定は 50ms 間隔）。
  C の関数の中（巨大な文字列処理など）は止められないため、`string.rep` / パターン関数は入力の大きさに上限がある。
- コンソールに「スクリプトが長時間戻らないため止めました: ファイル名」が出る。
- コンポーネントの `OnUpdate` / `OnStart` が超えたら、そのスクリプトだけがエラー状態になり止まる（Inspector の再読込で復帰）。
  `game.lua` の `OnUpdate` が超えたら、その `OnUpdate` を止める。`task` / `time.after` が超えたら、実行中のタスクとタイマーを全部止める。
- 待ちたいときは `wait(sec)` / `waitFrames(n)`（コルーチン）を使う。重い処理は数フレームに分ける。

### どのスクリプトが重いか（処理時間の計測）

上の実行時間の上限と同じ入口（`OnStart` / `OnUpdate` / イベント・RPC のハンドラ / `time`・`task` の tick / `OnDestroy` / `eval_lua`）で、
呼び出しの開始と終了の時刻の差を **スクリプトごと・コールバックごと**に集計している（常時 ON。Play を始めるたびに取り直す）。
Lua のフックは増やさず、時計を 1 回余計に読んで集計表へ足すだけなので、普段の実行速度はほぼ変わらない
（計測は `tests/lua_profile_test.cpp`: Guard 1 回あたりの追加は 1 マイクロ秒未満）。入れ子（`OnUpdate` の中で呼ばれたイベントハンドラなど）は外側の時間に含まれ、別には数えない。

- エディタ: コンソールの **「Lua 時間」** をオンにすると、ログの代わりに表が出る（スクリプト / コールバック / 平均 ms / 最大 ms / 回数 / フレーム ms。フレームあたりが大きい順）。
- MCP: `dx12_perf_stats` の `luaTop[]`（上位 10 件）と `luaTotalMs`。
  `{script, callback, avgMs, maxMs, calls, frameMs}` — `avgMs` = 1 回の平均、`maxMs` = 直近約 240 フレームの 1 回の最大、`calls` = Play 開始からの回数、
  `frameMs` = 1 フレームあたりの合計（並び順の基準）。
- `callback` は `OnUpdate` / `OnStart` / `event`（`events:on` のハンドラ。購読したスクリプトの名前で出る）/ `timer`（`time.after`・`every`・`task` を回す tick 1 本ぶん。タスクとタイマーは同じ tick の中で回るので分けない）/
  `OnDestroy` / `load`（.lua の読み込み）/ `eval` / `rpc` / `sequence` / `ai` / `tween`。

### Lua のテスト（`--lua-test` / `dx12_lua_test`）

コンポーネントやゲームのルールを、窓も GPU も無しで自動テストできる。プロジェクトの **`tests/**/*.test.lua`** に書く。

```
DX12Engine.exe --lua-test <プロジェクトのフォルダ> [パターン] [--out result.json]
```
- 結果は **JSON**（標準出力。`--out` でファイルにも）。終了コード **0 = 全部通った / 1 = 失敗あり / 2 = 実行できなかった**（テストが 0 件・読み込み失敗を含む）。
- パターンは `<ファイル> :: <テスト名>` への部分一致（大文字小文字を無視。`*` は任意の並び）。例: `door` / `Door*openHeight`。
- MCP: **`dx12_lua_test {project, pattern?, timeoutSec?, verbose?, engine?}`**（起動中のエディタには触らない別プロセス。失敗は `message` に `tests/x.test.lua:行:` 付きで返る）。
- テスト 1 件ごとに **Play 開始と同じ順序で Lua を作り直す**（`game.lua` の `OnStart` まで走る）ので、グローバルや購読が件どうしで漏れない。

```lua
-- tests/door.test.lua
describe("Door", function()
  test("イベントで開いて、openHeight で止まる", function()
    local door = spawn("Door1", "components/Door.lua", { openHeight = 2, speed = 4 })
    step(1)                                  -- OnStart を走らせる
    emit("door_open")                        -- events:emit
    seconds(2)                               -- 2 秒ぶん進める（= step(120)）
    expect(door.transform.position.y):toBeNear(2, 0.001)
  end)
end)
```

| 関数 | 内容 |
|---|---|
| `test(名前, fn)` / `it` / `describe(名前, fn)` | テストの登録。`describe` は入れ子にでき、名前は `A > B > テスト名` になる |
| `step(n)` / `seconds(sec)` | 時間を進める。1 フレーム = 1/60 秒で `OnUpdate` → コンポーネントの `OnUpdate` → Trigger → イベントの配送の順に回す。1 件で進められるのは合計 36000 フレームまで |
| `spawn(名前, スクリプト?, props?)` | Transform だけのエンティティを作り、`assets` 相対のスクリプトを付けて返す。`props` は `{ 名前 = 値 }`（数値・真偽・文字列・`{x,y,z}`/`Vec3`。スクリプトの `properties` に宣言した名前だけ）。次の `step` で `OnStart` が走る |
| `emit(名前, ...)` | `events:emit`。購読者への配送はフレームの区切り（`step` の中）で行われるので、`emit` したあとは `step` / `seconds` で進めてから確かめる |
| `entity(名前)` / `destroy(e)` | `scene:findEntity` / `scene:remove` |
| `expect(値):toBe(x)` | `==`。ほかに `toEqual`（深い比較・`Vec3` 対応）/ `toBeNear(x, 許容=1e-4)`（数値・`Vec3`）/ `toBeTruthy` / `toBeFalsy` / `toBeNil` / `toBeGreaterThan` / `toBeLessThan` / `toContain`（文字列・テーブル）/ `toThrow(部分文字列?)`。`expect(値).never:toBe(x)` で否定 |
| `fail(メッセージ)` | その場で失敗にする |

- **期待が全部通っても、Lua のエラーが出ていたら失敗にする**（コンポーネントの `OnUpdate` のエラー・`task` / `time` / イベントのエラー・`game.lua` の `OnUpdate` の停止）。メッセージは Inspector と同じ `file:line` つき。
- `spawn` は GPU が無いので描画（メッシュ）を持たない。見た目ではなく**振る舞い**（位置・状態・イベント）をテストする。物理・カメラ・音はテストでは null（呼ぶとエラーになる）。
- テストで使う名前（`test` `describe` `expect` `step` `seconds` `spawn` `emit` `entity` `destroy` `fail`）は `game.lua` のグローバルと被らないようにする。
- 見本: `tests/golden/lua_test_project/`（`DX12Engine.exe --lua-test tests/golden/lua_test_project` が全部通る）。
- レシピ集（そのまま貼れる回転・追従・体力・ドア・トリガー。どれも `--lua-test` で検証済み）は [`LUA_COOKBOOK.md`](LUA_COOKBOOK.md)。
  新規プロジェクトを作ると、レシピの部品が `assets/components/`、そのテストが `tests/` に入る（既にあるファイルは上書きしない）。
- **VS Code のスニペット**: 型定義（`.dx12/lua-defs/`）と同じ場所（プロジェクト作成時と、メニュー「ツール > Lua の型定義を配置」）に `.vscode/dx12-lua.code-snippets` が出る（既にあれば触らない）。
  `.lua` で `dx12-` と打つと候補が出る: `dx12-component`（雛形）/ `dx12-prop-float` `int` `bool` `string` `vec3` `color` `entity`（properties の 1 行）/
  `dx12-onstart` `dx12-onupdate` `dx12-ondestroy` / `dx12-events-on` `dx12-events-emit` / `dx12-time-after` `dx12-time-every` / `dx12-task` / `dx12-test`（テストの雛形）`dx12-test-case` `dx12-expect`。

### 物理ハードウェア（hw）— Arduino / ESP32 を入力・出力に
USB でつないだボードのボタン・ダイヤル・センサーを読み、LED・振動を動かす。設定は `assets/hardware.json`（`docs/HARDWARE.md`）。配布ゲームでも動く。
```lua
local radio = hw.device("radio")
if radio.connected then                 -- ★プロパティ（radio:connected() ではない）
  local f = radio:get("dial")           -- 正規化値 0..1
  if radio:pressed("btn") then log("押した") end
  radio:set("led", f)                   -- 出力 0..1
end
for _, d in ipairs(hw.list()) do print(d.name, d.connected) end
```
hardware.json の `"actions": { "btn": "Jump" }` と書けば、`actions.pressed("Jump")` がボタンでもキーボードでも立つ（実機が無くても開発できる）。

### 敵の頭脳（ai / Brain）とナビ
敵やNPCの「見る・聞く・覚える・選ぶ・歩く」はエンジンが持つ。スクリプトは**行動の中身**だけ書く。
```lua
function OnStart(self)
    local b = ai.brain(self, { targets = "MainCamera", sightRange = 25 })   -- Brain が無ければ付く
    b:action("wander", { weight = 0.2, update = function(b)
        if b:moveState() ~= "valid" or b:arrived(1.5) then
            local t = b:randomPoint(b:position(), 30); if t then b:moveTo(t) end
        end end })
    b:action("chase", { considerations = {
            { input = "target.seen", curve = "step" },                              -- 見つけている
            { input = "target.distance", min = 0, max = 30, curve = "linear", invert = true } },
        update = function(b) b:moveTo(b:lastKnown(), 6.0) end })
end
```
- 移動は `b:moveTo`（ナビの通路 + 群衆回避。壁を抜けない・ナビの外へ出ない・Transform はエンジンが書く）
- 物音は `ai.emitSound(pos, 半径, {source = プレイヤー})`。壁越しは届く半径が `occlusion` 倍になる
- 「なぜその行動か」は `b:scores()`、エディタで選ぶとシーンビューに視界と得点、MCP は `brain_state`
- 乱数は `b:random()`（シード付き）。`math.random` を AI の判断に使うと毎回結果が変わる
- 緊張の拍（静寂 / 気配 / 追跡 / ヒント）はディレクターのひな型 `assets/components/AiDirector.lua` を参照
- 細かい API は [API_REFERENCE.md](API_REFERENCE.md) の nav / ai を参照

### ゲーム内UI（コンポーネント方式）
`ui:text/button/image/rect` は**簡易/デバッグ用**の即時 API。タイトルメニューや HUD 一式など恒常的な画面は、
Hierarchy の「作成」→「UI（ゲーム内UI）」で `UICanvas`/`UIRect`/`UIImage`/`UIText`/`UIButton` コンポーネントの
ツリーをエディタで組んで作る（Unity uGUI 相当の retained-mode UI）。スクリプトからは表示中の値だけを書き換える:

```lua
scene:setUiText(scoreLabel, "SCORE: " .. tostring(score))   -- テキスト書き換え
scene:setUiColor(hpBarFill, 1, hpRatio, 0, 1)                -- 色（UIImage優先/無ければUIText）
scene:setUiFill(hpBarFill, hp / maxHp)                       -- ゲージの残量（UIImage.fillAmount 0..1）
scene:setUiVisible(pausePanel, isPaused)                     -- 表示/非表示
scene:setUiTexture(weaponIcon, "textures/ui/icon_sword.png") -- 画像差し替え
scene:setUiRotation(titleLogo, -8)                           -- 回転（度・時計回り。子孫ごと回る見た目の変換）
local deg = scene:getUiRotation(titleLogo)                   -- 現在の回転角を読む

-- スライダー/トグル（値変更は onChangeEvent で受ける。e.value に実値/1・0 が入る）
events:on("volumeChanged", function(e) audio:setMasterVolume(e.value) end)
events:on("muteToggled",   function(e) audio:setMasterVolume(e.value == 1 and 0 or 1) end)
local v  = scene:getUiSlider(volSlider)   -- 現在値を読む
scene:setUiSlider(volSlider, 0.8)         -- スクリプトから設定（イベントは発火しない）
local on = scene:getUiToggle(muteToggle)
scene:setUiToggle(muteToggle, true)
```

ゲームパッド/キーボードの UI 操作は**設定不要で常時有効**: 矢印/D-pad/左スティックでフォーカス移動、
Enter/Space/A で決定（フォーカスリング表示）。フォーカス中のスライダーは左右で値が変わる。

見た目の装飾は Inspector で設定する: `UIImage` は**形状**（`shape`: 矩形/楕円/リング(円形ゲージ)/ダイヤ/六角形/三角形。
テクスチャは形で切り抜かれる=丸アイコン等）・**放射 fill**（`fillDir`=放射でクールダウン円。`fillOrigin`=開始角）・
**分割ゲージ**（`segments`=スタミナ/弾数チャンク）・グラデーション（横/縦/斜め/**放射**）・グロススイープ
（`gradientScrollSpeed`≠0 で終端色の光帯がグラデ方向へ流れる。ガチャボタンの光沢流し）・
**タイルパターン**（`uvMax`>1 で繰り返し + `uvScroll` で流れる警告帯/背景ストライプ）・
枠線（実線/**破線**/**コーナーブラケット**=SF HUD 定番）・ドロップシャドウ、
`UIText` は縁取り・影・カスタムフォント（assets 相対の .ttf/.otf）・タイプライター（`typewriterSpeed`=文字/秒）・
**字間**（`letterSpacing`。タイトルの字間広げ）・**文字アニメ**（`charAnim`: ウェーブ/ジッター/レインボー）・
**テキストグラデ**（金色タイトル等）・**リッチテキスト**（`rich=true` でテキスト内の
`[c=RRGGBB]色[/c]` / `[wave]..[/wave]` / `[shake]..[/shake]` / `[rainbow]..[/rainbow]` をスパン装飾として
解釈。`scene:setUiText` で流し込む会話文の一部だけ赤くする/揺らすのに使う。入れ子なし・閉じ忘れは文末まで・
不正/未知のタグはそのまま表示。wrap とは非両立＝wrap 優先、テキストグラデは rich では無効）、
`UIRect` は `rotation`/`skewX`（度）による傾きと `clipChildren`（子をマスク=ワイプ/マーキー）に対応している。

**自動レイアウト**: `UILayout` コンポーネント（VBox/HBox/Grid）を親に付けると、直下の子（UIRect 持ち）へ
セル矩形が順番に配られる＝手動 offset 計算なしでメニュー列/ツールバー/インベントリが組める。
子はセル内で自身のアンカーどおりに解決される（全面ストレッチの子はセルいっぱい）。
スクロールリストは UIScrollView の子に UILayout 持ちコンテンツノードを置く。
スクロール操作はホイールに加え**ドラッグ/フリック(慣性)**にも対応（`dragScroll` で許可、
`flickDecay`=慣性の減衰率/秒。0=慣性なし。ドラッグでスクロールした押下はリスト内ボタンのクリックにならない）。

**動的 UI（アニメーション/イージング）**: `UIAnimator` コンポーネント（Inspector の「✚ コンポーネント追加 > UI Animator」）で
出現アニメ（フェード/ポップ/スライド/スピン/バウンド落下/フリップ/シェイク）・ボタンのホバー/押下スケール・ループ（浮遊/パルス/点滅/スピン/スウィング）をノーコード設定できる。
スクリプトからはトゥイーンで自由に動かせる:

```lua
scene:tweenUi(menu,  { dx = 200, duration = 0.4, easing = "bounce" })  -- 右へ200pxバウンス移動
scene:tweenUi(popup, { scale = 1.2, alpha = 0, duration = 0.25 })      -- 拡大しながらフェードアウト
scene:tweenUi(icon,  { rotate = 360, duration = 0.5 })                 -- 1回転（度・絶対目標値）
scene:tweenUi(card,  { scaleY = 1, duration = 0.35, easing = "back" }) -- 縦つぶれから開く（フリップ風）
scene:tweenUi(hpBar, { color = {3, 0.3, 0.3}, duration = 0.1 })        -- 赤フラッシュ（1超え=輝き）
scene:tweenUi(hpBar, { shake = 10, duration = 0.4 })                   -- 振動（減衰付き）
scene:tweenUi(hpFill, { fill = 0.35, duration = 0.3 })                 -- ゲージをなめらかに減らす
scene:tweenUi(scoreText, { countTo = 12800, countFmt = "%06d",         -- 数字ロール + 完了SE
                           duration = 0.8, easing = "expo",
                           onComplete = function() audio:playSFX("se/coin.wav") end })
scene:stopUiTweens(btn)  -- 進行中の tween を全打ち切り（連打対策）
scene:showUi(winPanel)   -- UIAnimator の出現アニメを再生して表示
scene:hideUi(pauseMenu)  -- 出現アニメの逆再生で消す（子孫ごと。戻すのは showUi）
```
`easing` は `"linear" / "in" / "out" / "inOut" / "back"（勢い） / "bounce" / "elastic" /
"expo"（鋭い減速=スナップ感） / "inBack"（溜め） / "inOutBack" / "quint"（強い減速） / "sine"（ゆったり）`。
使い分けの定石: パネル移動は `out`/`expo`、ボタンの触感は `back`、祝祭の演出（結果/ガチャ）だけ `elastic`/`bounce`。
`dx/dy` はレイアウト（UIRect offset）を実際に動かすので終了位置でクリックも効く。`scale/scaleX/scaleY/alpha` は見た目だけ（子孫にまとめて掛かる）。
`rotate`（度・絶対目標値）も見た目だけで、`setUiRotation` の値に加算合成される。
`color={r,g,b}` は RGB 乗算の絶対目標値（完了後も持続。`{1,1,1}` へ戻して解除）。
`fill` は UIImage.fillAmount、`countTo` は UIText への数字ロール、`onComplete` は完了時コールバック（SE 同期/チェーン用）。

定番演出は `uifx.*` のワンライナーが楽（プレリュード組み込み。`e` はボタンイベントの `e.source` そのまま可）:
```lua
uifx.punch(e.source)          -- ボタンを押した感（膨らんで戻る）
uifx.flash(hpBar, 3, .3, .3)  -- 赤フラッシュ
uifx.hit(hpBar)               -- 赤フラッシュ + 振動（被ダメ定番）
uifx.bounceIn(resultPanel)    -- ぽよんと登場
uifx.flipIn(card)             -- ぺしゃんこ→開く
uifx.popOut(popup)            -- 縮んで消える
uifx.stagger(menuItems, 0.07, uifx.slideInLeft)  -- メニュー項目の順次入場（相場 0.05〜0.10s）
uifx.countTo(scoreText, 12800, 0.8, "%06d")       -- スコアの数字ロール
uifx.damageBar(hpFill, hpGhost, 0.42)             -- ゴーストバー付きダメージ（遅延削れ）
uifx.heartbeat(skillIcon)                         -- クールダウン完了のドクン
```
他に `uifx.shake / fadeIn / fadeOut / slideInLeft / slideInRight / slideInUp / popIn / fillTo / wiggle`。

**タイプライター（会話文の1文字ずつ表示）**: `UIText.typewriterSpeed`（文字/秒）を設定するだけ。
`scene:setUiText` で文字列を変えると先頭から再生し直す。スキップ/送り判定:
```lua
if keyPressed("SPACE") then
  if scene:isUiTypewriterDone(msg) then nextLine()          -- 全文表示済みなら次の行へ
  else scene:setUiTypewriter(msg, 0) end                    -- 途中なら全文表示へスキップ
end
```

ボタンのクリックは `events:on` で受ける（`UIButton.onClickEvent` に設定した名前で発火。`data.source` にボタンのエンティティID）:
```lua
function OnStart(self)
    events:on("start_clicked", function(data) goToScene("scenes/game.json") end)
end
```
詳細は API_REFERENCE.md の「ゲーム内UI（コンポーネント方式）」セクション、使い方サイト(`docs/index.html`)を参照。

---

## 低レベル API（細かい制御が要るとき）

高レベル API は内部でこれらを使っている。直接使ってもよい。

```lua
local e = scene:findEntity("Player")     -- 名前でエンティティ取得
if e and e:isValid() then
    e.transform.position = Vec3.new(0, 0.5, 0)  -- 位置（.rotation .scale も同様）
end

input:isKeyDown(KEY_W)                    -- KEY_W / KEY_ESCAPE ... 定数
input:isKeyPressed(KEY_SPACE)

input:isPadButtonDown(0, PAD_A)           -- pad=0(1台目), PAD_A / PAD_RB ... 定数
input:getPadLeftStickX(0)                 -- スティックXY・トリガー・振動も input: 経由

local hit = physics:raycast(origin, dir, maxDist)  -- RaycastHit{hit,distance,point,normal,entity}。4つ目に除外する Entity も渡せる
-- hit.entity は当たった相手（キャラ CharacterController も当たる。始点が自分のカプセルの中なら自分は無視される）
local near = physics:overlapSphere(pos, 2.0, 16, self.entity)  -- 形状で判定（回した壁も正しく）。4つ目は結果から除く Entity
physics:applyImpulse(e, Vec3.new(0, 5, 0))

-- warp(e,x,y,z) は任意座標へ即テレポート。CharacterController は
-- e.transform.position に書いても毎フレーム上書きされて効かないので、
-- 「穴に落ちたら開始地点へ戻す」ような復帰処理には必ずこちらを使う。
if e.transform.position.y < -25 then
    physics:warp(e, startX, startY, startZ)  -- CC なら縦速度もリセットされ、着地直後の再落下を防ぐ
end

scene:setSpriteAlpha(e, 0.4)             -- Sprite2D の不透明度(0..1)。半透明演出(毎フレーム可)
scene:setSpriteEffect(e, 0.5)            -- カスタムスプライトシェーダーへの汎用値(毎フレーム可)
scene:setSpriteParams(e, 1, 0.5, 0, 0)   -- カスタムスプライトシェーダーへの汎用float4(毎フレーム可)
scene:setSpriteUV(e, 0, 0, 0.25, 1)      -- Sprite2D の uvMin/uvMax 直接指定(アトラス切替)
scene:setSpriteScroll(e, 0.5, 0)         -- UVスクロール速度(単位/秒)。溶岩/滝/背景ループ
scene:setSpriteAnim(e, 4, 8, 0, 0)       -- フリップブック(frames,fps,cols,row)。frames=0で停止
scene:setMeshEffect(e, 0.5)              -- カスタムメッシュシェーダーへの汎用値(毎フレーム可)
scene:setMeshParams(e, 1, 0.5, 0, 0)     -- カスタムメッシュシェーダーへの汎用float4(毎フレーム可)

local cam = scene:findEntity("MainCamera")
cam:setFov(40)                           -- 構え/スコープのズーム(度・5〜150)。
                                         -- ★毎フレーム絶対値で書くこと(レンダラ側へ書いても翌フレームに戻る)

fadeToScene("scenes/title.json", 1.0)    -- 低レベルの遷移（秒を省くと 1.0）
transitionToScene("scenes/select.json", "shatter")     -- 演出付き遷移（ID 指定。秒を省くとプリセットの秒）
transitionToScene("scenes/select.json", "spiral", 1.3) -- 秒も指定する
-- ID は 28 種類。一覧は docs/API_REFERENCE.md「トランジションのプリセット」を参照。
-- 番号でも渡せるが（0=暗転 1=横ワイプ 2=アイリス …）覚えなくていい ID 文字列を推奨。
loadScene("scenes/level1.json")          -- 即ロード（フェード無し）
loadScene("scenes/ch2.json", { loading = "keyart", image = "ui/chapter2.png" })  -- この 1 回だけロード画面を上書き（詳細は API_REFERENCE「ロード画面」）
nextScene()                              -- sceneflow の次へ
preloadScene("scenes/select.json")       -- 次シーンのテクスチャ/モデルを先読み(切替はしない。遷移カクつき対策)
                                         -- ★同期。読み終わるまで戻らないのでロード画面では使わない
preloadSceneAsync("scenes/select.json")  -- 非同期版。1フレーム10msずつ読むので絵が止まらない
local p = scenePreloadProgress()         -- 0..1(未要求/完了は1)。ロード画面の帯はこれで動かす
local f = scenePreloadCurrent()          -- いま読んでいるファイル(assets相対。無ければ "")

-- メニュー表示時に既定ボタンへフォーカスを当てると、矢印/D-pad/スティックで移動・
-- Enter/Space/A で決定のフォーカスナビが即使える(リングはエンジンが描画)
setUiFocus(scene:findEntity("StartButton"))
```

---

## 当たり判定について

- 高レベルの `actor(..., { solid = {...} })` + `moveTopDown` は、相手を **箱(AABB, XZ平面)** とみなした
  軽量な当たり判定。`box` プリミティブは「半径 0.5 × scale」で扱う。トップダウン移動向け。
- 物理的な剛体衝突（落下・反発・スタック）が要るなら、エディタで `RigidBody` と各コライダーを付けて
  物理エンジン（Jolt）に任せる。スクリプト不要。
- 「侵入した瞬間に発火」するトリガーと衝突イベントは**両方とも実装済み**。
  - トリガー: `Trigger` コンポーネント + アクション 11 種（Enter/Exit/Stay）。→ `docs/AUTHORING.md` §4
  - 剛体の接触: `engine.contact.enter` / `engine.contact.exit` がイベントバスへ流れる
    （`PhysicsSystem` が発火）。`events:on("engine.contact.enter", fn)` で拾える。

---

## 物理のレイヤーとキャスト

`RigidBody` / `CharacterController` に `layer`（0..31）がある。名前と「どれとどれが衝突するか」の行列は
プロジェクトで 1 つ（`assets/physics_layers.json`。エディタは エンジン設定 > 物理レイヤー、MCP は `physics_layers`）。
初期は `Default / Player / Enemy / Projectile / Trigger / IgnoreRaycast` で、衝突はすべて有効。何も設定しなければ従来と同じ。

クエリ（`raycast` / `raycastAll` / `sphereCast` / `capsuleCast` / `boxCast` / `overlapBox` / `overlapSphere`）は
最後の引数に `opts = {mask=, ignore=}` を取る。`mask` を省略すると IgnoreRaycast 以外の全部。
戻りは `{hit, entity, point, normal, distance, fraction, layer}`。

### レシピ 1: 弾は敵にだけ当てる
```lua
local hit = physics:raycast(muzzle, dir, 100, { mask = { "Enemy" }, ignore = self.entity })
if hit.hit then
  log("敵に命中", hit.distance, hit.layer)
end
-- 壁も当てたいなら mask = layers.mask("Enemy", "Default")
```

### レシピ 2: 近接の振り（球を前へ動かす）
```lua
local pos = self.entity.transform.position
local hit = physics:sphereCast(pos + Vec3.new(0, 1, 0), 0.4, forward, 1.5,
                               { mask = layers.mask("Enemy"), ignore = self.entity })
if hit.hit then
  log("命中", hit.distance, hit.point.x, hit.point.y, hit.point.z)   -- ここで hit.entity にダメージを入れる
end
-- 範囲の全員: physics:sphereCast(..., { mask = ..., all = true }) で近い順の配列
```

### レシピ 3: カメラを壁にめり込ませない
```lua
-- プレイヤーの頭から後ろへ球を動かし、当たった手前で止める
local head = target.transform.position + Vec3.new(0, 1.6, 0)
local want = 4.0
local hit = physics:sphereCast(head, 0.25, backDir, want,
                               { mask = layers.except("Player", "IgnoreRaycast"), ignore = target })
local dist = hit.hit and math.max(hit.distance, 0.3) or want
cam.transform.position = head + backDir * dist
```

行列で外した組は物理でも素通りになる（例: 弾 `Projectile` と味方 `Player` を `layers` で外す）。
静的同士は常に衝突しない。キャラ同士の押し合いは行列の対象外。`triggers` は予約で、いまは効果がない（Trigger 部品は物理体を持たない）。

---

## ゲームの状態と接触コールバック

### レシピ 1: スコアとステージ進行をシーンをまたいで持つ
`game.state` は `loadScene` で Lua が作り直されても残る（Play を始めると空、Stop で捨てる）。

```lua
-- game.lua
function OnStart()
  game.state.stage = game.state.stage or 1
  game.state.score = game.state.score or 0
end

-- コンポーネント（コインなど）
function OnContactEnter(self, other, contact)
  if other.name == "Player" then
    game.state.score = game.state.score + 10
    scene:entityById(self.entity):destroy()
  end
end

-- ゴールで次のステージへ。state はそのまま残る
function OnStageClear()
  game.state.stage = game.state.stage + 1
  local ok, err = game.saveState("autosave")   -- ディスクへ。失敗は false, 理由
  if not ok then logWarn("セーブに失敗: " .. err) end
  loadScene("scenes/stage" .. game.state.stage .. ".json")
end

-- タイトルの「つづきから」
if game.hasState("autosave") and game.loadState("autosave") then
  loadScene("scenes/stage" .. game.state.stage .. ".json")
end
```

入れられるのは数値・文字列・真偽・入れ子のテーブルだけ。関数や Entity を入れると、セーブとシーン切替の時点で `game.state.<場所>: function` のように場所つきのエラーになる（Entity は名前や GUID を文字列で持つ）。

### レシピ 2: 着地の衝撃で音と粒を出す
`OnContactEnter` の `contact.impulse` は接触の瞬間の強さの目安（箱の質量 × 近づく速さ。実際のインパルスではない）。`contact.normal` は相手から自分へ向くので、上向きなら床に着地している。

```lua
properties = { { name="hardLanding", type="float", default=20.0, min=0, max=500, label="音を出す衝撃" } }

function OnContactEnter(self, other, contact)
  if contact.normal.y < 0.7 then return end       -- 上から乗った接触だけ（壁は無視）
  if contact.impulse < self.hardLanding then return end
  audio:playSFX("sfx/land.wav", math.min(1.0, contact.impulse / 200))
  fx:burst{ x=contact.point.x, y=contact.point.y, z=contact.point.z, count=12 }
end
```
`OnContactStay` は触れている間は毎フレーム（使うスクリプトがあるときだけ物理側で積む）、`OnContactExit` は離れたときに 1 回。
物理の更新を触るなら `OnFixedUpdate(self, dt)`（固定ステップごと。力を加えるのはここ）、カメラ追従は `OnLateUpdate(self, dt)`（全 `OnUpdate` の後）に書く。

---

## 命名のおすすめ（プランナー / AI 共通）

- プレイヤー = `Player`、ゴール = `Goal`、見下ろしカメラ = `GameCamera`、壁 = `Wall1`,`Wall2`,…
- この命名にしておくと、高レベル API の既定値とそのまま噛み合う。
