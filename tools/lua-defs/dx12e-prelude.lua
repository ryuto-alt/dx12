---@meta
-- ============================================================
--  Uno Engine — 高レベル prelude ヘルパーの型定義
--  ◆ 正（source of truth）: src/scripting/ScriptEngine.cpp の
--      LoadPrelude() 内 kPrelude（自動ロードされる Lua コード）
--  ◆ prelude にヘルパーを追加・変更したら必ずこのファイルも更新すること
-- ============================================================

-- ============================================================
-- 入力（文字列キー名で済ます簡易版）
-- ============================================================

---`keyDown` / `keyPressed` に渡せるキー名
---@alias KeyName
---| "W"
---| "A"
---| "S"
---| "D"
---| "E"
---| "Q"
---| "UP"
---| "DOWN"
---| "LEFT"
---| "RIGHT"
---| "SPACE"
---| "SHIFT"
---| "TAB"
---| "ENTER"
---| "ESC"
---| "ESCAPE"

---キーが押されている間ずっと true
---@param name KeyName
---@return boolean
function keyDown(name) end

---キーを押した瞬間だけ true
---@param name KeyName
---@return boolean
function keyPressed(name) end

-- ============================================================
-- gamepad: Xbox コントローラー簡易API（pad 省略時は 0 = 1台目）
-- ============================================================

---`padDown` / `padPressed` / `padReleased` に渡せるボタン名
---@alias PadButtonName
---| "A"
---| "B"
---| "X"
---| "Y"
---| "LB"
---| "RB"
---| "BACK"
---| "START"
---| "LSTICK"
---| "RSTICK"
---| "DPAD_UP"
---| "DPAD_DOWN"
---| "DPAD_LEFT"
---| "DPAD_RIGHT"

---指定パッドが接続されているか
---@param pad? integer 省略時 0（1台目）
---@return boolean
function padConnected(pad) end

---ボタンが押されている間ずっと true
---@param name PadButtonName
---@param pad? integer 省略時 0（1台目）
---@return boolean
function padDown(name, pad) end

---ボタンを押した瞬間だけ true
---@param name PadButtonName
---@param pad? integer 省略時 0（1台目）
---@return boolean
function padPressed(name, pad) end

---ボタンを離した瞬間だけ true（チャージ攻撃の離し際判定などに）
---@param name PadButtonName
---@param pad? integer 省略時 0（1台目）
---@return boolean
function padReleased(name, pad) end

---スティックの傾き（デッドゾーン適用済み、各軸 -1..1）
---@param side "left"|"right"
---@param pad? integer 省略時 0（1台目）
---@return number x
---@return number y
function padStick(side, pad) end

---トリガーの押し込み量（デッドゾーン適用済み、0..1）
---@param side "left"|"right"
---@param pad? integer 省略時 0（1台目）
---@return number
function padTrigger(side, pad) end

---振動（low=低周波・強モーター、high=高周波・弱モーター、共に0..1）
---seconds を渡すとその秒数後に自動停止。省略時は padVibrate(0, 0) するまで鳴り続ける。
---@param low number
---@param high number
---@param seconds? number
---@param pad? integer 省略時 0（1台目）
function padVibrate(low, high, seconds, pad) end

-- ============================================================
-- Actor: 名前付きエンティティの薄いラッパー（高レベル API の中心）
-- ============================================================

---`actor()` のオプション
---@class ActorOpts
---@field speed? number moveTopDown の移動速度（既定 5）
---@field solid? string|string[] 当たり判定する相手のエンティティ名（既定 なし）
---@field half? number 自分の当たり判定半径（XZ・既定 0.5）

---名前付きエンティティの薄いラッパー
---@class Actor
---@field name string 対象エンティティ名
---@field speed number 移動速度
---@field half number 当たり判定半径
---@field solids string[] 当たり判定相手
---@field x number 現在 X（moveTopDown が管理）
---@field y number 現在 Y
---@field z number 現在 Z
Actor = {}

---シーン内のエンティティを「名前」で掴む
---```lua
---player = actor("Player", { speed = 9, solid = { "Wall1", "Wall2" } })
---```
---@param name string エンティティ名
---@param opts? ActorOpts
---@return Actor
function actor(name, opts) end

---実体の Entity を返す（無効なら nil）
---@return Entity|nil
function Actor:entity() end

---エンティティが存在するか
---@return boolean
function Actor:valid() end

---現在位置（無効時は Vec3(0,0,0)）
---@return Vec3
function Actor:pos() end

---位置を直接セット
---@param x number
---@param y number
---@param z number
function Actor:setPos(x, y, z) end

---見下ろし移動（XZ 平面）。solid の箱に当たると軸ごと停止＝壁沿いスライド。
---**毎フレーム OnUpdate 内で呼ぶ**
---@param dt number 経過秒
---@param scheme? "WASD"|"Arrows" 入力（既定 "WASD"）
function Actor:moveTopDown(dt, scheme) end

---相手に届いたか（XZ 距離 < radius）
---```lua
---if player:reached(goal, 1.4) then goToScene("scenes/clear.json") end
---```
---@param other Actor
---@param radius? number 既定 1.0
---@return boolean
function Actor:reached(other, radius) end

-- ============================================================
-- カメラ追従ヘルパー（CameraComponent 持ちエンティティを動かす）
-- ============================================================

---`cameraFollow` のオプション
---@class CameraFollowOpts
---@field name? string 追従させるカメラ名（既定 "GameCamera"）
---@field height? number 高さ（既定 13）
---@field back? number 後ろ距離（既定 8）
---@field pitch? number 見下ろし角・度（既定 55）

---見下ろしカメラ追従。**毎フレーム OnUpdate 内で呼ぶ**
---```lua
---cameraFollow(player, { height = 13, back = 8, pitch = 55 })
---```
---@param target Actor|{x:number, y:number, z:number}
---@param opts? CameraFollowOpts
function cameraFollow(target, opts) end

---`cameraTPS` のオプション
---@class CameraTpsOpts
---@field name? string カメラ名（既定 "MainCamera"）
---@field dist? number 距離（既定 10）
---@field height? number 高さ（既定 6）
---@field pitch? number 見下ろし角・度（既定 26）
---@field yaw? number カメラを置きたい方位・度（プレイヤーの向きを毎フレーム渡すと背後に回り込む）
---@field follow? number yaw 追従の補間率 0..1（小さいほどゆっくり＝トレイル感。既定 1=即時）

---三人称トレイルカメラ（キーボード TPS 向け・マウス不要）。
---カメラ方位の状態は target._camYaw に保持される（target はテーブルであること）
---@param target Actor|{x:number, y:number, z:number}
---@param opts? CameraTpsOpts
function cameraTPS(target, opts) end

---`cameraLockOn` のオプション
---@class CameraLockOnOpts
---@field name? string カメラ名（既定 "MainCamera"）
---@field dist? number 距離（既定 9）
---@field height? number 高さ（既定 5）
---@field pitch? number 見下ろし角・度（既定 18）
---@field smooth? number 角度補間率 0..1（省略=即時。近接ジッタ抑制に 0.2〜0.5）
---@field maxStep? number 度/フレーム上限（既定 9）

---ロックオン三人称カメラ（ボス戦/デュエル向け）。
---カメラを「プレイヤー → ターゲット」軸に固定し背後からターゲットを捉える。
---WASD をこの戻り値 yaw 基準にすれば向きが変わっても操作が狂わない
---@param playerPos Vec3|{x:number, y:number, z:number}
---@param targetPos Vec3|{x:number, y:number, z:number}
---@param opts? CameraLockOnOpts
---@param state? table smooth 使用時に yaw 状態を持つテーブル（state._lockYaw に保持）
---@return number yaw カメラ方位（度）
function cameraLockOn(playerPos, targetPos, opts, state) end

-- ============================================================
-- シーン遷移の別名 / 汎用ユーティリティ
-- ============================================================

---フェード付きでシーン遷移（fadeToScene の分かりやすい別名）
---@param path string assets/ からの相対パス（例: "scenes/clear.json"）
---@param dur? number フェード秒（既定 0.6）
function goToScene(path, dur) end

---SceneFlow の「次のシーン」へ（クリア演出向けの別名）
---@param dur? number （現状未使用）
function win(dur) end

---値を [lo, hi] に収める
---@param v number
---@param lo number
---@param hi number
---@return number
function clamp(v, lo, hi) end

---線形補間
---@param a number
---@param b number
---@param t number 0..1
---@return number
function lerp(a, b, t) end

---角度の最短差（度）。-180..180 を返す。カメラ/向きの補間に
---@param from number
---@param to number
---@return number
function angleDelta(from, to) end

-- ============================================================
-- FX: ド派手パーティクルプリセット（fx:burst / fx:ring を包む）
-- 色は 0..1、intensity>1 で HDR 白熱 → ブルームで光る
-- ============================================================

---@class FXPresets
FX = {}

---爆発（撃破など）: 白熱フラッシュ + 火球 + 火花 + 衝撃波リング + 煙
---@param x number
---@param y number
---@param z number
---@param scale? number 規模（既定 1.0）
---@param r? number 炎の色 R（既定 1.0）
---@param g? number 炎の色 G（既定 0.45）
---@param b? number 炎の色 B（既定 0.12）
function FX.explosion(x, y, z, scale, r, g, b) end

---衝撃波リング（ノヴァ等）: 拡大リング + 放射状の光筋
---@param x number
---@param y number
---@param z number
---@param count? integer 光筋の数（既定 24）
---@param speed? number 拡がる速さ（既定 16）
---@param r? number 既定 0.6
---@param g? number 既定 1.0
---@param b? number 既定 1.0
function FX.shockwave(x, y, z, count, speed, r, g, b) end

---着弾火花（小さく速い・光の筋）
---@param x number
---@param y number
---@param z number
---@param count? integer 既定 6
---@param r? number 既定 0.6
---@param g? number 既定 0.95
---@param b? number 既定 1.0
function FX.spark(x, y, z, count, r, g, b) end

---立ち上る軌跡/オーラ点（**1粒ずつ毎フレーム呼ぶ用**）
---@param x number
---@param y number
---@param z number
---@param r? number 既定 1
---@param g? number 既定 0.9
---@param b? number 既定 0.4
function FX.trail(x, y, z, r, g, b) end

---レベルアップ超新星: 白熱フラッシュ + 金リング + 火球 + 金火花 + 画面パルス
---@param x number
---@param y number
---@param z number
---@param scale? number 規模（既定 1.0）
function FX.supernova(x, y, z, scale) end

---ヒット時の画面パルス（クロマ + 放射ブラー）
---@param amount? number 強さ（既定 0.5）
function FX.hit(amount) end

---連続ビーム（レーザー/エネルギー線）。**毎フレーム呼ぶ用**（点線にならない一本線）
---@param x0 number
---@param y0 number
---@param z0 number
---@param x1 number
---@param y1 number
---@param z1 number
---@param r? number 既定 0.4
---@param g? number 既定 0.9
---@param b? number 既定 1.0
---@param width? number 太さ（既定 0.4）
---@param kind? "energy"|"electric"|"lightning"|"fire" ビーム種別（既定 "energy"）
---@param intensity? number HDR 強度（既定 7）
function FX.beam(x0, y0, z0, x1, y1, z1, r, g, b, width, kind, intensity) end

---稲妻ビーム（始点→終点をギザギザの放電で繋ぐ）
---@param x0 number
---@param y0 number
---@param z0 number
---@param x1 number
---@param y1 number
---@param z1 number
---@param r? number 既定 0.6
---@param g? number 既定 0.8
---@param b? number 既定 1.0
---@param width? number 太さ（既定 0.6）
function FX.lightning(x0, y0, z0, x1, y1, z1, r, g, b, width) end

---動的火柱（噴き上がり→うねり→崩れをシェーダがアニメ。火の粉/閃光/地面リング/煙つき）
---@param x number
---@param y number
---@param z number
---@param height? number 高さ（既定 6.0）
---@param radius? number 半径（既定 1.2）
---@param r? number 既定 1.0
---@param g? number 既定 0.5
---@param b? number 既定 0.15
function FX.pillar(x, y, z, height, radius, r, g, b) end

-- ============================================================
-- vfx: 統一 VFX 窓口（コード自前 と Effekseer を両立）
-- ============================================================

---@class Vfx
vfx = {}

---名前で VFX を再生する統一窓口。
---Effekseer 実体（.efkefc）が登録されていればそちら、無ければコードプリセット。
---既定プリセット: "explosion" / "supernova" / "spark" / "hit"
---@param name string
---@param x number
---@param y number
---@param z number
---@param scale? number 規模（既定 1.0）
function vfx.play(name, x, y, z, scale) end

---コードプリセットを登録（vfx.play で名前から引けるように）
---@param name string
---@param fn fun(x: number, y: number, z: number, scale: number)
function vfx.register(name, fn) end

-- ============================================================
-- uifx: ゲーム内UIの定番演出ワンライナー集
-- ============================================================

---@class Uifx
uifx = {}

---ボタンを押した感（一瞬膨らんで戻る）。クリックハンドラの先頭に1行入れるだけ。
---```lua
---events:on("startClicked", function(e) uifx.punch(e.source) end)
---```
---@param e Entity|integer 対象（ボタンイベントの e.source そのままでよい）
---@param s? number 膨らみ倍率（既定 1.15）
---@param dur? number 全体秒（既定 0.22）
function uifx.punch(e, s, dur) end

---色フラッシュ。引数なしで白く光る。1 超えの値で輝く（ダメージ赤は uifx.flash(e, 3, 0.3, 0.3)）。
---@param e Entity|integer
---@param r? number 既定 2.5
---@param g? number 既定 2.5
---@param b? number 既定 2.5
---@param dur? number 全体秒（既定 0.3）
function uifx.flash(e, r, g, b, dur) end

---振動（ダメージ/エラー通知）。duration かけて減衰する。
---@param e Entity|integer
---@param amp? number 振幅px（既定 10）
---@param dur? number 秒（既定 0.4）
function uifx.shake(e, amp, dur) end

---赤フラッシュ + 振動（被ダメの定番セット）。
---@param e Entity|integer
---@param amp? number 振動振幅px（既定 8）
function uifx.hit(e, amp) end

---ぽよんと登場（0 からバウンドで等倍へ）。
---@param e Entity|integer
---@param dur? number 秒（既定 0.5）
function uifx.bounceIn(e, dur) end

---ぺしゃんこ→開く（フリップ風。結果表示やカード公開に）。
---@param e Entity|integer
---@param dur? number 秒（既定 0.4）
function uifx.flipIn(e, dur) end

---縮んで消える（ポップアップを閉じる）。
---@param e Entity|integer
---@param dur? number 秒（既定 0.25）
function uifx.popOut(e, dur) end

---フェードイン。
---@param e Entity|integer
---@param dur? number 秒（既定 0.3）
function uifx.fadeIn(e, dur) end

---フェードアウト（クリックは残る。消し切るなら scene:hideUi）。
---@param e Entity|integer
---@param dur? number 秒（既定 0.3）
function uifx.fadeOut(e, dur) end

---ステージャー（リスト項目の順次入場）。間隔の相場は 0.05〜0.10 秒。
---fn には uifx.slideInLeft 等の (e, delay, ...) を取る関数を渡す。
---```lua
---uifx.stagger({item1, item2, item3}, 0.07, uifx.slideInLeft)
---uifx.stagger(items, 0.06, function(e, d) scene:tweenUi(e, {alpha=1, duration=0.3, delay=d}) end)
---```
---@param list (Entity|integer)[]
---@param step? number 要素間の遅延秒（既定 0.07）
---@param fn fun(e: Entity|integer, delay: number, ...)
function uifx.stagger(list, step, fn, ...) end

---左から鋭くスライド入場（delay 対応 = stagger と組む）。
---@param e Entity|integer
---@param delay? number 開始遅延秒（既定 0）
---@param dist? number 距離px（既定 80）
---@param dur? number 秒（既定 0.35）
function uifx.slideInLeft(e, delay, dist, dur) end

---右から鋭くスライド入場。
---@param e Entity|integer
---@param delay? number
---@param dist? number
---@param dur? number
function uifx.slideInRight(e, delay, dist, dur) end

---下からふわっと上がって入場。
---@param e Entity|integer
---@param delay? number
---@param dist? number 既定 60
---@param dur? number
function uifx.slideInUp(e, delay, dist, dur) end

---ぽんと出る（stagger 対応版 bounceIn。delay 付き）。
---@param e Entity|integer
---@param delay? number
---@param dur? number 既定 0.35
function uifx.popIn(e, delay, dur) end

---数字ロール（スコア/所持金のカウントアップ。UIText 対象）。
---```lua
---uifx.countTo(scoreText, 12800, 0.8, "%06d")
---```
---@param e Entity|integer
---@param to number 目標値
---@param dur? number 秒（既定 0.6）
---@param fmt? string printf 書式（既定 "%d"。"%05d"=ゼロ埋め, "%.1f"=小数）
function uifx.countTo(e, to, dur, fmt) end

---ゲージをなめらかに増減（UIImage.fillAmount を絶対値 0..1 へ）。
---@param e Entity|integer
---@param v number 目標 0..1
---@param dur? number 秒（既定 0.35）
---@param easing? "linear"|"in"|"out"|"inOut"|"back"|"bounce"|"elastic"|"expo"|"inBack"|"inOutBack"|"quint"|"sine" 既定 "out"
function uifx.fillTo(e, v, dur, easing) end

---ゴーストバー付きダメージ表現（本体バー即落ち + 背後バーが遅れて追従）。
---front と ghost は同じ位置に重ねた 2 枚のゲージ（ghost が奥・白/黄色）。
---```lua
---uifx.damageBar(hpFill, hpGhost, 0.42)
---```
---@param front Entity|integer 本体バー（即座に v へ）
---@param ghost Entity|integer ゴーストバー（遅れて v へ）
---@param v number 目標 0..1
---@param ghostDelay? number ゴーストの遅延秒（既定 0.35）
function uifx.damageBar(front, ghost, v, ghostDelay) end

---注目のゆらぎ（通知バッジ等を左右にクイックに振って戻す）。
---@param e Entity|integer
---@param deg? number 振れ角（既定 8）
---@param dur? number 秒（既定 0.4）
function uifx.wiggle(e, deg, dur) end

---ハートビート（ドクドクと 2 連パルス。クールダウン完了/低 HP 警告のワンショット）。
---@param e Entity|integer
---@param s? number 拡大率（既定 1.12）
---@param dur? number 秒（既定 0.5）
function uifx.heartbeat(e, s, dur) end

-- ============================================================
-- time 拡張(純Lua部分): タイマー / 共有ビデオ時計 / 個別時計
-- (time.now/dt/setScale 等の C++ コアは dx12e.lua 側)
-- ============================================================

---@class TimerOpts
---@field global? boolean true で所有者なしにする（コンポーネントが消えても Play 停止まで動き続ける）。既定 false

---sec 秒後に fn を1回呼ぶ。スケール済み時間で進む(setScale(0) 中は止まる)。Play 開始でクリア。
---コンポーネントの中で呼ぶとそのコンポーネントのものになり、エンティティの削除・リロード・Play 停止で解除される
---（無効にしている間は進まない）。game.lua から呼んだものは所有者なし。
---@param sec number
---@param fn fun()
---@param opts? TimerOpts `{ global = true }` で所有者なし
---@return integer id time.cancel 用
function time.after(sec, fn, opts) end

---sec 秒ごとに fn を繰り返し呼ぶ。所有者の扱いは time.after と同じ。
---@param sec number
---@param fn fun()
---@param opts? TimerOpts `{ global = true }` で所有者なし
---@return integer id time.cancel 用
function time.every(sec, fn, opts) end

---after/every のタイマーを解除する。
---@param id integer
function time.cancel(id) end

---@class TimeVideo
time.video = {}

---ステージ全体に1本流れる「動画時間」を開始する(決定論タイムライン用)。
---@param duration number 制限時間(秒)
---@param opts? { skipCost?: number } skip 時の残り時間消費倍率(0=コスト無し)
function time.video.start(duration, opts) end

---ビデオ時計を停止する
function time.video.stop() end

---@return boolean
function time.video.active() end

---@return number 現在のビデオ時刻(秒)
function time.video.now() end

---@return number
function time.video.duration() end

---@return number 残り時間(秒)
function time.video.remaining() end

---@return boolean 制限時間切れか
function time.video.finished() end

---対象のオフセットを直接設定する(e は self / 名前 / 数値id)
function time.video.setOffset(e, off) end

---@return number
function time.video.getOffset(e) end

---対象のローカル時間だけを ±amount 秒動かす(先送り/巻き戻し)。skipCost 分の残り時間も消費。
---@param amount number
function time.video.skip(e, amount) end

---@return number 対象のローカル時刻 = ビデオ時刻 + オフセット
function time.video.localTime(e) end

---エンティティ単位の独立クロックの現在時刻(初アクセスで 0 から開始)
---@return number
function time.localTime(e) end

---個別時計を ±amount 秒スキップする
---@param amount number
---@return number スキップ後の時刻
function time.skipEntity(e, amount) end

---個別時計の進む速さ(0=停止、負=逆再生)
---@param s number
function time.scaleEntity(e, s) end

---@return number
function time.getEntityScale(e) end

---個別時計を破棄する(次アクセスで 0 から)
function time.resetEntity(e) end

-- ============================================================
-- charge: 押しっぱなしチャージ計測(弓を引く等)
-- ============================================================

charge = {}

---@class Charge
---@field v number 現在のチャージ量
local Charge = {}

---チャージ計測を作る。OnUpdate で :update() を呼び続ける。
---```lua
---local c = charge.new("E", { max = 2.0, rate = 1.0 })
---function OnUpdate(self, dt)
---  c:update()
---  local r = c:released()
---  if r then fireArrow(r) end
---end
---```
---@param key string keyDown のキー名("E" 等)
---@param opts? { max?: number, rate?: number, realtime?: boolean } realtime=true でポーズ中も実時間で溜まる
---@return Charge
function charge.new(key, opts) end

---毎フレーム呼ぶ(押下中に溜め、離した瞬間を検出する)
function Charge:update() end

---@return boolean 押しっぱなしでチャージ中か
function Charge:charging() end

---@return number 0..1 のチャージ割合(ゲージ表示用)
function Charge:ratio() end

---離した瞬間だけチャージ量(秒)を返す。それ以外は nil。
---@return number|nil
function Charge:released() end

-- ============================================================
-- task / wait: コルーチンで「待てる」処理を書く（time.after のネスト地獄の代わり）
-- ★wait / waitFrames / waitUntil は task.spawn の中（＝コルーチン内）からだけ呼べる。
--   Play 開始でリセットされる。
-- ============================================================

---@class TaskApi
task = {}

---fn をコルーチンとして開始する。★最初の wait までは「その場で」走る（Unity の StartCoroutine と同じ）
---```lua
---task.spawn(function()
---  door:open(); wait(1.5)
---  waitUntil(function() return player.inRoom end)
---end)
---```
---@param fn fun(...)
---@param ... any fn へ渡す引数
---@return integer id cancel 用
function task.spawn(fn, ...) end

---task.spawn と同じだが所有者なし。コンポーネントが消えても Play 停止まで走り続ける
---（コンポーネント内の task.spawn は、そのコンポーネントの削除・リロード・Play 停止で止まり、無効の間は進まない。
---game.lua から spawn したものも所有者なし）。
---@param fn fun(...)
---@param ... any fn へ渡す引数
---@return integer id cancel 用
function task.spawnGlobal(fn, ...) end

---@param id integer
function task.cancel(id) end

---@param id integer
---@return boolean
function task.alive(id) end

---動いているタスクの数
---@return integer
function task.count() end

---全タスクを止める
function task.cancelAll() end

---sec 秒待つ（スケール済み dt。time.setScale(0) で止まる）。task.spawn の中でだけ
---@param sec? number 省略 = 0（次の更新まで）
function wait(sec) end

---n フレーム待つ。task.spawn の中でだけ
---@param n? integer 既定 1
function waitFrames(n) end

---pred() が真を返すまで毎フレーム待つ。task.spawn の中でだけ（pred のエラーは「まだ」扱い）
---@param pred fun(): any
function waitUntil(pred) end

-- ============================================================
-- Tween / Ease / Anim: 汎用プロパティ補間（Godot の tween_property 相当）
-- 時間はスケール済み dt で進む（time.setScale(0) で止まる）。Play 開始で全部クリア。
-- ============================================================

---Tween の ease 名。未知の名前は警告ログのうえ outQuad になる
---（scene:tweenUi の easing とは別の語彙。共通なのは "linear" だけ）
---@alias EaseName
---| "linear"
---| "inQuad"
---| "outQuad"
---| "inOutQuad"
---| "inCubic"
---| "outCubic"
---| "inOutSine"
---| "outBack"
---| "outBounce"

---Tween のオプション
---@class TweenOpts
---@field ease? EaseName 既定 "outQuad"
---@field delay? number 開始を遅らせる秒
---@field loop? boolean|integer true = 無限、数値 = 総再生回数
---@field pingpong? boolean 終点まで行ったら逆再生で戻る（loop と併用で往復し続ける）
---@field onComplete? fun() 完了時に 1 回

---イージング関数の表（t: 0..1 → 0..1）。`Ease.outQuad(0.5)` のように直接呼んでもよい
---@class EaseTable
---@field linear fun(t: number): number
---@field inQuad fun(t: number): number
---@field outQuad fun(t: number): number
---@field inOutQuad fun(t: number): number
---@field inCubic fun(t: number): number
---@field outCubic fun(t: number): number
---@field inOutSine fun(t: number): number
---@field outBack fun(t: number): number
---@field outBounce fun(t: number): number
Ease = {}

---Tween の管理表（走っている補間の一覧は内部用）
---@class AnimApi
Anim = {}

---走っている Tween を全部止める
function Anim.clear() end

---target[prop] を to まで duration 秒かけて動かす。数値と 3 要素（色 / ベクトル）の両方を補間する。
---target は Lua テーブルでも usertype（Light / Transform / Post）でも可。
---★self.transform を直接 tween するときは、対象エンティティが補間中に消えないこと（生ポインタを掴むため）
---```lua
---Tween(light, "intensity", 0, 1.5, { ease = "inOutSine" })
---Tween(light, "color", { 1, 0.2, 0.2 }, 0.5)
---```
---@param target table|userdata
---@param prop string
---@param to number|Vec3|number[]|{x:number,y:number,z:number} 3 要素は Vec3 / {r,g,b} / {x=,y=,z=}。現在値が数値なら数値
---@param duration? number 秒（既定 0.3）
---@param opts? TweenOpts
---@return integer|nil id target か prop が nil なら nil
function Tween(target, prop, to, duration, opts) end

---個別に止める
---@param id integer|nil
function stopTween(id) end

-- ============================================================
-- Flicker: Quake 由来の lightstyle 文字列で明滅させる
-- 1 文字 = 1/10 秒（hz で変更可）。'a'=消灯 / 'm'=等倍 / 'z'≒2.08 倍。
-- ============================================================

---Flicker の style に名前で渡せるプリセット（値が lightstyle 文字列）
---@class LightStyles
---@field normal string
---@field candle string
---@field fluorescent string
---@field broken string
---@field pulse string
---@field storm string
---@field strobe string
---@field slowStrobe string
---@field gentle string
LIGHT_STYLES = {}

---ライトを明滅させる。1 ライトにつき 1 つ（掛け直しは上書き、基準の明るさは保持）
---```lua
---Flicker(findLight("Candle"), "candle")
---```
---@param light Light
---@param style? string LIGHT_STYLES のプリセット名か生の lightstyle 文字列（既定 "candle"）
---@param hz? number 1 秒あたりの文字数（既定 10）
---@return Light|nil light 無効なライトなら nil
function Flicker(light, style, hz) end

---明滅を止めて元の明るさへ戻す
---@param light Light|nil
function stopFlicker(light) end

-- ============================================================
-- Lighting: 時間帯と定番のライティング演出
-- 太陽（最初の DirectionalLight）と post を叩くだけ。作風はノブ（テーブルの値）を書き換えて変える。
-- ============================================================

---@class LightingApi
---@field dayColor number[] {r,g,b}（昼の太陽色）
---@field duskColor number[] {r,g,b}（日の出・日の入りの色）
---@field nightColor number[] {r,g,b}（夜の月明かり色）
---@field dayIntensity number 昼の太陽の強さ（既定 3.0）
---@field nightIntensity number 夜の強さ（既定 0.35）
---@field dayAmbient number 昼の環境光（既定 0.30）
---@field nightAmbient number 夜の環境光（既定 0.05）
---@field duskAmbient number 地平線での環境光（既定 0.12。昼夜の切替で絵が飛ばないよう揃えてある）
Lighting = {}

---時刻から太陽の状態を計算するだけ（反映はしない。カーブを自前で使いたいとき）
---@param hour? number 0..24（既定 12）
---@return number dx 向き
---@return number dy
---@return number dz
---@return number r 色
---@return number g
---@return number b
---@return number intensity
---@return number ambient
function Lighting.sample(hour) end

---scene:sun() の別名
---@return Light|nil
function Lighting.sun() end

---現在の時刻（setTimeOfDay を呼ぶまでは 12）
---@return number
function Lighting.timeOfDay() end

---時刻（0..24）を即反映する（太陽の向き / 色 / 強度 / 環境光）。太陽が無いシーンでは時刻だけ覚える
---@param hour? number
---@return Light|nil sun
function Lighting.setTimeOfDay(hour) end

---時刻を補間する（中身は Tween）
---@param hour number
---@param duration? number 秒（既定 3.0）
---@param opts? {ease?: EaseName, delay?: number, onComplete?: fun(), forward?: boolean} forward=true で必ず前進（既定は最短方向）
---@return integer|nil id
function Lighting.tweenTimeOfDay(hour, duration, opts) end

---雷の閃光（太陽を一瞬だけ白く強くして戻す。既定は 2 連フラッシュ）
---@param opts? {power?: number, color?: number[], times?: integer, gap?: number, dur?: number} power 既定 6 / color 既定 {0.85,0.9,1} / times 既定 2 / gap 既定 0.09 / dur 既定 0.06
function Lighting.lightningFlash(opts) end

---露出を落として暗転する（全ライトを触らないので確実で安い）
---@param sec? number 既定 1.0
---@param onDone? fun()
---@return integer|nil id
function Lighting.fadeToBlack(sec, onDone) end

---暗転から復帰する（露出 0 → 1）
---@param sec? number 既定 1.0
---@param onDone? fun()
---@return integer|nil id
function Lighting.fadeFromBlack(sec, onDone) end

---ライトを min..max で往復させる（呼吸 / 鼓動 / 魔法陣）
---@param light Light
---@param hz? number 往復の回数/秒（既定 1）
---@param min? number 既定 0.4
---@param max? number 既定 現在の強さ（0 以下なら 2.0）
---@return integer|nil id
function Lighting.pulse(light, hz, min, max) end

---色をなめらかに変える
---@param light Light
---@param r number
---@param g number
---@param b number
---@param dur? number 既定 0.5
---@param opts? {ease?: EaseName, onComplete?: fun()}
---@return integer|nil id
function Lighting.tweenColor(light, r, g, b, dur, opts) end

---明るさをなめらかに変える
---@param light Light
---@param v number
---@param dur? number 既定 0.5
---@param opts? {ease?: EaseName, onComplete?: fun()}
---@return integer|nil id
function Lighting.tweenIntensity(light, v, dur, opts) end

---名前 / Entity / self からライトを引く近道
---@param x string|Entity|ScriptSelf
---@return Light|nil light 無ければ nil
function findLight(x) end

-- ============================================================
-- Post / Ssao: post / ssao の糖衣（`Post.bloom = 0.8` のように書ける。Tween の対象にもできる）
-- 項目名は post.names() / ssao.names() で一覧できる
-- ============================================================

---読むと post.get(k)、書くと post.set(k, v)
---@class PostProxy
---@field [string] any
Post = {}

---読むと ssao.get(k)、書くと ssao.set(k, v)
---@class SsaoProxy
---@field [string] any
Ssao = {}
