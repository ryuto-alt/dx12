# Uno Engine — API リファレンス（完全版）

DX12 ゲームエンジン（C++20 / ECS=entt / Lua=sol2 / 物理=Jolt）の **公開 API 全一覧**。
ソース（`src/scripting/ScriptEngine.cpp` / `src/ecs/Components.h` / `src/main.cpp` / `docs/MCP.md`）から実体を抽出して構成している。

ゲームの中身は「データ（シーン JSON + `.lua`）」と「スクリプト API（Lua）」で作る。同じものを人間はエディタで、Claude はテキストで書ける。

- 関連: [`SCRIPTING.md`](SCRIPTING.md)（チュートリアル） / [`AUTHORING.md`](AUTHORING.md)（データ駆動） / [`SCRIPT_COMPONENTS.md`](SCRIPT_COMPONENTS.md)（プロパティ付きコンポーネント） / [`MCP.md`](MCP.md)（AI ブリッジ）

---

## 目次
1. [スクリプトのライフサイクル](#1-スクリプトのライフサイクル)
2. [グローバルオブジェクト一覧](#2-グローバルオブジェクト一覧)
3. [Lua usertype（型）リファレンス](#3-lua-usertype型リファレンス)
4. [グローバル関数・定数](#4-グローバル関数定数)
5. [高レベル prelude ヘルパー](#5-高レベル-prelude-ヘルパー)
6. [VFX / パーティクル API](#6-vfx--パーティクル-api)
7. [ECS コンポーネント全一覧](#7-ecs-コンポーネント全一覧)
8. [データ駆動オーサリング（Trigger / ParticleEmitter / プロパティ）](#8-データ駆動オーサリング)
9. [コマンドラインフラグ](#9-コマンドラインフラグ)
10. [MCP（AI ブリッジ）ツール一覧](#10-mcpai-ブリッジツール一覧)
11. [C++ 主要モジュール API（埋め込み / エンジン拡張向け）](#11-c-主要モジュール-api)

---

## 1. スクリプトのライフサイクル

### アタッチスクリプト（エンティティに貼る `.lua`）
エンティティの `LuaScript` コンポーネントに添付した `.lua` は、Play 開始時にインスタンス化される。

```lua
-- 公開プロパティ（Inspector で編集・シーンに保存・Play 時に self へ注入）
properties = {
  { name="speed", type="float", default=5.0, min=0, max=20, label="移動速度" },
  { name="target", type="entity", default="" },
}

function OnStart(self)            -- Play 開始時に 1 回
  -- self.entity   : エンティティ ID (u32)
  -- self.name     : 名前
  -- self.transform: Transform（position/rotation/scale を読み書き可）
  -- self.enabled  : 有効フラグ
  -- self.speed    : ↑ properties で宣言した値が注入される
end

function OnUpdate(self, dt)       -- 毎フレーム（dt=秒）
end

-- 以下は任意。定義したスクリプトにだけコストがかかる（読み込み時に持っているかを 1 回調べる）
function OnFixedUpdate(self, dt) end   -- 物理の固定ステップごと（Jolt を進める直前。1 フレームに 0〜8 回）。dt は固定
function OnLateUpdate(self, dt) end    -- 全エンティティの OnUpdate の後（カメラ追従など）
function OnContactEnter(self, other, contact) end  -- 物理の非トリガー同士の接触の開始
function OnContactStay(self, other, contact) end   -- 触れている間、毎フレーム
function OnContactExit(self, other, contact) end   -- 離れたとき
```

接触コールバックの `other` は相手の `Entity`、`contact` は `{point=Vec3, normal=Vec3, impulse=number}`。
`normal` は**相手から自分へ向く**（床に着地した箱の `normal` は上向き）。`impulse` は Enter だけで、接触時の相対速度の法線成分 × 換算質量の概算（ソルバー後の実インパルスではない。着地の強さの目安に使う）。
Trigger（センサー）は対象外（従来どおり `events:on("engine.contact.enter", fn)`。このイベントにも `nx/ny/nz/impulse` が付く）。
Jolt のスレッドで積んだ接触をキューにため、次フレームの `UpdateAttachedScripts` の頭（各 `OnUpdate` の前）でまとめて配る。

`self` に常に入るキー: `entity` / `name` / `transform` / `enabled` ＋ `properties` 宣言値。
スクリプト本体は `lua.globals()` をフォールバック環境とするため、**全グローバル（`scene` / `camera` / `input` / `audio` / `physics` / `events` / `ui` / `fx` / 各ヘルパー）にアクセスできる**。

### グローバルスクリプト（`game.lua`）
プロジェクト全体の `game.lua` はトップレベルの `OnStart()` / `OnUpdate(dt)`（`self` 無し）を使う。コンポーネント方式では任意。

`game.lua` でも `OnFixedUpdate(dt)` / `OnLateUpdate(dt)` が使える（`self` 無し）。`OnContact*` はコンポーネント専用。

> `OnStart()` が呼ばれるのは**ゲームプレイが始まる瞬間**だけ:
> Play 開始 / ランタイムのシーン切替（`loadScene`）/ 配布ゲームの起動。
> プロジェクトを開いただけのエディタでは呼ばれない（`OnUpdate` は従来どおりエディタでも回る）。

### プロパティ型（`type=`）
`float` / `int` / `bool` / `string` / `vec3` / `color` / `entity`（他エンティティ名で参照、Play 時に `Entity` 解決）

---

## 2. グローバルオブジェクト一覧

| 名前 | 型 | 説明 |
|------|----|------|
| `scene` | Scene | エンティティの生成・検索・クエリ |
| `input` | Input | キーボード / マウス入力 |
| `camera` | Camera | アクティブカメラの操作 |
| `audio` | AudioSystem | BGM / SE / 3D 空間オーディオ |
| `physics` | PhysicsSystem | 剛体・コライダー・レイキャスト・キャラ移動 |
| `events` | table | 疎結合イベントバス（C++ EventBus の薄バインド） |
| `time` | table | 経過時間・タイムスケール（ポーズ/スローモ）・タイマー |
| `Sequence` | table | シーケンサー(`.dxseq`)の再生（カメラワーク・カット・イベントを時間軸で。`Sequence.play/stop/pause/resume/seek/isPlaying/duration/time`）。既定は実時間 |
| `ui` | table | 即時モード ゲーム内 UI |
| `fx` | table | 即時パーティクル放出（burst/ring/beam/pulse） |
| `vfx` | table | 統一 VFX 窓口（コード or Effekseer） |
| `shader` | table | カスタムシェーダーの自由枠を読み書き（`shader.get/set`。貼っただけでは全部 0） |
| `post` / `ssao` | table | ポストプロセス / SSAO を**文字列キー**で読み書き（`post.get/set/setMany/names`） |
| `Post` / `Ssao` | table | 上の糖衣（`Post.bloom = 0.8`。`Tween` の対象にできる） |
| `Lighting` | table | 時間帯（Time of Day）とライティング演出プリセット |
| `Tween` / `Flicker` | function | 汎用プロパティ補間 / lightstyle 明滅（演出レイヤの中核） |
| `Anim` / `Ease` / `LIGHT_STYLES` | table | Tween の実行リスト / イージング関数表 / lightstyle プリセット |
| `display` | table | 映像設定（VSync / FPS 上限 / 窓モード / 解像度）。設定画面はこれで作る |
| `net` | table | マルチプレイ（host/join/RPC/スポーン）。詳細は §7 |
| `nav` | table | ナビメッシュ経路探索（`findPath` / `sample` / `raycast` / `moveAlong` / `ready`、polyRef・4 状態のレイ・通路 `corridor`・群衆 `agent*`）|
| `ai` | table | ゲーム AI（`ai.brain(self)` で Brain のハンドル、`ai.emitSound` / `ai.soundOnEvent` / `ai.brains` / `ai.curve`）|
| `hw` | table | 物理ハードウェア（Arduino / ESP32）。`hw.device(name)` でハンドル（`connected` / `get` / `raw` / `down` / `pressed` / `released` / `set`）、`hw.list()` で一覧。`actions` へのチャンネル割当は hardware.json |
| ~~`ASSETS`~~ | - | 廃止（絶対パスを Lua へ見せないため）。ファイルは `fs.read("assets 相対パス")` で読む |
| `SCREEN_W` / `SCREEN_H` | int | 画面解像度（`SetScreenSize` で更新） |

---

## 3. Lua usertype（型）リファレンス

### Vec3
`DirectX::XMFLOAT3` のラッパー。
```lua
local v = Vec3.new(x, y, z)   -- or Vec3.new()
v.x, v.y, v.z                 -- 読み書き
```

### Transform
```lua
t.position   -- Vec3
t.rotation   -- Vec3（Euler 度）
t.scale      -- Vec3
```

### Entity
| メソッド/プロパティ | 戻り値 | 説明 |
|---|---|---|
| `:isValid()` | bool | 有効なエンティティか |
| `:getScript(name?)` | table \| nil | そのエンティティの Lua コンポーネントの `self`。`name` は `"Health"` / `"Health.lua"` / `"components/Health.lua"`（省略で付いているもの）。`OnStart` 前・無し・エラー中は nil |
| `:send(name, ...)` | bool | 相手の `OnMessage(self, name, ...)` を、同じフレームの更新の最後に呼ぶ（キュー）。引数は number / string / bool / Entity / Vec3 / 浅いテーブル（コピー）。相手に Lua コンポーネントが無ければ false |
| `:setParent(parent\|nil, keepWorld?)` | bool | 親を付け替える（`keepWorld` 既定 true = ワールドの位置・向き・大きさを保つ）。循環・Transform 無しは false |
| `:getParent()` / `:children()` | Entity \| nil / Entity[] | 親 / 直接の子（ヒエラルキー順）。エディタの**フォルダは透明**: フォルダを飛ばした最初の祖先 / フォルダの中身も直接の子として返す（フォルダ自身は含まない。docs/AUTHORING.md §11.5） |
| `:destroy(delay?)` | — | `scene:remove(e)` と同じ後始末で破棄。`delay` 秒後も可（Play 停止で取り消し） |
| `.name` | string | 名前（読み取り専用プロパティ） |
| `.id` | int | 数値 ID（`events` の `source` / `other` と同じ値。`scene:entityById(id)` で Entity に戻せる） |
| `.transform` | Transform | Transform 参照（読み書き） |
| `:hasComponent(type)` | bool | コンポーネント有無。type: `"Transform"`,`"MeshRenderer"`,`"SkeletalAnimation"`,`"AnimatorController"`,`"FootIK"`,`"NodeAnimation"`,`"GridPlane"`,`"PointLight"`,`"DirectionalLight"`,`"SpotLight"`,`"Camera"`,`"AudioSource"`,`"Gimmick"`,`"ParticleEmitter"`,`"Trigger"`,`"CharacterController"`,`"UICanvas"`,`"UIRect"`,`"UIImage"`,`"UIText"`,`"UIButton"`,`"UISlider"`,`"UIToggle"`,`"UIScrollView"`,`"UILayout"`,`"UIAnimator"` |
| `:playAnim(clipIndex, blendDuration)` | — | スケルタルアニメをクリップ番号で再生（クロスフェード） |
| `:playAnimByName(name, blendDuration)` | — | クリップ名で再生 |
| `:setLooping(loop)` | — | ループ ON/OFF |
| `:setAnimSpeed(speed)` | — | 再生速度倍率（既定 1.0、2.0 で 2 倍速、0 で一時停止）。移動速度と足の同期に |
| `:getAnimCount()` | int | クリップ数 |
| `:getAnimName(index)` | string | クリップ名 |
| `:setAnimFloat(name, v)` | — | アニメ FSM の float パラメータ（例 `"speed"`）。詳細は `docs/ANIMATION.md` |
| `:setAnimBool(name, v)` | — | FSM の bool パラメータ |
| `:setAnimTrigger(name)` | — | FSM のトリガを立てる（1 回だけ。遷移が消費する） |
| `:getAnimFloat(name)` | number | FSM の float を読む（無ければ 0） |
| `:getAnimBool(name)` | bool | FSM の bool を読む（無ければ false） |
| `:getAnimStateName(layer?)` | string | 現在のステート名（`layer` 省略で 0。無ければ `""`） |
| `:getAnimNormalizedTime(layer?)` | number | 現ステートの正規化時間 0..1（攻撃の当たり判定窓などに） |
| `:playAnimState(name, blend?)` | — | ステートへ強制遷移（デバッグ / カットシーン用） |
| `:setAnimLayerWeight(layer, w)` | — | レイヤー重み 0..1（上半身レイヤーのフェードイン等） |
| `:getAnimLayerWeight(layer)` | number | レイヤー重みを読む |
| `:setFootIKWeight(w)` | — | フット IK の効き 0..1（`FootIK` コンポーネントが要る） |
| `:getFootIKWeight()` | number | フット IK の効きを読む |
| `:isFootGrounded(rightFoot?)` | bool | フット IK のレイが地面に当たっているか（省略で左足） |
| `:playUiAnim(clipPath?)` | — | UI アニメ(.uianim)を再生。`UIAnimPlayer` が無ければ自動で付く |
| `:stopUiAnim()` | — | UI アニメを止める |
| `:setUiAnimTime(t)` | — | UI アニメの再生位置を秒で直接指定（スクラブ/ポーズ用） |
| `:setUiAnimSpeed(speed)` | — | UI アニメの再生速度 |
| `:playSprite(seqName)` | — | スプライトシートのシーケンスを再生。`SpriteAnimator` が無ければ自動で付く |
| `:stopSprite()` | — | スプライトアニメを止める |
| `:setSpriteSheet(sheetPath)` | — | `.spranim` シートを割り当てる（assets 相対） |
| `:light()` | Light \| nil | ライトのプロキシ（持ってなければ nil） |
| `:addLight(kind?)` | Light | ライトを後付け。`kind`: `"point"`(既定) / `"directional"`(`"dir"`/`"sun"`) / `"spot"` |
| `:removeLight()` | — | 付いているライト成分を全部外す（消灯ではなく削除） |
| `:getFov()` | number | `Camera` コンポーネントの垂直 FOV（度）。持っていなければ 0 |
| `:setFov(deg)` | — | 垂直 FOV を設定（5〜150 度にクランプ）。**★ズーム（構え / スコープ）は毎フレーム絶対値で書くこと**。描画は毎フレーム `CameraComponent.fovDegrees` から射影行列を作り直すので、`camera`（レンダラ側）へ書いても次のフレームで黙って戻る |

#### カメラの出力先（レンダーターゲット）— `Camera` を持つエンティティ
別のカメラの絵を毎フレームオフスクリーンに描き、メッシュの材質に貼る（テレビ / モニター / 監視カメラ）。
材質側は `scene:setMaterialTexture(e, slot, "rt:<name>")`（下の Scene の表）かシーン JSON の `materialTextureOverrides`。
JSON は `"cameraRenderTarget": {"name","width","height","enabled","everyNFrames"}`。詳細は [`AUTHORING.md` §6.3](AUTHORING.md)。

| API | 戻り値 | 説明 |
|---|---|---|
| `:setRenderTarget(name, width?, height?, everyNFrames?)` | — | 出力先を名前付き RT にする（既定 512x384・毎フレーム。幅・高さは 8〜2048 に丸める）。`Camera` が無ければ警告して何もしない。同じ値なら何も作り直さない。同じ `name` のカメラが複数あれば先の 1 台だけが描く。**Play と配布ビルドだけ描く・同時に 8 本まで** |
| `:setRenderTargetEnabled(enabled)` | — | 描画の停止 / 再開。止めても RT は残り、最後の絵が貼られ続ける |
| `:setRenderTargetEvery(n)` | — | n フレームに 1 回だけ描く（1 = 毎フレーム。最大 3600） |
| `:clearRenderTarget()` | — | 出力先を外して RT を解放（`rt:<name>` を貼った材質は黒になる） |
| `:getRenderTarget()` | table \| nil | `{name, width, height, enabled, every, rendered, ready}`。`rendered` = これまでに描いた回数、`ready` = RT が確保できて材質から読める。出力先が無ければ nil |

### Light（`entity:light()` / `entity:addLight(kind)` / `scene:sun()`）
`PointLight` / `DirectionalLight` / `SpotLight` を **1 個の型**にまとめたプロキシ。
持っていない型のプロパティは「読むと既定値・書くと無視」なので、演出側で型分岐を書かなくていい。

| プロパティ | 型 | 説明 |
|---|---|---|
| `.type` | string | `"point"` / `"directional"` / `"spot"`（読み取り専用） |
| `.id` | int | エンティティ ID（読み取り専用。`Flicker` のキー） |
| `.intensity` | float | 明るさ |
| `.color` | Vec3 | 色（0..1）。**読みは値コピー**なので、掴んだ開始値が補間中に動かない |
| `.direction` | Vec3 | 向き（directional / spot のみ。書き込み時に正規化） |
| `.range` | float | 届く距離（point / spot のみ。directional は 0） |
| `.ambient` | float | シーン全体の環境光（directional のみ） |
| `.innerAngle` / `.outerAngle` | float | コーン角・度（spot のみ） |
| `.castShadows` | bool | 影を落とすか（point / spot のみ。同時上限あり） |
| `:isValid()` | bool | まだ有効なライトか |
| `:setColor(r,g,b)` / `:setDirection(x,y,z)` | — | `Vec3` を作らずに書く近道 |

```lua
local lamp = findLight("Lamp")                  -- 見つからなければ nil（scene:findEntity は
                                                -- 無効な Entity を返すのでチェーンすると例外）
lamp.intensity = 8
lamp.color = Vec3.new(1, 0.7, 0.3)
lamp.range = 12
```

### Scene（`scene`）
| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:spawn(name, modelPath, pos, rot, scale)` | Entity | モデルを生成（pos/rot/scale は Vec3）。`modelPath` は **assets 相対**（`"models/props/box.glb"`）。絶対パスもそのまま通る |
| `:spawnPlane(name, pos, size, grid)` | Entity | 平面を生成（grid=bool） |
| `:spawnBox(name, pos, rot, scale)` | Entity | ボックスを生成 |
| `:spawnSphere(name, pos, radius)` | Entity | 球を生成 |
| `:remove(entity)` | — | 削除 |
| `:getEntityCount()` | int | エンティティ総数 |
| `:findEntity(name)` | Entity | 名前で検索。★**見つからなくても nil ではない**（無効な Entity が返る）。`if e then` は常に真なので `e:isValid()` で確かめる。無効な e への `e.transform` は例外、`e:hasComponent(...)` は常に false |
| `:setUVScale(e, u, v)` | — | UV タイリング（生成時に1回。GPU 同期あり） |
| `:setColor(e, r, g, b)` | — | 頂点カラーで着色（生成時に1回。毎フレーム禁止） |
| `:setUiText(e, text)` | — | `UIText.text` を書き換える（無ければ何もしない）。タイプライター中なら先頭から再生し直す |
| `:getUiText(e)` | string | `UIText.text` を読む（無ければ空文字列） |
| `:setUiTypewriter(e, charsPerSec)` | — | タイプライター速度（文字/秒）を設定して先頭から再生。0=即全表示（スキップに使える） |
| `:isUiTypewriterDone(e)` | bool | タイプライターが全文まで到達したか（会話の「クリックで次へ」判定用。無効時は true） |
| `:setUiColor(e, r, g, b, a)` | — | `UIImage.color` 優先、無ければ `UIText.color`（どちらも無ければ何もしない） |
| `:setUiVisible(e, visible)` | — | `UIRect.visible` 優先（自身と子孫ごと隠す）、UIRect が無く UICanvas のみなら `UICanvas.visible` |
| `:setUiTexture(e, path)` | — | `UIImage.texturePath` を差し替え（assets 相対。無ければ何もしない） |
| `:setUiUvScroll(e, su, sv)` | — | `UIImage.uvScroll`（uv/秒）を設定。`uvMax>1`（タイル）と併用で流れるパターン。連番アニメ中は無視 |
| `:setUiAnim(e, frames, fps, cols, row)` | — | UIImage の連番アニメ設定（`frames=0` で停止し uvMin/uvMax 指定に戻る。`cols=0`=frames と同じ=横1行ストリップ、`row`=シート内の行）。**呼ぶたび再生位置が頭に戻る** |
| `:setUiAnimMode(e, mode)` | — | 再生モード（0=ループ 1=単発（最終フレームで停止） 2=往復）。再生位置は頭に戻る |
| `:restartUiAnim(e)` | — | 連番アニメを頭から再生し直す（設定は変えない） |
| `:isUiAnimDone(e)` | bool | 単発（mode=1）の再生が終わったか。ループ/往復は常に false |
| `:setUiFill(e, amount)` | — | `UIImage.fillAmount`（表示割合 0..1、クランプあり）を設定。HPバー/ゲージ用 |
| `:getUiFill(e)` | number | `UIImage.fillAmount` を読む（無ければ 0） |
| `:setUiRotation(e, deg)` | — | `UIRect.rotation`（視覚回転・度・時計回り。ピボット回り、子孫も一緒に回る）を設定 |
| `:getUiRotation(e)` | number | `UIRect.rotation` を読む（無ければ 0） |
| `:getUiSlider(e)` | number | `UISlider.value`（実値 min..max）を読む（無ければ 0） |
| `:setUiSlider(e, v)` | — | `UISlider.value` を設定（min..max へクランプ。`onChangeEvent` は発火しない） |
| `:getUiToggle(e)` | bool | `UIToggle.isOn` を読む（無ければ false） |
| `:setUiToggle(e, on)` | — | `UIToggle.isOn` を設定（`onChangeEvent` は発火しない） |
| `:getUiScroll(e)` | x, y | `UIScrollView` のスクロール量(px)を2値で返す |
| `:setUiScroll(e, x, y)` | — | スクロール量を設定（コンテンツ量へ自動クランプ。大きい値で「一番下へ」） |
| `:tweenUi(e, params)` | — | UI をトゥイーンで動かす。`params={dx?,dy?,scale?,scaleX?,scaleY?,alpha?,rotate?,color?,shake?,shakeFreq?,fill?,countTo?,countFrom?,countFmt?,onComplete?,duration?,delay?,easing?}`。`dx/dy`=UIRect offset の相対移動(px)、`scale/scaleX/scaleY/alpha/rotate/color`=見た目のみ（子孫にも掛かる。`rotate` は度・絶対目標値で `UIRect.rotation` へ加算合成。`scaleX/scaleY` で非等方=フリップ/スカッシュ）。`color={r,g,b}`=RGB乗算の絶対目標値（1超えで白フラッシュ。完了後も持続={1,1,1}で解除）。`shake`=振幅px の振動（duration で 0 へ減衰。`shakeFreq`=Hz 既定24）。`fill`=UIImage.fillAmount の絶対目標値（ゲージなめらか増減。from は現在値）。`countTo`=UIText への数字ロール（`countFrom` 省略時は現在テキストの数値解釈、`countFmt`=printf 書式 `"%d"/"%05d"/"%.1f"`）。`onComplete`=完了時に1回呼ばれる関数（SE同期/チェーン）。`easing`: `"linear"/"in"/"out"/"inOut"/"back"/"bounce"/"elastic"/"expo"/"inBack"/"inOutBack"/"quint"/"sine"`。`e` は Entity かエンティティID |
| `:stopUiTweens(e)` | — | 進行中の tween を全打ち切り+視覚値リセット（DOTween の Kill 相当。連打対策） |
| `:showUi(e)` | — | 表示して `UIAnimator` の出現アニメを最初から再生（無ければ visible=true のみ） |
| `:hideUi(e)` | — | 出現アニメの逆再生で消す（子孫ごと。消えた後はクリック不可）。無アニメなら即非表示。戻すのは `showUi` |
| `:setMaterialTexture(e, slot, path, submesh?)` | bool | メッシュの材質のテクスチャをインスタンス単位で差し替える（Inspector の D&D / MCP `set_texture` と同じ上書き）。`slot` = `"albedo"` / `"normal"` / `"metalRoughness"` / `"emissive"`。`path` = assets 相対 / **`"rt:<name>"`（カメラのレンダーターゲット。上の「カメラの出力先」）** / `""`（上書きを外す）。`submesh` 省略 = 全サブメッシュ。GPU 同期なし。MeshRenderer が無い・slot が不正なら false。**emissive は貼っただけでは光らない**（`emissiveIntensity` も上げる）。カスタムシェーダーの材質では `t0`=albedo / `t24`=emissive として読める |
| `:getMaterialTexture(e, slot, submesh?)` | string | 上書き中のテクスチャパス（無ければ `""`。`submesh` 省略 = 0） |
| `:setSpriteEffect(e, value)` | — | Sprite2D の effectValue（カスタムシェーダーへの汎用値）を変更。毎フレーム可 |
| `:setSpriteAlpha(e, alpha)` | — | Sprite2D の不透明度(0..1)を変更。半透明演出用。毎フレーム可 |
| `:setSpriteParams(e, x, y, z, w)` | — | Sprite2D の shaderParams（カスタムシェーダーへの汎用 float4、TEXCOORD2）を変更。毎フレーム可 |
| `:setSpriteUV(e, u0, v0, u1, v1)` | — | Sprite2D の uvMin/uvMax を直接指定（アトラス切り出しの実行時切替）。`animFrames>0` 中は描画時に上書きされる |
| `:setSpriteScroll(e, su, sv)` | — | Sprite2D の UVスクロール速度（単位/秒）。溶岩表面・滝・背景ループ用。`animFrames>0` 中は無視 |
| `:setSpriteAnim(e, frames, fps, cols, row)` | — | Sprite2D のフリップブックアニメ設定（`frames=0` で停止し UV 指定に戻る。`cols=0`=frames と同じ=横1行ストリップ、`row`=シート内の行）。**呼ぶたび再生位置が頭に戻る**＝モーション切替がこれ1発 |
| `:setSpriteAnimMode(e, mode)` | — | 再生モード（0=ループ 1=単発（最終フレームで停止） 2=往復）。再生位置は頭に戻る |
| `:restartSpriteAnim(e)` | — | 連番アニメを頭から再生し直す（設定は変えない） |
| `:isSpriteAnimDone(e)` | bool | 単発（mode=1）の再生が終わったか。爆発スプライトを消す判定に使う |
| `:setMeshEffect(e, value)` | — | MeshRenderer の effectValue（カスタムシェーダーへの汎用値）を変更。毎フレーム可 |
| `:setMeshParams(e, x, y, z, w)` | — | MeshRenderer の shaderParams（カスタムシェーダーへの汎用 float4）を変更。毎フレーム可 |
| `:setMeshUvScroll(e, su, sv)` | — | MeshRenderer の UVスクロール速度（uv/秒）。滝/溶岩/コンベア/流れる雲。頂点を触らないので毎フレーム可（VB再生成なし） |
| `:setMeshAnim(e, frames, fps, cols, row)` | — | MeshRenderer の連番アニメ設定（`frames=0` で停止）。板ポリの炎/爆発、アニメする看板。**呼ぶたび再生位置が頭に戻る** |
| `:setMeshAnimMode(e, mode)` | — | 再生モード（0=ループ 1=単発 2=往復）。再生位置は頭に戻る |
| `:isMeshAnimDone(e)` | bool | 単発（mode=1）の再生が終わったか |
| `:gimmicks()` | table | Gimmick 付き全エンティティを配列で返す（要素: `{e,name,kind,period,phase,amplitude,threshold,solid,deadly}`） |
| `:queryByTag(tag)` | table | タグ一致エンティティの**名前配列** |
| `:findAll(nameOrTag)` | Entity[] | 名前が一致、またはタグを持つエンティティを**全部**（Entity の配列。無ければ空） |
| `:entityById(id)` | Entity \| nil | 数値 id（`entity.id` / events の `source`）から Entity。世代つき: 削除されて id が再利用された別物は nil |
| `:instantiate(prefabPath, pos?, rot?, cb?)` | int | プレハブ（`.prefab`、assets 相対）を生成。生成はフレーム境界なので要求番号を返し、生成後に `cb(entity)` が呼ばれる（失敗は `cb(nil, 理由)`）。`pos` / `rot` は Vec3 かテーブル |
| `:queryInBox(minX, minZ, maxX, maxZ, tag?)` | table | XZ 矩形内のエンティティ名配列（RTS の矩形選択向け） |
| `:sun()` | Light \| nil | 最初の `DirectionalLight`（＝太陽）。時間帯演出はこれを駆動する |
| `:lightCount()` | table | `{point=, spot=, directional=, total=, maxTotal=1024, maxPerCluster=128}`。**上限に引っかかってないかの確認用**。クラスタードライティング(Forward+)なので点/スポットの個別上限は無く合計 1024 灯まで。ただし画面を割ったクラスタ 1 マスで評価できるのは 128 灯までで、密集して超えた所は黙って消える。**影が落ちるのは spot 4 / point 2 のまま** |
| `:getAmbient()` / `:setAmbient(v)` | float / — | 環境光（＝影部分の明るさ）。実体は `DirectionalLight.ambient`。読みは最初の太陽、書きは全太陽へ |
| `:getShadowsEnabled()` / `:setShadowsEnabled(b)` | bool / — | リアルタイム影（CSM）の ON/OFF。false で影パスごとスキップ |
| `:getSkybox()` | table | `{envMapPath=, iblIntensity=, skyboxIntensity=, drawSkybox=}` |
| `:setSkybox{...}` | — | 渡したキーだけ上書き（`iblIntensity` / `skyboxIntensity` / `drawSkybox`）。`envMapPath` の実行時差し替えは非対応 |
| `:setSplitScreen(n, layout?)` / `:getSplitScreen()` | — / int | 画面分割。`n`=0/1 で解除、2..4 で分割（範囲外はクランプ）。区画 1=メインカメラ（フルポスト）、2 は既定で左右（区画1=左・2=右）。`layout="rows"` で上下（`"cols"`=左右が既定。n=2 のみ有効、`getSplitRect` も同じ並びになる）、3/4 は 2x2（左上・右上・左下・右下）。区画の間は 2px。ゲームの絵のときだけ有効で、Play 停止・シーン切替で解除 |
| `:setSplitView(i, px,py,pz, tx,ty,tz, fovDeg?)` | — | 区画 `i`（2..4）のカメラ（位置→注視点、上は +Y、縦 FOV 度、既定 60）。毎フレーム呼ぶ。区画 2..4 はトーンマップのみ（ブルーム・TAA・パーティクル無し、影は区画 1 のものを読む） |
| `:getViewSize()` | w, h | ゲーム矩形全体の大きさ（物理 px）。`ui:text` / `ui:rect` の座標系の大きさ |
| `:getSplitRect(i)` | x, y, w, h | `i`=1..4。ゲーム矩形の原点から見た区画 `i` の矩形（ui 座標そのまま・隙間込み）。分割なし／`i` が n 超過なら全体 `0,0,w,h` |

### Input（`input`）
| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:isKeyDown(vk)` | bool | 押されている間 true |
| `:isKeyPressed(vk)` | bool | 押した瞬間だけ true |
| `:isAsyncKeyDown(vk)` | bool | 非同期キー状態 |
| `:isMouseCaptured()` | bool | マウスキャプチャ中か |
| `:setMouseCapture(b)` | — | マウスキャプチャ ON/OFF |
| `:isRightMouseDown()` | bool | 右ボタン |
| `:getMouseDeltaX()` / `:getMouseDeltaY()` | float | マウス移動量 |

> `vk` には `KEY_*` 定数（§4）を渡す。文字列で扱う `keyDown("W")`（§5）も用意。

### Gamepad（`input`、Xbox コントローラー / XInput、`pad` = 0..3）
| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:isPadConnected(pad)` | bool | 接続中か |
| `:getConnectedPadCount()` | int | 接続台数 |
| `:isPadButtonDown(pad, btn)` | bool | 押されている間 true |
| `:isPadButtonPressed(pad, btn)` | bool | 押した瞬間だけ true |
| `:isPadButtonReleased(pad, btn)` | bool | 離した瞬間だけ true |
| `:getPadLeftStickX/Y(pad)` / `:getPadRightStickX/Y(pad)` | float | スティック傾き（円形デッドゾーン適用済み、-1..1） |
| `:getPadLeftTrigger(pad)` / `:getPadRightTrigger(pad)` | float | トリガー押し込み量（デッドゾーン適用済み、0..1） |
| `:setPadVibration(pad, leftMotor, rightMotor)` | — | 振動（0.0..1.0。left=低周波・強、right=高周波・弱） |
| `:setPadVibrationTimed(pad, leftMotor, rightMotor, sec)` | — | sec 秒後に自動停止する振動（ワンショット向け） |

`btn` には `PAD_A PAD_B PAD_X PAD_Y PAD_LB PAD_RB PAD_BACK PAD_START PAD_LSTICK PAD_RSTICK PAD_DPAD_UP/DOWN/LEFT/RIGHT` 定数を渡す（値は `XINPUT_GAMEPAD_*` と同一）。
文字列名で済ます `padDown("A")` / `padPressed("RB")` / `padStick("left")` / `padVibrate(low, high, sec?)`（§5）も用意。
デッドゾーンは XInput 標準値（`XINPUT_GAMEPAD_{LEFT,RIGHT}_THUMB_DEADZONE` / `TRIGGER_THRESHOLD`）を使用し、スティックは軸別ではなく円形（radial）で処理（斜め入力が弱くならないよう）。

### Camera（`camera`）
| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:moveForward(amt)` / `:moveRight(amt)` / `:moveUp(amt)` | — | 移動 |
| `:rotate(dyaw, dpitch)` | — | 回転 |
| `:getPosition()` / `:setPosition(v)` | Vec3 | 位置 |
| `:getYaw()` / `:getPitch()` / `:setYaw(v)` / `:setPitch(v)` | float | 向き |
| `:getMoveSpeed()` / `:setMoveSpeed(v)` | float | ★**エディタのフライ操作専用**。読むのは `EngineMode::Editor` の経路だけなので、Play・配布ゲームでは呼んでも何も起きない |
| `:getMouseSensitivity()` / `:setMouseSensitivity(v)` | float | ★同上。ゲーム内のマウス感度は自前で持つこと |
| `:project(x, y, z)` | u, v, visible | ワールド座標→正規化スクリーン座標（左上原点 [0,1]）。3 値返し。頭上ダメージ表示等に |

### AudioSystem（`audio`）
| メソッド | 説明 |
|---|---|
| `:playBGM(path, loop?=true, fade?)` / `:stopBGM()` / `:pauseBGM()` / `:resumeBGM()` | BGM 制御（対応形式: `.wav` / `.mp3` / `.ogg`）。`fade` 秒で今の曲からクロスフェード。**`.ogg` は自動でストリーミング**（丸ごとデコードしない） |
| `:crossfadeBGM(path, sec?=2, loop?=true)` | `playBGM(path, loop, sec)` と同じ |
| `:setBGMLoopPoints(startSec, endSec?)` | ループ範囲（イントロ付きの曲）。end 省略 = 曲の終わり。OGG の `LOOPSTART`/`LOOPLENGTH`/`LOOPEND` タグ（サンプル数）があれば既定でそれ。ストリームは先読み（最大約 4.5 秒）の後から効く |
| `:seekBGM(sec)` | 再生中 BGM の位置を秒指定でジャンプ（ループ設定維持。イントロスキップ等に） |
| `:setBGMRate(ratio)` | BGM 再生速度倍率（ピッチ連動、0.05〜2.0）。1=通常、0.5=半速+1oct下。スローモ演出用。playBGM で 1.0 に戻る |
| `:setListener(x, y, z)` | 空間SFXのリスナー位置を上書き（プレイヤー中心の定位に）。毎フレーム呼ぶ想定。一度呼ぶとカメラ位置より優先 |
| `:playSFX(path)` | 2D 効果音 |
| `:playSpatial(path, x, y, z, minD, maxD, vol?, loop?)` | 3D 空間効果音。**ID を返す**（`playSpatialId` と同じ値。受け取らない書き方は従来どおり） |
| `:stopAllSFX()` | 全 SE 停止 |
| `:playSFXId(path, loop?, vol?)` | **ID を返す** 2D 効果音。ループ音（環境音・機械の唸り）はこちらで鳴らす |
| `:playSpatialId(path, x, y, z, minD, maxD, vol?, loop?)` | **ID を返す** 3D 空間効果音 |
| `:stopVoice(id, fade?)` | その 1 本だけ止める（`stopAllSFX` の巻き添えを避ける）。`fade` 秒でフェードアウトしてから止める |
| `:fadeVoice(id, target, sec)` | その 1 本を `sec` 秒で音量 `target`（0..1）へ。止めない（ダッキング / 後からフェードイン） |
| `:setVoicePriority(id, p)` | 優先度 0..255（大きいほど大事） |
| `:setVoiceVolume(id, v)` | その 1 本の音量 0..1（フェードアウトに） |
| `:setVoicePitch(id, ratio)` | その 1 本の再生速度＝ピッチ 0.1〜2.0（機械のスピンダウン等） |
| `:moveVoice(id, x, y, z)` | 空間音源の位置を更新（動く物に音を追従させる） |
| `:isVoicePlaying(id)` | まだ鳴っているか |
| `:setMasterVolume(v)` / `:setBGMVolume(v)` / `:setSFXVolume(v)` | 音量設定 |
| `:getMasterVolume()` / `:getBGMVolume()` / `:getSFXVolume()` | 音量取得 |
| `:getBGMList()` / `:getSFXList()` | ファイル一覧。**エディタ専用**（配布ゲームでは常に空。一覧はエディタのピッカ用で、pak の中身は列挙しない）。サウンドテスト画面を作るならスクリプト側に曲名の配列を持つこと |
| `:rescan()` | オーディオフォルダ再スキャン |
| `:play(path, opts?)` → id | 汎用の再生口。`opts`: `bus='sfx'`, `volume=1`, `pitch=1`, `loop=false`, `priority=128`, `pos=Vec3`（渡すと 3D）, `minDistance=1`, `maxDistance=30`, `reverb=1`（リバーブ送りの倍率）, `stream=false`（`.ogg` の 2D をストリーミング）, `fadeIn=0`, `loopStart`/`loopEnd`（秒）。失敗 -1 |
| `:playStream(path, opts?)` → id | 長い環境音を OGG のままストリーミング。既定 `bus='ambience'`, `loop=true` |
| `:createBus(name, parent?='master')` → bool | ユーザー定義バス（XAudio2 サブミックス）。既にあれば何もしない。入れ子 8 段まで |
| `:setBusVolume(name, v)` / `:getBusVolume(name)` | バス音量 0..4（`setMasterVolume/setBGMVolume/setSFXVolume` は `master/music/sfx` の別名） |
| `:setBusMute(name, b)` / `:isBusMuted(name)` | ミュート |
| `:setBusLowpass(name, hz)` / `:getBusLowpass(name)` | ローパス（0 = 無し。上限は出力サンプルレート/6 ≒ 8kHz） |
| `:setBusReverbSend(name, v)` / `:getBusReverbSend(name)` | リバーブへの送り量 0..1（既定 sfx/ambience 1, voice 0.6, music/ui 0） |
| `:setBusVoiceLimit(name, n)` / `:getBusVoiceLimit(name)` | バスごとの実ボイス上限（0 = なし。子孫バスも数える） |
| `:getBuses()` → {name,...} | 親 → 子の順（master が先頭） |
| `:getBusLevel(name)` → peakDb, rmsDb | バスのメーター（フェーダー後の dBFS、-120 = 無音。ピーク 0.5 秒保持、RMS 0.3 秒平滑） |
| `:setMaxVoices(n)` / `:getMaxVoices()` | 実ボイスの全体上限（既定 32。BGM とストリームは数えない） |
| `:getVoiceCount()` → real, virtual | 実ボイス / 仮想ボイス（音は出さず位置だけ進めている）の本数 |
| `:defineSnapshot(name, {bus={volume=, db=, lowpass=}, ...})` → bool | スナップショット定義（バス設定の組）。値はユーザー音量に掛ける補正 |
| `:setSnapshot(name, sec?=0.5)` → bool / `:getSnapshot()` / `:getSnapshots()` | スナップショットへ sec 秒で遷移（`'default'` = 補正なし）。音量は線形、ローパスは対数で補間 |
| `:setReverb(preset, wet?=0.35)` → bool / `:getReverbPresets()` | AudioReverbZone の外で使う既定の響き（Play を止めると none に戻る） |

**ボイス上限と仮想化**: 上限に達したら 優先度が低い → 小さく聞こえている → 古い の順に 1 本奪う（ループ音は仮想へ落とすだけ、
ワンショットは止める。全部こちらより大事ならワンショットは鳴らさず -1）。遠い / バスがミュートで -60dB 未満の音も仮想になり、
近づくと続きから鳴る（-54dB で復帰するヒステリシス付き）。`isVoicePlaying` は仮想中も true。
BGM とストリームは上限に数えず、奪わず、仮想化しない。音声デバイスが無い PC では全部が仮想ボイス（`noDevice`）として位置だけ進む。

### PhysicsSystem（`physics`）
| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:autoCollider(e)` | — | メッシュ頂点から Convex Hull を自動生成（既存コライダーがあればスキップ・最大256頂点） |
| `:addBoxCollider(e, hx, hy, hz)` | — | ボックスコライダー追加 |
| `:addSphereCollider(e, radius)` | — | 球コライダー追加 |
| `:addCapsuleCollider(e, radius, halfHeight)` | — | カプセルコライダー追加 |
| `:addRigidBody(e, motionType, mass)` | — | 剛体追加（motionType=`MOTION_*`） |
| `:removeRigidBody(e)` | — | 剛体削除 |
| `:applyForce(e, vec3)` | — | 力を加える |
| `:applyImpulse(e, vec3)` | — | 撃力を加える |
| `:setVelocity(e, vec3)` / `:getVelocity(e)` | — / Vec3 | 速度 |
| `:setPosition(e, vec3)` | — | 物理位置を設定 |
| `:raycast(origin, dir, maxDist, ignoreEntity?)` | RaycastHit | レイキャスト。キャラ（CharacterController）もカプセルとして当たる。始点が自分のカプセルの中なら自分は無視される。`ignoreEntity` を渡すとそのエンティティの剛体 / キャラを無視する |
| `:overlapBox(center, half, maxN?=32, ignoreEntity?)` | table | 重なっているエンティティ配列。判定は**相手の実形状**（回した壁・メッシュの凹みも見る。以前は AABB のみ）。キャラも含む。同じ Entity は 1 回だけ。`ignoreEntity` は結果から除く |
| `:overlapSphere(center, radius, maxN?=32, ignoreEntity?)` | table | 同上（球） |
| `:raycast(origin, dir, maxDist, opts?)` | RaycastHit | 4 つ目は Entity（従来どおり除外）か `opts = {mask=, ignore=Entity\|{...}, triggers=}`。`mask` は名前の配列 / ビット列。省略 = IgnoreRaycast 以外の全部。戻りに `fraction`（0..1）と `layer` が増えた |
| `:raycastAll(origin, dir, maxDist, opts?)` | table | レイが貫く全部を近い順の配列で返す |
| `:sphereCast(origin, radius, dir, maxDist, opts?)` | RaycastHit | 球を dir へ動かして最初に当たる相手（当たらなければ `hit=false`）。`opts.all=true` で全部の配列。`distance` は形状が動けた距離、`normal` は当たった面の向き |
| `:capsuleCast(p0, p1, radius, dir, maxDist, opts?)` | RaycastHit | カプセル版（p0 / p1 は両端の球の中心） |
| `:boxCast(center, half, rotation?, dir, maxDist, opts?)` | RaycastHit | 箱版（rotation は度のオイラー。nil = 無回転） |
| `:overlapBox` / `:overlapSphere` の最後の引数 | table | Entity の代わりに `opts`（`mask` / `ignore`）も渡せる |
| `:setLayer(e, layer)` / `:getLayer(e)` | bool / int | 物理レイヤー（0..31 か名前）。RigidBody / CharacterController の `layer` |

`layers`（グローバル）: `layers.name(i)` / `layers.index(name)` / `layers.mask("Enemy","Default")` / `layers.except("Player")` / `layers.all()` / `layers.collides(a,b)` と定数 `DEFAULT PLAYER ENEMY PROJECTILE TRIGGER IGNORE_RAYCAST`。
名前と衝突行列はプロジェクトの `assets/physics_layers.json`（エディタ: エンジン設定 > 物理レイヤー。MCP: `physics_layers`）。初期は Default / Player / Enemy / Projectile / Trigger / IgnoreRaycast で、衝突はすべて有効（従来と同じ）。
静的同士は常に衝突しない。行列で外した組は物理でも素通りになる（キャラ同士の押し合いは行列の対象外）。`triggers` は予約で、いまは効果がない。
| `:setPaused(b)` | — | 物理ステップ停止/再開 |
| `:step(dt)` | — | 手動 1 ステップ（駒送り）。Transform へも書き戻す（キネマティックへの送り・キャラ 1 ステップも含む） |
| `:setGravity(vec3)` | — | 重力ベクトル設定 |
| `:addCharacterController(e, radius, halfHeight)` | — | キャラコン追加（RigidBody と排他） |
| `:move(e, vx, vz)` | — | 水平移動入力（world XZ 目標速度・毎フレーム呼ぶ） |
| `:jump(e, amount?)` | — | ジャンプ（接地中のみ・amount<=0 で既定 jumpSpeed） |
| `:isGrounded(e)` | bool | 接地判定 |
| `:warp(e, x, y, z)` | — | 任意座標へ即テレポート。CharacterController があれば SetCharacterPosition + 縦速度/移動入力リセット、無ければ RigidBody の位置、それも無ければ Transform を直接書く |

### RaycastHit
```lua
hit.hit       -- bool
hit.distance  -- float
hit.point     -- Vec3
hit.normal    -- Vec3
hit.entity    -- 当たった相手の Entity（剛体・インスタンス群・キャラ）。無ければ nil
```

#### 物理の規約（当たり判定の大きさ・位置）
- コライダーの `offset` は**エンティティのローカル**（回転とスケールを通る。Unity の `Collider.center` と同じ）。ボディの原点は Transform の位置で、`physics:setPosition` もその位置を指す。
- 負のスケールは符号を捨てて大きさにする（球・カプセル・箱）。0 は 1mm。`meshCollider` は符号（鏡像）を残す。
- 質量が 0 以下の動的剛体は質量 1 として扱う（Jolt が質量 0 で落ちるため）。摩擦・反発・減衰の負値は 0 に切る。
- Play 中に静的 / キネマティックの Transform・スケール・コライダー部品を変えると、判定が追従する（大きなシーンでは最大数フレーム遅れる）。
- 動的剛体の `transform.rotation`（Euler）も物理が更新する。
- 厚さ 0 の平面メッシュ（`meshCollider`）は裏からも当たる（両面）。
- **新規に作る** RigidBody（Add Component・`set_component` で無いものを作る・`physics:addRigidBody`）の既定は 摩擦 0.6 / 反発 0.1 / `continuousCollision` ON。シーン JSON で省略した値と、既存の剛体は従来どおり（0.3 / 0.4 / OFF）。

### events（`events`）— イベントバス
| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:on(name, fn)` | id(uint) | 購読。`fn(data)` の data はテーブル。**Play 中のみ有効。`OnStart()` 内で登録すること** |
| `:off(id)` | — | 個別解除（`on` が返した id） |
| `:emit(name, data?)` | — | 発火（同期）。data は `{key=val,...}`。値は num / str / bool に加えて **Entity・Vec3・浅いテーブル**（1 段。コピーして渡すので受け手が書き換えても他に見えない）。`data.source` / `data.other` に Entity を入れると、受け手に `source` / `other`（数値 id）と `sourceEntity` / `otherEntity`（Entity。`:isValid()` で生死確認）が届く |
| `:clear()` | — | 全購読解除（Play 開始時に自動 clear） |

> Trigger の `EmitEvent` アクション（§8）も C++ からこの `emit` を呼ぶ。物理接触は `engine.contact.enter` / `engine.contact.exit` を Post する（`source` / `other` と `sourceEntity` / `otherEntity` つき）。

> **呼び方の統一**: `display` / `ui` / `fx` / `events` / `net` を含め、`nav` / `ai` / `save` / `hw` / `shader` / `post` / `ssao` / `taa` / `Sequence` / `time` / `task` / `Lighting` / `FX` / `vfx` / `uifx` / `Anim` / `Flick` などの**モジュールの関数は `mod.f(...)` でも `mod:f(...)` でも同じ結果**で呼べる（先頭が自分自身かどうかで判定）。`scene` / `input` / `camera` / `physics` / `audio` は従来どおりコロン（`:`）。

### require / OnReload / OnMessage（モジュールとホットリロード）
| 名前 | 説明 |
|---|---|
| `require(name)` | `assets/modules/` → `assets/lib/` → `assets/scripting.json` の `modulePaths` の順に探す。`.` も `/` も区切り（`"math.vec"` = `modules/math/vec.lua`、無ければ `.../vec/init.lua`）。1 度だけ実行して戻り値を覚える（`return` 無しは `true`）。グローバルは共有。循環・`..`・絶対パス・`\`・ドライブ指定はエラー。配布ゲームは `game.unopak` から読む |
| `function OnReload(self)` | 任意。状態を保つホットリロード（`"hotReload": "preserve"`）で、新しい版に定義があれば 1 回呼ばれる（`OnStart` は呼ばれない） |
| `function OnMessage(self, name, ...)` | 任意。`entity:send(name, ...)` で届く |

詳細（購読・タイマーの扱いなど）は [`SCRIPTING.md`](SCRIPTING.md) の「ホットリロード」「モジュール（require）」。

### nav（`nav`）— ナビメッシュ経路探索（v1.9.0+）
シーンのメッシュをボクセル化して焼いた歩行面の上で、A* + ファネルの経路を引く。
焼くのはエディタの **ツール > ナビメッシュ**（または `dx12_navmesh_build`）。設定はシーンに、
焼いた実体はシーンの隣の `.nav` に保存される。

| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:ready()` | bool | ナビメッシュが焼けているか。焼く前は他の API が全部空を返す |
| `:sample(pos, radius?)` | Vec3 \| nil | 位置を一番近い歩行面へ落とす。高さは坂道でもボクセル分解能で正確（足が浮かない） |
| `:findPath(from, to, radius?)` | `{Vec3, ...}` | A* + ファネルの折れ線。空テーブルなら経路なし。**最後の点が `to` から離れていれば「そこまでしか行けない」** |
| `:raycast(from, to)` | hit:bool, point:Vec3 | 壁に当たるまで直進。「経路を張らずに真っ直ぐ行けるか」の判定 |
| `:moveAlong(from, to)` | Vec3 | 壁で滑らせた移動先（精密な当たり判定つきの 1 歩） |

```lua
function OnStart(self)
    self.path, self.idx, self.t = {}, 1, 0
end

function OnUpdate(self, dt)
    if not nav:ready() then return end
    local me, target = self.transform.position, scene:findEntity("Player").transform.position

    -- ★findPath を毎フレーム全員ぶん呼ばないこと。数十フレームに 1 回引き直して、
    --   間は折れ線を追うだけで足りる。
    self.t = self.t + dt
    if self.t > 0.5 then
        self.t, self.idx = 0, 1
        self.path = nav:findPath(me, target, 0.4)
    end

    local wp = self.path[self.idx]
    if wp then
        if (wp.x - me.x)^2 + (wp.z - me.z)^2 < 0.09 then self.idx = self.idx + 1 end
        local dir = Vec3.new(wp.x - me.x, 0, wp.z - me.z)
        self.transform.position = nav:moveAlong(me, Vec3.new(me.x + dir.x * dt, me.y, me.z + dir.z * dt))
    end
end
```

MCP からは `dx12_navmesh_build` / `settings` / `info` / `path` / `sample` / `raycast` / `debug` / `clear` の
8 ツールで同じことができる（`dx12_navmesh_debug` でシーンビューにワイヤを重ねられる）。

#### polyRef / 4 状態のレイ / 通路（パス・コリドー）/ 群衆（v1.20+）
`nav.f(...)` でも `nav:f(...)` でも呼べる。旧 API（上の表）は互換のまま、欠陥だけ直した
（`sample` はセル中心へ飛ばず点を含むポリゴン上の最近点を返す / `moveAlong` は壁を抜けず、着地が壁の辺から少し内側 /
`raycast` の偽陰性＝始点を含まないポリゴンから撃っていた、を直した。★ただし旧 `raycast` の `false` は今も
「通れた」とは限らない）。

| 関数 | 戻り値 | 説明 |
|---|---|---|
| `nav.locate(pos, radius?)` | ref:int, Vec3 \| nil | 点を含むポリゴンの参照（polyRef）。焼き直すと古い ref は無効 |
| `nav.isValidRef(ref)` | bool | |
| `nav.raycastEx(from, to, ref?)` | `{status, hit, t, point, normal, ref}` | `status` = `clear` / `hit` / `startOffMesh` / `truncated`（判定不能を区別） |
| `nav.moveAlongEx(from, to, ref?)` | Vec3, ref | ref を持ち回る滑り移動 |
| `nav.findPathEx(from, to, radius?)` | `{status, points, length, reached}` | `status` = `complete` / `partial` / `failed` |
| `nav.corridor(pos, radius?)` | NavCorridor \| nil | 通路。`c:setTarget(pos)` で A*、以後は `c:corners(n, margin)` / `c:advance(dist, margin)` / `c:move(pos)` / `c:moveTarget(pos)` / `c:optimize()` を毎フレーム（A* をやり直さない） |
| `nav.agentAdd(entity, params?)` | bool | 群衆に入れる。エンジンが 1/60 秒の固定ステップで動かし Transform を書く。`params`: `radius, maxSpeed, maxAccel, separation, wallMargin, avoidance(0..3\|false), faceMovement, turnRate, yOffset` |
| `nav.agentMoveTo(entity, pos, speed?)` / `agentVelocity(entity, vel)` / `agentStop` / `agentRemove` / `agentSet(entity, params)` | bool | 目標 / 速度で動かす |
| `nav.agentState(entity)` | table \| nil | `pos, vel, desiredVel, speed, state, partial, distance, arrived, target, neighbors, corners` |

群衆は Detour の dtCrowd と同じ組み立て（操舵 → 分離 → 速度サンプリングの回避 → 押し出し → 通路の上で確定＝ナビの外へ
出ない）。乱数を使わず id 順に処理するので決定論。群衆のエンティティは親を持たないこと・CharacterController / 動的
RigidBody と併用しないこと。ゲーム側で `transform.position` を書くと（ワープ）次のステップで気づいて置き直す。

### ai（`ai`）/ Brain — ゲーム AI（v1.20+）
Brain コンポーネント（§7）＝ 知覚（視覚: 視野角・距離・物理レイで遮蔽、確認時間 / 聴覚: `ai.sound` を半径と遮蔽で /
記憶）→ 黒板 → ユーティリティ評価（考慮事項 × カーブ、ヒステリシス・最低継続・クールダウン）→ Lua の行動。
**Play 中だけ動く**。1/60 秒の固定ステップ・シード付き乱数で決定論（`math.random` は Play ごとに種が変わるので使わない）。

```lua
function OnStart(self)
    local b = ai.brain(self, { targets = "MainCamera", sightRange = 25, maxSpeed = 3.0 })
    b:action("wander", { weight = 0.2,
        update = function(b) if b:moveState() ~= "valid" or b:arrived(1.5) then
            local t = b:randomPoint(b:position(), 30); if t then b:moveTo(t) end end end })
    b:action("chase", {
        considerations = {
            { input = "target.lastSeenAge", min = 0, max = 6, curve = "step", invert = true },   -- 3 秒以内に見た
            { input = "target.distance",    min = 0, max = 30, curve = "linear", invert = true }, -- 近いほど
        },
        enter  = function(b) log("見つけた") end,
        update = function(b, dt) local p = b:lastKnown(); if p then b:moveTo(p, 6.0) end end })
end
```

| 関数 / メソッド | 説明 |
|---|---|
| `ai.brain(self\|entity\|name, config?)` | Brain のハンドル（無ければ付ける）。`config` は §7 の Brain のキー |
| `ai.brains()` | Brain を持つエンティティ（id 順） |
| `ai.emitSound(pos, radius, {tag, loudness, source}?)` | EventBus の `"ai.sound"` を発火（Trigger や C++ からも同じ名前で出せる） |
| `ai.soundOnEvent(eventName, radius, {tag, loudness}?)` | source 付きイベント → 音。`.animfsm` の clipEvents の足音をそのまま聞かせる |
| `ai.curve(type, x, {m,k,b,c,invert}?)` | カーブを試す。`linear / quadratic / logistic / step / inverse / smooth` |
| `b:action(name, {weight, cooldown, minDuration, considerations, enter, update, exit})` | 行動。`update` が `"done"` か `true` を返すと `cooldown` 秒は選ばない |
| `b:set/get/has/unset(key, ...)` | 黒板（number / bool / string / Vec3 / Entity） |
| `b:current()` / `timeInAction()` / `force(name)` / `think()` / `scores()` | 今の行動 / 強制 / 選び直し / **なぜその行動か**（`reason` と行動ごと・考慮事項ごとの内訳） |
| `b:moveTo(pos, speed?)` / `stop()` / `setSpeed(s)` / `arrived(tol?)` / `moveState()` / `distanceToGoal()` / `speed()` / `position()` | 群衆で移動 |
| `b:random()` / `randomRange(a,b)` / `randomInt(a,b)` / `randomPoint(center, r)` | シード付き乱数 |
| `b:canSee()` / `target()` / `awareness()` / `lastKnown()` / `lastSeenAge()` / `heard()` / `remember(pos)` / `forget()` / `sound(radius, tag?)` | 知覚と記憶 |
| `b:config{...}` / `getConfig(key)` / `entity()` / `id()` | 設定の読み書き（例 懐中電灯で視界を変える `b:config{ sightRange = 10 }`） |

黒板に自動で入る事実: `target`（Entity）/ `target.visible` / `target.seen`（awareness が 1 で確定）/ `target.awareness` /
`target.distance` / `target.known` / `target.lastKnown` / `target.lastSeenAge` / `target.lastHeardAge` /
`heard.age` / `heard.pos` / `heard.loudness` / `heard.tag` / `self.speed` / `action` / `time`。

デバッグ: エディタで Brain を選ぶと視界の扇形・視線・聞いた音・通路・行動の上位得点がシーンビューに出る（Inspector の
「実行中」に得点の内訳）。MCP のエンジンメソッド `brain_state {entity|name}` が黒板・知覚・得点の内訳・移動を JSON で返す。
ルールで書くディレクターのひな型は `assets/components/AiDirector.lua`（静寂 / 気配 / 追跡 / ヒントの拍を決めて
Brain の黒板 `director.beat` / `director.calm` / `director.intensity` へ書く）。

### net（`net`）— オンラインマルチプレイ（リッスンサーバー方式・ENetベース、開発中）
| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:host(port?)` | string(err) | リッスンサーバー開始（自分もプレイヤー参加）。省略時 `network.json` の既定ポート。空文字列=成功 |
| `:join(ip, port?)` | string(err) | サーバーへ接続開始。**非同期**（成立/失敗は `net.clientConnected`/`net.disconnected` イベントで分かる） |
| `:disconnect()` | — | 切断 |
| `:isServer()` / `:isClient()` / `:isConnected()` | bool | 状態確認 |
| `:localClientId()` | int | 自分の clientId（ホストは常に0） |
| `:players()` | `{id, rtt}[]` | **サーバー専用**。接続中プレイヤー一覧。クライアント側では**常に空**（ピア表は接続受理側にしか無い）。クライアントで人数や名簿が要るなら、サーバーが `rpcAll` で配るか、プレイヤーを表す NetworkIdentity 付きエンティティを数えること |
| `:spawn(prefabPath, x, y, z, owner?)` | netId(int), string(err) | **サーバー専用**。prefabPath は assets 相対（例 "prefabs/Player.prefab"）。生成はフレーム境界(`net.spawned`で分かる) |
| `:despawn(entity)` | string(err) | **サーバー専用**。NetworkIdentity付きエンティティを破棄(即時) |
| `:findByNetId(netId)` | Entity | netIdからエンティティを引く。見つからなければ`isValid()==false` |
| `:rpc(name, ...)` | string(err) | **クライアント専用**。サーバーへRPC送信。引数は number/string/boolean/Vec3 のみ |
| `:rpcAll(name, ...)` | string(err) | **サーバー専用**。全クライアントへRPC送信 |
| `:rpcClient(clientId, name, ...)` | string(err) | **サーバー専用**。特定クライアントへRPC送信 |
| `:onRpc(name, fn)` | — | RPCハンドラ登録。`fn(sender, ...)`。senderはクライアント受信時は常に0(サーバー) |
| `.udpOpen(port)` | sock, または nil + string(err) | **127.0.0.1:port だけ**に bind する非ブロッキング UDP ソケット（`0.0.0.0` や外部 IP には触れない）。port は 1024..65535。使用中などで失敗すると `nil, "…"`。`net.udpOpen(p)` でも `net:udpOpen(p)` でも可。ファイル経由の IPC（Defender/OneDrive が毎回走査する）の代わり。Play 停止・スクリプト再読込・GC で自動的に閉じるので次の Play で同じ port を取り直せる |
| `sock:recv()` | string/nil | 次の 1 通。無ければ nil（ブロックしない）。1 通の上限 64 KiB |
| `sock:recvLatest()` | string/nil | 溜まっている分をすべて読み捨て、最後の 1 通だけ返す（毎フレーム最新の入力スナップショットだけ欲しいとき）。無ければ nil |
| `sock:send(port, text)` | bool | `127.0.0.1:port` へ送る。1 通 60 KiB まで（超えると false） |
| `sock:close()` | — | 閉じる（何度呼んでもよい） |
| `:setInput{moveX=,moveZ=,aimYaw=,aimPitch=,buttons=,jump=}` | — | **クライアント専用**。毎フレーム(OnUpdate)呼ぶ想定。全フィールド省略可(既定0/false) |
| `:getInput(entity)` | `{moveX,moveZ,aimYaw,aimPitch,buttons,jump}` | **サーバー専用**。entityのNetworkIdentity._ownerの最新入力を読む |

> イベント: `events:on("net.hostStarted"|"net.clientConnected"|"net.clientDisconnected"|"net.connected"|"net.clientReady"|"net.spawned"|"net.despawned"|"net.disconnected", fn)`。
> `net.clientConnected`(サーバー視点、低レベル接続) / `net.clientReady`(サーバー視点、Baseline適用済み=対戦準備完了) / `net.connected`(クライアント視点、Welcome受信=`localClientId()`確定) の data に `client`(clientId) が入る。
> `net.spawned` の data に `netId`/`owner`、`net.despawned` の data に `netId` が入る。
> `NetworkIdentity` コンポーネント（Inspectorの「Network Identity」）を付けたエンティティが複製対象。サーバーが `_netId` を採番し、クライアント接続時に Welcome(clientId+シーンパス)→Baseline(netId対応表)→SceneReady のハンドシェイクで同期する。動的スポーンは `.prefab` を both サイドで個別に `InstantiatePrefab` するため通信量が小さい(JSON blob を流さない)。
>
> `NetworkTransform` コンポーネント（Inspectorの「Network Transform」）を NetworkIdentity と併用すると、サーバーが Transform(位置/回転/スケール、フィールドごとにon/off可)を `snapshotRate`(network.json、既定20Hz)で全readyクライアントへ送信する。`syncMode=0`(補間、既定): クライアントは `interpDelayMs`(既定100ms)だけ過去を描画するよう2点補間(位置lerp・回転slerp)して書き込む。`syncMode=1`(オーナー予測、自分がownerのCharacterController付きエンティティ向け): クライアントは自分の入力を即座にローカル物理へ反映しつつ(体感の遅延ゼロ)、サーバーから来た確定位置と自分の同tick時点の予測位置を比較し、`snapDistance`を超えて食い違っていたらサーバー位置へテレポート→未確認の入力だけ`PhysicsSystem::StepSingleCharacter`で再適用して「今」まで追いつく(古典的なclient-side prediction + reconciliation)。誤差が閾値以内ならローカル予測をそのまま信頼し補正しない。
> 入力コマンド: クライアントの`net:setInput`は直近3フレーム分を冗長送信(unreliable、パケットロス耐性)し、内部的には最大64件(`kInputHistoryCap`)の入力履歴を保持してリプレイに使う。サーバーは`net:getInput(entity)`で最新値(tickが一番新しいもの)を読み、`physics:move(entity, input.moveX, input.moveZ)`等ゲームスクリプト側で実際の移動に反映する想定(入力の適用方法はエンジンでなくゲームロジックが決める)。
>
> 興味管理(interest management): `NetworkIdentity.interestRadius`(0=常に関連)を使い、サーバーは各クライアントの所有エンティティ位置を観測点として、半径を超えて離れた複製エンティティのTransformスナップショットをそのクライアントへは送らない(帯域のO(接続数×エンティティ数)爆発を回避)。所有物が無いクライアントにはフィルタせず全部送る。現状は「継続的なスナップショット送信」だけを興味管理の対象にしており、動的スポーン(`net:spawn`)は引き続き全クライアントへブロードキャストする(スポーンは頻度が低く帯域上の主要因ではないため)。
> エディタの「ツール > Network」窓(Play中)でロール/tick/複製数と接続一覧(clientId・RTT・送受信バイト概算)を確認できる。
> 現状はフェーズ⑧(興味管理+統計窓)まで実装済み。**エディタ設定UI も実装済み**
> （`ツール > ネットワーク` の NetworkPanel。保存/既定値復帰つき）。セッション抽象は今後。

### hw（`hw`）— 物理ハードウェア（Arduino / ESP32）
USB シリアルでつないだ Arduino / ESP32 のボタン・ダイヤル・センサーを入力に、LED・振動などを出力に使う。エディタでも Play でも**配布ゲームでも**動く
（設定は `assets/hardware.json`、無くても動く。仕様と配線は [`HARDWARE.md`](HARDWARE.md)、MCP は [`MCP.md`](MCP.md) §4-19）。`:` ではなく `.` で呼ぶのは `hw.device` / `hw.list` の 2 つだけ。

| API | 戻り値 | 説明 |
|---|---|---|
| `hw.device(name)` | HwDevice | hardware.json の `name`（または MCP `hw_simulate` で作った仮想デバイス）のハンドル。**無い名前でも返る**（`connected` が false・値は 0） |
| `hw.list()` | `{ {name=, connected=, port=}, ... }` | 全デバイス |

**HwDevice**（`hw.device(name)` の戻り値）

| メンバ | 戻り値 | 説明 |
|---|---|---|
| `h.connected` | bool | Ready（`@ready` を受けて使える）のとき true。★**プロパティなので `h.connected`**（`h:connected()` と書かない） |
| `h.name` | string | デバイス名（プロパティ） |
| `h:get(ch)` | number | 正規化値 0..1（校正・平滑済み）。宣言に min/max が無ければ生値。無い / 未接続なら 0 |
| `h:raw(ch)` | number | 生値（ダイヤルなら 0..4095 など） |
| `h:down(ch)` / `h:pressed(ch)` / `h:released(ch)` | bool | bool チャンネルは raw≠0（`invert` で反転）、数値は value≥0.5。`pressed` / `released` はこのフレームの 0→1 / 1→0 |
| `h:set(ch, v)` | bool | 出力チャンネルへ 0..1 の正規化値。`dangerous` は `maxValue` で切られる。未接続・未宣言の ch は false。Play を止めると安全値へ戻る |

```lua
local radio = hw.device("radio")
if radio.connected then
  local f = radio:get("dial")          -- 0..1
  if radio:pressed("btn") then fx.burst(...) end
  radio:set("led", f)                  -- ダイヤルの位置で LED の明るさ
end
for _, d in ipairs(hw.list()) do print(d.name, d.connected, d.port) end
```

- 値はフレームの頭（`BeginFrame`）で確定するので、同じフレーム内では変わらない。切断・再接続はエンジンが自動で行う。
- **アクションへの割当**: hardware.json の `"actions": { "btn": "Jump" }` と書くと、そのチャンネルが `actions.get/down/pressed("Jump")` に効く
  （キーボードと同じアクションで遊べる＝実機なしで開発でき、展示中の故障時の代替にもなる。`get` の数値は押している間 1）。
  内部ではチャンネルに擬似キーコード（`0x10000` 以上）を割り当てて `ActionMap` へ束ねている。`actions.save()` は擬似キーを `input_bindings.json` へ書かない。
- 配布ゲームでも `assets/hardware.json` が pak に入る（`BuildGame` が assets をそのまま詰める）。DLL の追加は無い（setupapi はシステム DLL）。

### time（`time`）— 時間 API（v0.9.3+）
`:` ではなく `.` で呼ぶ。状態は Play 開始でリセットされる。

| メソッド | 戻り値 | 説明 |
|---|---|---|
| `.now()` | float | Play 開始からの経過秒（タイムスケール適用済み） |
| `.realtime()` | float | 実時間の経過秒（スケール非適用） |
| `.dt()` / `.realDt()` | float | 今フレームの dt（スケール済み / 実時間） |
| `.frame()` | int | フレームカウンタ |
| `.setScale(s)` / `.getScale()` | — / float | タイムスケール。0=ポーズ、0.5=スローモ、2=早送り |
| `.scale` | float（読み取り） | エディタの時間倍率（ツールバーの 0.1〜4x。dt・物理・アニメ・パーティクルへはエンジン側で掛け済み。`setScale` とは別で、最終的な dt は両方の積。配布ゲームでは 1） |
| `.after(sec, fn)` | id | sec 秒後に fn を1回実行（スケール済み時間で進む） |
| `.every(sec, fn)` | id | sec 秒ごとに fn を繰り返し実行 |
| `.cancel(id)` | — | `after` / `every` の解除 |

> `setScale` は **`OnUpdate` に渡る dt 自体に掛かる**ので、既存スクリプトは無改修でスローモ/ポーズに追従する（物理・パーティクルは対象外）。ポーズ中も UI 操作を続けたい処理は `time.realDt()` を使う。

```lua
time.setScale(0.3)                          -- スローモーション
time.after(2.0, function() boss:roar() end) -- 2秒後に1回
local id = time.every(1.0, spawnEnemy)      -- 毎秒スポーン
time.cancel(id)
```

> **所有者**: コンポーネントの中で呼んだ `time.after` / `time.every` / `task.spawn` / `events:on` は、そのコンポーネントのものになり、
> エンティティの削除・リロード・`.lua` の差し替え・Play 停止で自動解除される（無効の間はタイマーとタスクが進まない）。
> 消えても動かし続けたいときは `time.after(2, fn, { global = true })` / `events:on("x", fn, { global = true })` / `task.spawnGlobal(fn)`。
> `game.lua` から呼んだものは所有者なし（Play 停止まで残る）。コンポーネントの任意コールバック `OnDestroy(self)` は外れる直前に 1 回呼ばれる（アプリ終了では呼ばれない）。
> スクリプトのエラー位置は `components/Door.lua:12:` / `scripts/game.lua:7:` の形（旧 `[string "..."]` ではない）。

#### time.video — 共有ビデオ時計（決定論タイムライン）
ステージ全体に1本流れる"動画時間"。ギミックは `t = time.video.localTime(self)` を使って
**動きを t の純関数**で書く（サイン往復・パス移動など）。対象ごとのオフセットを ± するだけで
先送りも巻き戻しも正確に効く。エンティティのキーは self テーブル / 名前文字列 / 数値 id
（名前優先。同名エンティティは同一時計になる）。

| メソッド | 戻り値 | 説明 |
|---|---|---|
| `.start(duration, {skipCost=1.0}?)` | — | ビデオ開始（例: 10秒）。`skipCost` は skip 時の残り時間消費倍率（0=消費なし） |
| `.stop()` / `.active()` | — / bool | 停止 / 動作中か |
| `.now()` / `.duration()` | float | 動画時間 / 全長 |
| `.remaining()` | float | 残り時間（skip の消費込み。未 start なら `math.huge`） |
| `.finished()` | bool | 残り時間が尽きたか（ゲームオーバー判定） |
| `.skip(ent, ±sec)` | offset | **対象だけ**先送り / 巻き戻し。残り時間を `|sec| * skipCost` 自動消費 |
| `.localTime(ent)` | float | `now() + 対象のオフセット`。ギミックの t はこれ |
| `.setOffset(ent, off)` / `.getOffset(ent)` | — / float | オフセットの直接操作 |

```lua
-- ステージ側
time.video.start(10, { skipCost = 1.0 })     -- 10秒の動画。先送りすると制限時間が減る
if time.video.finished() then gameOver() end
ui:text(20, 20, ("残り %.1f"):format(time.video.remaining()))

-- ギミック側（動きは t の純関数で書く）
function OnUpdate(self, dt)
  local t = time.video.localTime(self)
  self.transform.position = Vec3.new(self.bx, self.by + math.sin(t) * 2, self.bz)
end

-- 矢が刺さったら
time.video.skip("SpikeWall", 1.0)            -- 1秒先送り（巻き戻しは -1.0）
```

#### 個別時計 — エンティティ単位の独立クロック
ビデオ時計と無関係に、オブジェクトごとに進む・止まる・スキップできる時計。初アクセスで t=0 から開始。

| メソッド | 説明 |
|---|---|
| `time.localTime(ent)` | 対象の経過秒 |
| `time.skipEntity(ent, ±sec)` | 対象の時計を ± |
| `time.scaleEntity(ent, s)` / `time.getEntityScale(ent)` | 対象だけスロー / 停止(0) / 逆再生(負) |
| `time.resetEntity(ent)` | 時計を破棄（次アクセスで t=0） |

#### charge — 押しっぱなしチャージ計測（弓を引く等）
| メソッド | 説明 |
|---|---|
| `charge.new(key, {max=2, rate=1, realtime=false}?)` | 生成。`key` は `"E"` 等のキー名。`realtime=true` でポーズ中も実時間で溜まる |
| `c:update()` | `OnUpdate` で毎フレーム呼ぶ |
| `c:charging()` / `c:value()` / `c:ratio()` | チャージ中か / 現在量 / 0..1（ゲージ表示用） |
| `c:released()` | **離した瞬間だけ**チャージ量を返す（それ以外は nil）。返すと 0 にリセット |

```lua
local c
function OnStart(self) c = charge.new("E", { max = 2.0 }) end
function OnUpdate(self, dt)
  c:update()
  if c:charging() then ui:rect(20, 60, 200 * c:ratio(), 12, 1, 0.8, 0.2, 1) end
  local v = c:released()
  if v then shootArrow(self, v * self.skipPerCharge) end  -- 引いた量でスキップ量が変わる
end
```

### debug（`debug`）— デバッグ描画（Play 中のエディタ。D5）
Lua 標準の `debug` ライブラリ（`getinfo` など）ではなく、描画専用の別物（標準のほうはサンドボックスで使えない）。
エディタで Play 中かつツールバーの「デバッグ描画」が ON のときだけ描く。**配布ゲーム・表示 OFF・Editor では何もしない**（呼んだままで安全。ゴールデンの絵は変わらない）。

| 関数 | 説明 |
|---|---|
| `debug.line(a, b, color?, sec?, depth?)` | 線分 |
| `debug.sphere(center, radius, color?, sec?, depth?)` | 球（3 つの大円） |
| `debug.box(center, half, rot?, color?, sec?, depth?)` | 箱の辺。`half` は各軸の半分の大きさ、`rot` はオイラー角（度） |
| `debug.arrow(from, to, color?, sec?, depth?)` | 矢印（鏃つき） |
| `debug.text(pos, msg, color?, sec?)` | ワールド位置の文字 |
| `debug.text2d(x, y, msg, color?, sec?)` | 画面の左上からの px に文字 |

- `color` は `{r,g,b}`（0..1。既定は黄）。`sec` は表示秒（省略・0 = 1 フレーム。ゲーム時間で数えるので一時停止中は消えず、時間倍率に従う）。
- `depth=true` で壁の裏に隠れる（既定は常に見える）。
- 上限は線 20000 本・文字 256 個。超えた分は捨てる。

```lua
debug.line(self.entity:position(), target, {1, 0, 0})            -- 1 フレームだけ赤い線
debug.sphere(pos, 2.0, {0, 1, 0}, 3.0)                           -- 3 秒間 緑の球
debug.text(pos, "hp=" .. hp, {1, 1, 1}, 0)
```

### Sequence（`Sequence`）— シーケンサー（`.dxseq`）の再生（v1.21+）
時間軸で作り込んだ演出（カメラワーク・カメラカット・Transform / プロパティのキー・ポスト・イベント）を Play 中に流す。**`.` で呼ぶ**。
シーケンスは `assets/sequences/<名前>.dxseq`。作る・編集するのはエディタのタイムライン、または AI の MCP `dx12_sequence`（`edit` / `eval` / `scrub`）。
**既定の時計は実時間**（`time.setScale` でスローモにしても台本は止まらない。`clock="game"` でゲーム時間にできる）。

| API | 説明 |
|---|---|
| `Sequence.play(name, opts?)` → `id` \| `nil, エラー文` | 再生開始。`opts`: `rate`（速度。負=逆再生）/ `loop`（`true` / `"loop"` / `"pingpong"`。省略=シーケンスの `meta.loop`、無ければ 1 回）/ `from`（開始位置・秒）/ `clock`（`"real"`=既定・`"game"`）/ `restoreOnEnd`（既定 true。終了時にタイムスケールとカットの選択を戻す）/ `delay`（開始までの待ち・秒）。同じシーケンスが再生中なら頭から入れ替える |
| `Sequence.stop(name?)` | 止める（省略か `"*"` で全部）。書いた `timeScale` は元へ戻す。**エンティティの値は戻さない**（演出の結果を残す。Stop でシーンごと復元される） |
| `Sequence.pause(name)` / `Sequence.resume(name)` | 一時停止 / 再開 |
| `Sequence.seek(name, sec)` | 再生位置を秒で移す（**イベントは発火しない**） |
| `Sequence.isPlaying(name)` / `Sequence.duration(name)` / `Sequence.time(name)` | 再生中か / 長さ(秒。無ければ nil) / 再生位置(秒。再生中でなければ nil) |

- イベントトラック（`emit` / `lua` / `log` / `loadScene`）は**前進で 1 回だけ**発火する。`emit` は `events` バスへ（`events:on("boom", fn)` で受ける）、`lua` は名前のグローバル関数（`"Mod.fn"` も可）を引数つきで呼ぶ。
- 終わると `events` に `"<name>:done"`（`data.value = 1`）が飛ぶ。`events:emit("<name>:play")` / `("<name>:stop")` でも操作できる（旧 `dx12_sequence_author` が生成した Lua と同じ名前）。
- **物理との競合**: 動的な剛体（`RigidBody.motionType = Dynamic`）と `CharacterController` の `Transform` は書かない（物理が上書きするため。警告がログに出る）。動かしたいならキネマティックにするか、物理を持たないエンティティをバインドする。静的な剛体は見た目だけ動く（当たり判定は動かない）。
- ポスト / DoF / カメラの揺れ / アクティブカメラの選択（カット）は**シーンを書き換えず描画時にだけ上書き**する（`isActive` も変わらない）。
- シーンの自動再生: シーン JSON の `sequencePlayers`（MCP `dx12_sequence {op:"autoplay"}`）に並べたシーケンスは Play 開始時に再生される。

```lua
function OnStart()
  events:on("boom", function(d) fx:burst{ x=0, y=1, z=0, count=60 } end)   -- シーケンスのイベントトラックから飛んでくる
  Sequence.play("Intro", { loop = false })
  events:on("Intro:done", function() goToScene("scenes/level1.json") end)
end
```

### ui（`ui`）— 即時モード UI（簡易/デバッグ用）
`OnUpdate` 内で毎フレーム呼ぶと描画される（Play 中のみ）。座標指定で毎フレーム呼ぶだけの簡易 API。
恒常的な画面（タイトルメニュー・HUD 一式）を組むなら次項の「ゲーム内UI（コンポーネント方式）」を推奨。

| メソッド | 戻り値 | 説明 |
|---|---|---|
| `:text(x, y, text, size?=24, r?, g?, b?, a?)` | — | テキスト描画 |
| `:button(x, y, w, h, label)` | bool | ボタン（押下で true） |
| `:image(x, y, w, h, path)` | — | 画像描画 |
| `:rect(x, y, w, h, r?, g?, b?, a?, rounding?)` | — | 塗りつぶし矩形（バー/背景） |

### ゲーム内UI（コンポーネント方式・retained-mode）
Unity uGUI / Godot Control 相当の retained-mode UI。UI要素は **ECSコンポーネント**としてシーンに置き、
エディタで編集・シーン JSON に保存する（Hierarchy 右クリック→「作成」→「UI（ゲーム内UI）」で Canvas/Image/Text/Button を配置）。
レイアウトは**アンカー＋ピボット**で解像度追従し、描画は既存の即時 `ui:*` と同じ全画面オーバーレイに統合される
（retained UI が奥、即時 `ui:*` が手前）。表示条件は同じく **Play中 / ゲームモードのみ**（エディタ編集中の WYSIWYG プレビューは無し）。

| コンポーネント | 主なフィールド | 説明 |
|---|---|---|
| `UICanvas` | `refWidth/refHeight`(既定1920x1080), `scaleMode`(0=ScaleToFit 1=ConstantPixel 2=StretchToFill), `sortOrder`, `visible` | UIツリーのルート。`ScaleToFit`=等比縮放+レターボックス、`ConstantPixel`=左上原点の実ピクセル、`StretchToFill`=縦横個別倍率で余白なし |
| `UIRect` | `anchorMin/Max`, `pivot`, `offsetMin/Max`, `visible`, `rotation`(度), `skewX`(度), `clipChildren` | レイアウト矩形（RectTransform相当）。全UI要素に必須。`rotation/skewX` はレイアウト解決後にピボット回りへ掛かる**視覚変換**（子孫も一緒に回る。斜め配置パネル/平行四辺形バナー用。回転中はエディタのリサイズハンドル非表示=数値編集。`UIScrollView` ノード自身では無視）。`clipChildren=true` で子ツリーを自矩形で**マスク**（ワイプ公開/マーキー。ScrollView 同様このノード自身の回転は無効） |
| `UIImage` | `texturePath`(空=単色), `color`, `shape`(0=矩形 1=楕円 2=リング 3=ダイヤ 4=六角形 5=三角形)+`ringThickness`, `uvMin/Max`(1超え=タイル), `uvScroll`(uv/秒), `animFrames`+`animFps=8`+`animCols`+`animRow`+`animRows`+`animMode`(連番アニメ), `sliceBorder`(px 左上右下, 9-slice), `cornerRadius`, `raycastBlock`(既定true), `fillAmount`(0..1 既定1), `fillDir`(0=左 1=右 2=下 3=上から 4=放射時計回り 5=放射反時計回り)+`fillOrigin`(開始角度), `segments`+`segmentGap/Color`(分割ゲージ), `gradientDir`(0=なし 1=横 2=縦 3=斜め 4=放射)+`gradientColor2`+`gradientScrollSpeed`(周回/秒。0=静的), `outlineWidth`+`outlineColor`+`outlineStyle`(0=実線 1=破線 2=コーナーブラケット)+`outlineDash`, `shadowColor`(α0=無効)+`shadowOffset`+`shadowSoftness` | 画像/単色。`shape≠0` は**形状描画**＝テクスチャを形で切り抜く（丸アイコン/バフ枠/スキルノード。角丸/9-slice 無視。リングは単色専用の帯円=円形ゲージ）。放射 fill はクールダウン円（矩形にも効く。リングの fill は常に円弧）。`segments` はスタミナ/弾数のチャンクゲージ（矩形+線形fill専用）。`uvMax>1`+`uvScroll` で**流れるタイルパターン**（警告帯/ストライプ。9-sliceでは無効）。グラデは全描画形態に掛かる（`gradientColor2` のαは無視）。`gradientScrollSpeed≠0` で光帯がグラデ方向へ流れる（ガチャの光沢流し）。ブラケット枠は SF/照準 HUD の四隅鉤括弧。影は形状近似のドロップシャドウ。`animFrames>0` で**連番アニメ**（テクスチャを `animCols` x N グリッドとみなしてコマ送り＝爆発/回復/アイコンのループ演出。`animMode` 0=ループ 1=単発（最終フレームで停止） 2=往復。エディタ中もプレビュー再生。有効中は `uvMin/uvMax` と `uvScroll` を無視、9-slice と `shape≠0` では無効） |
| `UIText` | `text`, `fontSize`, `color`, `alignH/V`(0=左/上 1=中央 2=右/下), `wrap`, `outlineWidth`+`outlineColor`(縁取り), `shadowColor`(α0=無効)+`shadowOffset`(影), `fontPath`(assets相対 .ttf/.otf。空=既定Yu Gothic), `typewriterSpeed`(文字/秒。0=無効), `letterSpacing`(px 字間), `charAnim`(0=なし 1=ウェーブ 2=ジッター 3=レインボー)+`charAnimAmount/Speed`, `gradientDir`(0=なし 1=横 2=縦)+`gradientColor2`, `rich` | テキスト。クリックは遮らない。縁取り/影はゲームUIの可読性の要。`typewriterSpeed>0` で Play 中に1文字ずつ表示（UTF-8 単位。`setUiText` で先頭から再生し直し。整列は全文サイズ固定）。`letterSpacing`/`charAnim` は 1 文字ずつ描く per-glyph モード（**wrap とは非両立**=wrap優先）。テキストグラデは本体のみ（縁取り/影には掛からない。金色タイトル等）。`rich=true` で**インラインタグ**をスパン装飾として解釈: `[c=RRGGBB]色[/c]` / `[wave]..[/wave]` / `[shake]..[/shake]` / `[rainbow]..[/rainbow]`（入れ子なし・閉じ忘れは文末まで・不正/未知のタグはそのまま表示。アニメの振幅/速度は `charAnimAmount/Speed` を流用。整列/タイプライターの文字数はタグ除去後） |
| `UIButton` | `onClickEvent`, `normalColor/hoverColor/pressedColor`, `interactable`, `hoverSound`/`clickSound`(assets相対 wav) | 同一エンティティの `UIImage` を状態色でティント。release-inside でクリック確定。要素が重なった場合は**最前面だけ**が反応（子要素がクリックを吸っても親ボタンへバブリング）。`hoverSound` はカーソル/フォーカスが乗った瞬間、`clickSound` はクリック確定時に1回鳴る（空=鳴らさない） |
| `UISlider` | `value`(実値), `minValue=0`/`maxValue=1`, `step`(0=連続), `onChangeEvent`, `trackColor/fillColor/knobColor`, `interactable` | UIRect 全体が操作域。トラック+塗り+つまみを**自前描画**（UIImage 不要）。ドラッグで `value` が変わったフレームだけ `onChangeEvent` を emit（`data.value`=実値）。Lua: `getUiSlider/setUiSlider` |
| `UIToggle` | `isOn`, `onChangeEvent`, `boxColor`, `checkColor`, `interactable` | チェックボックス。UIRect 全体が箱＝クリック域。release-inside で `isOn` 反転＋`onChangeEvent`（`data.value`=1/0）。ラベルは子の `UIText` で添える。Lua: `getUiToggle/setUiToggle` |
| `UIScrollView` | `vertical=true`/`horizontal=false`, `scrollX/scrollY`(px), `wheelSpeed=48`, `showBar=true`+`barColor`, `dragScroll=true`, `flickDecay=4`(/秒。0=慣性なし) | 自分の UIRect がビューポート＝子ツリーのクリップ枠。コンテンツ量は子矩形の合併から毎フレーム自動計測し 0..(コンテンツ−ビュー) にクランプ。ホイール＋**ドラッグ/フリック(慣性)スクロール**（スクリーン6px超で確定＝進行中のボタン押下/スライダードラッグはキャンセル＝リスト内ボタンの誤発火なし）。はみ出た子はクリックも効かない |
| `UIAnimator` | `showAnim=1`, `showDuration=0.35`, `showDelay=0`, `showEasing=2`, `slideOffset=80`(px), `hoverScale=1.05`/`pressScale=0.95`/`hoverSpeed=14`, `loopAnim=0`, `loopSpeed=1`(Hz), `loopAmount=8` | Play/ゲームモード中のみ再生。効果（移動/拡縮/アルファ/回転）は自分と子孫にまとめて掛かる。**出現** `showAnim`: 0=なし 1=フェード 2=ポップ 3=左から 4=右から 5=上から 6=下から 7=スピン 8=バウンド落下 9=フリップ(縦つぶれ) 10=シェイク入場 11=横フリップ(扉/カード)。**イージング** `showEasing`: 0=リニア 1=イン 2=アウト 3=イン/アウト 4=バック 5=バウンス 6=弾性 7=エクスポ 8=インバック(溜め) 9=イン/アウトバック 10=クイント 11=サイン。**ホバー/押下**は同一エンティティに `UIButton` がある時のみ。**ループ** `loopAnim`: 0=なし 1=浮遊(px) 2=パルス(割合) 3=点滅(割合) 4=スピン(`loopSpeed`=回転/秒) 5=スウィング(±度)。Lua: `showUi/hideUi` |
| `UILayout` | `mode`(0=VBox 1=HBox 2=Grid), `cellW/cellH`(px。VBoxのcellW=0/HBoxのcellH=0は内側いっぱい), `spacing`, `padding`(左上右下px), `gridCols` | **自動レイアウトコンテナ**。直下の子（UIRect持ち）へセル矩形を順番に配る＝手動 offset 計算なしでメニュー列/ツールバー/インベントリ。子はセル内でアンカー解決（全面ストレッチ=セルいっぱい）。スクロールリストは `UIScrollView` の子コンテンツノードに付ける |

アンカー解決式（`UIRect`、親矩形基準・実ピクセル）:
```
rectMin = parentMin + parentSize * anchorMin + offsetMin
rectMax = parentMin + parentSize * anchorMax + offsetMax
```
アンカー一致（例: 中央固定）なら offset は「中心位置 ± 半サイズ」相当（Inspector 上は位置/サイズ(px)で編集）。
アンカーを引き伸ばす（例: 横ストレッチ）なら offset は左右の余白(px)になる。Inspector の**アンカープリセット**
（9方位＋ストレッチ＋全面）は選択時に見た目の位置を保ったまま anchor/offset を再計算する。

**Lua からの操作**（値の書き換えのみ。ツリー構造はエディタで組む）: `scene:setUiText/getUiText/setUiTypewriter/isUiTypewriterDone/setUiColor/setUiVisible/setUiTexture/setUiUvScroll/setUiAnim/setUiAnimMode/restartUiAnim/isUiAnimDone/setUiFill/getUiFill/setUiRotation/getUiRotation/getUiSlider/setUiSlider/getUiToggle/setUiToggle/getUiScroll/setUiScroll`（§3 Scene 参照）。定番演出は `uifx.*`（§5 prelude 参照）。

**回転/装飾の既知の制限**: ①回転/スキューしたパネルの**中に** `UIScrollView`/`clipChildren` を置くのは非対応（クリップ位置がずれる。逆=スクロールビュー内の回転要素は OK）②`gradientColor2` のアルファは無視される ③回転+角丸+部分 fill の併用はゲージの切り口も丸くなる ④テクスチャ付き形状（shape≠0）/放射 fill の縁は AA なし（縁取りを付けると綺麗）⑤放射 fill と 9-slice は非両立（平板扱い）⑥破線/ブラケット枠は矩形専用・角丸無視⑦`UIText.rich` は wrap とは非両立（wrap 優先でタグは素通し表示）・テキストグラデ（`gradientDir`）は rich では無効（頂点シェードがスパン色を潰すため）。

**ゲームパッド/キーボードのフォーカスナビゲーション**（設定不要で常時有効）:
矢印キー / D-pad / 左スティックでフォーカス移動（位置ベースの空間ナビ）、Enter / Space / A ボタンで決定
（押しで押下表示、離しで確定 = マウスと同じ手触り）。フォーカス中のウィジェットには青いフォーカスリングが出る。
フォーカス中の **UISlider は左右で値変更**（`step` 未設定なら範囲の 1/20 刻み、ホールドでリピート）。
マウスクリックでもフォーカスは移るので併用可。ボタンの `hoverSound` はフォーカス到達時にも鳴る。

**ボタンのクリックを受ける**: 追加 API は無く既存の `events` で受ける。`UIButton.onClickEvent` に設定した名前で、
release-inside 確定の**次フレーム**（`OnUpdate` より前）に `events:emit` 相当で発火する。data は `{source=エンティティID}`（他キー無し）。
```lua
function OnStart(self)
    events:on("start_clicked", function(data)
        -- data.source にボタンのエンティティID(entt raw id)
        goToScene("assets/scenes/game.json")
    end)
end
```

### post / ssao — ポストプロセス・SSAO（`.` で呼ぶ）
項目数が 90 近いので個別バインドはせず、**文字列キー**で読み書きする。名前は MCP の
`dx12_get_post_process` / `dx12_set_post_process` と同一（名前表は `src/renderer/PostProcessSettings.h` に 1 つだけ）。

| 関数 | 戻り値 | 説明 |
|---|---|---|
| `post.get(name)` | value \| nil | 1 項目を読む（不明名は nil） |
| `post.set(name, value)` | bool | 1 項目を書く（不明名/型違いは false + 警告ログ） |
| `post.setMany{...}` | int | まとめて設定。適用できた個数を返す |
| `post.names()` | table | 使える項目名の一覧（**分からなくなったらこれを見る**） |
| `ssao.get/set/setMany/names` | 同上 | `enabled` / `radius` / `bias` / `intensity` / `power` / `sampleCount` / `blur` |

```lua
post.setMany{ bloomOn = true, bloom = 0.8, vignetteOn = true, vignette = 0.35 }
Post.exposure = 1.4          -- 糖衣（メタテーブル経由。Tween の対象にもできる）
ssao.set("enabled", true)
```
Play 中に変えた値は **Stop でシーン JSON ごと巻き戻る**ので、エディタで作った絵は壊れない。

**エフェクトごとの詳細パラメータ**（「効果 1 個につきスライダー 1 本」では絵が作れなかったものを分解した分。
`post.names()` にも出るし、MCP の `dx12_set_post_process` でも同じ名前で使える）:

| エフェクト | 追加された項目 | 意味 |
|---|---|---|
| レンズ歪み / 魚眼 | `lensMode` | 0=バレル(多項式) / 1=魚眼(等距離射影) / 2=魚眼(等立体角射影) |
| | `lensK2` / `lensZoom` | 2 次の歪み係数（バレルのみ）/ 拡大補正 |
| | `lensCircular` | 縦横比を補正して**円形に**歪ませる（既定 true。false=旧来の UV 空間） |
| | `lensEdge` | はみ出した所 0=端を伸ばす / 1=黒 / 2=鏡映（既定 1） |
| | `lensChroma` | 倍率色収差（歪みに比例して RGB がずれる） |
| ビネット | `vignetteRadius` / `vignetteSoftness` | 減光の開始半径（中心0・四隅1）/ 境界のぼけ幅 |
| | `vignetteRoundness` / `vignetteColor` | 1=真円 / 0=画面比の楕円、減光先の色 |
| CRT 走査線 | `scanCount` / `scanCurve` | 走査線の本数 / 画面湾曲（0 で平面） |
| 色収差 | `chromaMode` | 0=放射 / 1=水平 / 2=垂直 |
| グレイン | `grainSize` / `grainColored` | 粒の大きさ(px) / カラーノイズにするか |
| 放射ブラー | `radialSamples` / `radialCenterX` / `radialCenterY` | タップ数 / 中心 |
| グリッチ | `glitchBlocks` / `glitchSpeed` / `glitchColor` | 横帯の本数 / 差し替わる速さ / RGB 分離量 |
| 輪郭線 | `outlineThickness` / `outlineThreshold` | 線の太さ(px) / これ未満の勾配は線にしない |
| | `outlineOnly` / `outlineBg` | 絵を捨てて線画だけ描く / そのときの下地色 |

エディタ側は「Post Process」窓 1 枚で完結する（チェックを入れるとその場にパラメータが出る）。
上部の**見た目プリセット**（シネマ / レトロ CRT / 8bit ドット / 魚眼レンズ / 水中 / ホラー /
白黒フィルム / セピア写真 / 線画コミック / ドリーム / 暗視ゴーグル / グリッチ）は
`src/editor/PostPresets.h` の 1 箇所に定義してある。プリセットは**置き換え**で、
露出 / DoF / ブルーム品質などシーン側の設定は保持される。

### ライティング演出（`Lighting` / `Tween` / `Flicker`）
「プロパティは素直に読み書き」「時間変化は汎用 Tween 1 本」「明滅は lightstyle 文字列」の 3 本柱。
実体は prelude（純 Lua）で、既存の毎フレームフック（`__time_tick`）にぶら下がって動く
＝`time.setScale(0)` で演出も一緒に止まり、**Play 開始で全部クリア**される。

#### Tween — 汎用プロパティ補間
```lua
Tween(target, prop, to, duration, opts?) -> id
```
`target` は Lua テーブルでも usertype（`Light` / `Transform` / `Post`）でも可。`prop` は文字列。
**数値**と**3 要素（色/ベクトル）**の両方を補間する（`to` は `Vec3.new(r,g,b)` でも `{r,g,b}` でも可）。

| opts | 既定 | 説明 |
|---|---|---|
| `ease` | `"outQuad"` | `linear` / `inQuad` / `outQuad` / `inOutQuad` / `inCubic` / `outCubic` / `inOutSine` / `outBack` / `outBounce` |
| `delay` | 0 | 開始を遅らせる秒数 |
| `loop` | なし | `true`=無限、数値=総再生回数 |
| `pingpong` | false | 終点まで行ったら逆再生で戻る（`loop` と併用で往復し続ける） |
| `onComplete` | なし | 完了時に 1 回呼ばれる関数 |

`stopTween(id)` で個別停止、`Anim.clear()` で全停止。
> `self.transform` を直接 tween するときは、対象エンティティが**補間中に消えない**こと（生ポインタを掴むため）。
> エンティティごと消える可能性があるなら `onComplete` ではなく毎フレーム自前で書くか、先に `stopTween` する。

#### Flicker — Quake 由来の lightstyle 明滅
```lua
Flicker(light, style?, hz?) -> light      -- style: プリセット名 or 生の lightstyle 文字列
stopFlicker(light)                        -- 止めて元の明るさへ戻す
```
1 文字 = 1/10 秒（`hz` で変更可）、`'a'`=消灯 / `'m'`=等倍 / `'z'`≒2.08 倍。
ロウソクも蛍光灯も故障灯も、この**文字列 1 本**で書ける。1 ライトにつき 1 つ（掛け直しは上書き、基準の明るさは保持）。

`LIGHT_STYLES`: `normal` / `candle` / `fluorescent` / `broken` / `pulse` / `storm` / `strobe` / `slowStrobe` / `gentle`

#### Lighting — 時間帯と定番演出
| 関数 | 説明 |
|---|---|
| `Lighting.setTimeOfDay(hour)` | 0..24 で太陽（最初の `DirectionalLight`）の**向き / 色 / 強度 / 環境光**を即反映 |
| `Lighting.timeOfDay()` | 現在の時刻 |
| `Lighting.tweenTimeOfDay(hour, dur?, opts?)` | 時刻を補間（既定は最短方向。`opts.forward=true` で必ず前進）。中身は `Tween` |
| `Lighting.sample(hour)` | `dx,dy,dz, r,g,b, intensity, ambient` を返すだけ（カーブを自前で使いたいとき） |
| `Lighting.sun()` | `scene:sun()` の別名 |
| `Lighting.lightningFlash{...}` | 雷の閃光。`{power=6, color={r,g,b}, times=2, gap=0.09, dur=0.06}` |
| `Lighting.fadeToBlack(sec?, onDone?)` / `fadeFromBlack(sec?, onDone?)` | 露出で暗転 / 復帰（全ライトを触らないので確実＆安い） |
| `Lighting.pulse(light, hz?, min?, max?)` | `min..max` を往復（呼吸 / 鼓動 / 魔法陣）。`pingpong+loop` の Tween |
| `Lighting.tweenColor(light, r,g,b, dur?, opts?)` | 色をなめらかに変える |
| `Lighting.tweenIntensity(light, v, dur?, opts?)` | 明るさをなめらかに変える |
| `findLight(nameOrEntityOrSelf)` | 名前 / Entity / self からライトを引く近道（無ければ nil） |

作風を変えるノブ（テーブルを書き換えるだけ）:
`Lighting.dayColor` / `duskColor` / `nightColor` / `dayIntensity` / `nightIntensity` /
`dayAmbient` / `nightAmbient` / `duskAmbient`
（日の出・日の入り＝6時/18時では強度 0・環境光 `duskAmbient` に揃えてあるので、昼夜が切り替わる瞬間に絵が飛ばない）

```lua
-- ロウソクの炎
local candle = findLight("Candle")
candle.intensity = 3
Flicker(candle, "candle")

-- 朝 → 夜を 20 秒かけて
Lighting.setTimeOfDay(6)
Lighting.tweenTimeOfDay(22, 20, { onComplete = function() Lighting.lightningFlash() end })

-- 警告灯が赤くゆっくり脈打つ
local alarm = findLight("Alarm")
Lighting.tweenColor(alarm, 1, 0.1, 0.1, 0.4)
Lighting.pulse(alarm, 0.8, 0.5, 4.0)
```

---

## 4. グローバル関数・定数

### ユーティリティ / 永続ストレージ
| 関数 | 説明 |
|---|---|
| `log(...)` | ログ出力（任意個・任意型の引数を `tostring` でタブ区切り連結、`[Lua]` 接頭辞、Info） |
| `logWarn(...)` | 同上（Warn = コンソールで黄色） |
| `logError(...)` | 同上（Error = コンソールで赤） |
| `print(...)` | `log` と同じ経路に出る（素の `print` はどこにも出ないため差し替え済み） |
| `saveNum(key, v)` | シーンをまたいで残る数値ストア（スコア受け渡し等） |
| `loadNum(key, def?)` | 値を取得（無ければ def or 0） |

### game — シーンをまたぐ状態とセーブスロット（`.` で呼ぶ）
| API | 説明 |
|---|---|
| `game.state` | シーンを切り替えても残る Lua テーブル。Play 開始で空、Stop で捨てる。数値・文字列・真偽・入れ子のテーブルだけ入れられる（`Vec3` も可）。関数・Entity・循環参照は保存・シーン切替の時点で名指しのエラー（`game.state.a.b: function`） |
| `game.saveState(slot)` → `ok, err` | `game.state` を `gamestate/<slot>.json` へ保存。JSON（`version` 付き）で、一時ファイルへ書いてから置き換えるので途中で落ちても壊れない |
| `game.loadState(slot)` → `ok, err` | 読んで `game.state` を差し替える。壊れたファイル・知らない版・無いスロットは `false` と理由 |
| `game.hasState(slot)` / `game.deleteState(slot)` | 有無 / 削除（→ bool） |

スロット名は英数字と `_` `-` の 1〜64 文字。保存先は `settings.json` と同じ場所の `gamestate/`（エディタ: プロジェクト直下、配布ゲーム: exe の隣）。`savePersist`（数値 1 個）はそのまま残る。
`loadState` は `game.state` を別のテーブルに差し替えるので、`local s = game.state` を長く持たず、使うたびに `game.state` を引く。MCP は `game_state`（get / set / list_slots）。

> `log`/`logWarn`/`logError`/`print` の出力、および Lua の実行時エラー（load/OnStart/OnUpdate）は全てエディタの **コンソールパネル**（アセットブラウザ隣タブ）に集約される。重大度フィルタ（情報/警告/エラー、既定は警告+エラーのみ）・テキスト検索・同一メッセージ折りたたみ・自動スクロール・Play時クリア・新着エラーで自動前面化・行クリックで詳細ペインを備え、下部の入力欄から Lua を1行その場で実行できる（`scene`/`fx`/`camera` 等そのままアクセス可）。

### シーン遷移
| 関数 | 説明 |
|---|---|
| `loadScene(rel, opts?)` | シーンを即切替。`opts` はロード画面の上書き（下の「ロード画面」参照） |
| `nextScene()` | SceneFlow の次シーンへ |
| `quit()` | ゲーム終了 |
| `fadeToScene(rel, dur?=1.0, opts?)` | フェード切替（型は常に暗転） |
| `sceneTransition(rel, dur?, opts?)` | **エディタで選んだ既定プリセット**で切替。秒を省くとプリセットの秒 |
| `transitionToScene(rel, typeOrId, dur?, opts?)` | トランジション切替。第 2 引数は**プリセット ID の文字列**か型番号 |
| `preloadScene(rel)` | シーンが参照するテクスチャ/モデルをキャッシュへ先読み（切替はしない）。タイトル等で次シーンを先読みしておくと遷移時のカクつきが消える。**同期**（読み終わるまで戻らない） |
| `preloadSceneAsync(rel)` | 上の**非同期版**。1 フレーム 10ms ずつしか読まないので、読んでいる間も `OnUpdate` と描画が回る。ロード画面はこちらを使う。毎フレーム呼んでも安全 |
| `scenePreloadProgress()` | `preloadSceneAsync` の進み具合 `0..1`。未要求 / 読み終わりは `1` |
| `scenePreloadCurrent()` | いま読んでいるアセットの assets 相対パス（読んでいなければ `""`） |

#### ロード画面（エンジンの重ね窓）

シーン切替が **150ms 以上**かかるときだけ、ゲーム窓の上にロード画面（既定は計器盤のゲージ）が出る。メインスレッドが重い処理で止まっても、
専用スレッドが描くので動き続ける。150ms 未満で終わる切替では一度も出ない。設定はプロジェクトの `assets/loading.json`
（エディタの「プロジェクト設定 > ロード画面」）。`loadScene` / `fadeToScene` / `sceneTransition` / `transitionToScene` の**末尾に表**を渡すと、その 1 回だけ上書きできる。

| キー | 型 | 意味 |
|---|---|---|
| `loading` | 文字列 | `"gauge"` / `"keyart"` / `"minimal"` / `"custom"` |
| `image` | 文字列 | 背景の絵 1 枚（assets 相対。`..`・絶対パスは拒否）。`loading` を省くと `keyart` |
| `transition` | 番号 0..27 または名前 | 閉じる遷移（`fadeToScene` 等の型より優先） |
| `tips` | 文字列または配列 | ヒント |
| `caption` | 文字列 | 文言 |
| `minShow` | ミリ秒 | 最短表示時間 |

未知のキー・不正な値は警告ログを出して無視する（切替は失敗しない）。`dur` を省いて表だけ渡すときは `fadeToScene(rel, nil, {image="ui/ch2.png"})` と `nil` を置く。
`loadScene("scenes/ch2.json", { loading = "keyart", image = "ui/chapter2.png", tips = {"…", "…"} })`

#### 非同期先読み（ロード画面の作り方）
`preloadScene` は**読み終わるまで戻ってこない**。参照アセットが多いシーンでは十数秒メッセージポンプが
止まり、その間に描いた絵は 1 枚も画面に出ない ＝ 遊ぶ側には「前の絵のまま固まった」＝ハングに見える
（Windows も「応答していません」を出す）。ロード画面から呼ぶなら必ず `preloadSceneAsync` を使う。

```lua
local NEXT = "scenes/stage1.json"

function OnUpdate(self, dt)
    ui:rect(0, 0, SCREEN_W, SCREEN_H, 0, 0, 0, 1, 0)   -- ★先に 1 枚描いてから読み始める

    self.f = (self.f or 0) + 1
    if self.f >= 2 then preloadSceneAsync(NEXT) end    -- 毎フレーム呼んでよい

    local p = (self.f >= 2) and scenePreloadProgress() or 0.0
    ui:rect(100, 500, 400 * p, 3, 1, 1, 1, 1, 0)       -- 実測の進捗で帯が動く

    if p >= 1.0 then transitionToScene(NEXT, "curtain", 1.8) end
end
```

エンジン側は「要求された次のフレームまで何もしない → 参照アセットを走査 → BC 圧縮だけワーカーへ
逃がす → 予算ぶんずつキャッシュへ載せる」の 4 段で進む。最初の 2 段が別フレームなのは、
**重い処理の前にゲーム側が必ず 1 枚描いて出せるようにする**ため。

#### トランジションのプリセット（28 種類）
エディタの **ツール >「トランジション」窓** でサムネイルから 1 つ選ぶ
（Scene Flow 窓の「演出を選ぶ / プレビュー…」からも開く）。
選んだ結果は `settings.json`（`scene_transition_type` / `scene_transition_dur`）に入り、
**ビルドしたゲームにも同梱される**。型を指定しない経路——Lua の `sceneTransition(rel)` と
Trigger の `FadeToScene` アクション——がこの既定を使う。

トランジション窓は**編集中のシーンではなく専用の架空ゲーム画面 2 枚**
（昼のフィールド → 夜のダンジョン）で再生する。遷移の中間点でその 2 枚が入れ替わるので、
幕の形と「隠れている間にシーンが差し替わる」様子の両方が確認できる。
再生 / 一時停止・ループ・再生速度（0.15〜2.0 倍）・コマ送りスクラブ付き。

| ID | 型番号 | 名前 | 既定秒 | 見た目 |
|---|---|---|---|---|
| `fade` | 0 | 暗転 | 1.0 | 画面が黒く沈んで戻る。どのジャンルでも外さない |
| `wipe` | 1 | 横ワイプ | 1.0 | 左から右へ拭き取る。軽快でテンポの速いゲーム向け |
| `iris` | 2 | アイリス | 1.0 | 四隅から円で閉じる。レトロ・アドベンチャーの定番 |
| `wipe_v` | 3 | 縦ワイプ | 1.0 | 上から下へ拭き取る。章立て・見出しの切り替えに |
| `seek` | 4 | シークバー早送り | 1.2 | 動画プレイヤー風。光るプレイヘッドが左→右へ2回掃き、画面下のシークバーが遷移全体の進行と同期して伸びる |
| `flash` | 5 | ホワイトアウト | 1.0 | 白く飛ばす。閃光・回想の入り・場面の飛躍に |
| `blinds` | 6 | ブラインド | 1.0 | 横帯が同時に閉じる。機械的・SF・ハッキング演出に |
| `clock` | 7 | 時計ワイプ | 1.2 | 12時から時計回りに扇が回る。時間・ターン制のモチーフに |
| `diamond` | 8 | 菱形 | 1.0 | アイリスの角ばった版。カード・パズル系の硬い印象に |
| `wipe_diag` | 9 | 斜めワイプ | 1.0 | 左上から右下へ斜めに拭く。スポーツ・レース系の勢いに |
| `curtain` | 10 | カーテン | 1.0 | 左右の幕が中央で合わさる。舞台・ステージ制・幕間に |
| `slide` | 11 | スライド | 1.0 | 一枚板が右から入り、そのまま左へ抜ける。メニュー・章送りに |
| `blinds_v` | 12 | 縦ブラインド | 1.0 | 縦帯が同時に閉じる。横スクロール・格ゲーの場面切替に |
| `star` | 13 | 星アイリス | 1.0 | 5 芒星が閉じる。ステージクリア・ごほうびの場面に |
| `plus` | 14 | 十字アイリス | 1.0 | 十字に閉じる。医療・回復・セーブポイントのモチーフに |
| `heart` | 15 | ハートアイリス | 1.0 | ハートが閉じる。恋愛・カジュアル・かわいい系に |
| `dissolve` | 16 | ディゾルブ | 1.0 | ノイズの粒がまばらに沈む。霧・砂・記憶が薄れる場面に |
| `mosaic` | 17 | モザイク | 1.0 | 四角いブロックがランダムに埋まる。レトロ・ドット絵の定番 |
| `melt` | 18 | メルト | 1.3 | 縦の列がばらばらの速さで垂れ落ちる。ホラー・レトロ FPS の融解 |
| `shatter` | 19 | ガラス割れ | 1.2 | 三角の破片が順に現れ、ひびが青白く走る。被弾・敗北・急転に |
| `glitch` | 20 | グリッチ | 1.0 | 走査帯がずれて色収差が出る。サイバー・電脳・システム異常に |
| `hex` | 21 | ハニカム | 1.1 | 六角形のセルが中心から広がる。SF・戦術・シールド展開の演出に |
| `checker` | 22 | チェッカー | 1.1 | 市松のマスが 2 段階で埋まる。ボード・パズル・レトロ UI に |
| `spiral` | 23 | 渦巻き | 1.2 | 中心から渦を巻いて飲み込む。ワープ・異空間への入り口に |
| `ripple` | 24 | 波紋 | 1.1 | 中心から波紋が広がり、縁が青く光る。水・魔法・詠唱の場面に |
| `flood` | 25 | 水没 | 1.2 | 下から水位が上がり、水面が波打つ。水中・沈没・潜行の入りに |
| `burn` | 26 | フィルムバーン | 1.2 | オレンジの焼け縁がフィルムを食う。回想・破棄・記録の終わりに |
| `rush` | 27 | 集中線 | 1.0 | 白い集中線が中心へ収束しながら閉じる。アニメ風の必殺技・戦闘突入に |

```lua
sceneTransition("scenes/level2.json")               -- エディタで選んだ演出
transitionToScene("scenes/boss.json", "shatter")    -- この呼び出しだけガラス割れ（1.2秒）
transitionToScene("scenes/boss.json", "iris", 1.5)  -- 秒も指定する
```

> **既定秒は 1.0 が下限の目安**。0.6 秒台だと「切り替わった」と気づく前に終わり、
> 星・渦・ガラス割れのような形のある演出はまったく読み取れない。
> 型番号（0〜27）は `settings.json` とシーン JSON に出る保存値なので値を動かさない
> （新しい型は必ず末尾へ足す）。Lua からは覚えなくていい ID 文字列を推奨。
> 未知の ID は警告を出して既定プリセットへ倒す。
>
> 演出の実体は `shaders/post/TransitionCurtain.hlsli` の `TransitionCurtain()` **ただ 1 箇所**。
> 実機（`Transition.hlsl`）もエディタのプレビュー窓とサムネイル（`TransitionPreview.hlsl`）も
> この同じ関数を呼ぶので、C++ 側に形の写しは無い＝「サムネイルと実物が違う」は起きない。
> プリセットの表は `src/renderer/TransitionPresets.h`、窓は
> `src/editor/panels/TransitionPreviewPanel.cpp`。型を足すときに触るのは
> 「`SceneTransition.h` の enum」「`TransitionCurtain.hlsli` の分岐」「`TransitionPresets.h` の表」の 3 つだけ。

### ゲーム内 UI フォーカスナビ
| 関数 | 説明 |
|---|---|
| `setUiFocus(entityOrId)` | フォーカスナビ（矢印/D-pad/左スティック + Enter/Space/A）の初期フォーカスを与える。メニュー表示時に既定ボタンへ当てるとパッド/キーボードで即操作できる。非フォーカサブル指定は無視される |

### キーコード定数（`input:isKeyDown(...)` に渡す）
- `KEY_W` `KEY_A` `KEY_S` `KEY_D` `KEY_E` `KEY_Q`
- `KEY_SPACE` `KEY_SHIFT` `KEY_TAB` `KEY_ESCAPE` `KEY_ENTER`
- `KEY_F1` `KEY_F2` `KEY_F3` `KEY_RBUTTON`
- `KEY_UP` `KEY_DOWN` `KEY_LEFT` `KEY_RIGHT`
- `KEY_A`..`KEY_Z`（全英字） / `KEY_0`..`KEY_9`（全数字）

### モーションタイプ定数（`physics:addRigidBody`）
- `MOTION_STATIC`（静的） / `MOTION_KINEMATIC`（運動学的） / `MOTION_DYNAMIC`（動的）

---

## 5. 高レベル prelude ヘルパー

`ScriptEngine` 起動時に自動ロードされる純 Lua API（全スクリプトから利用可）。

### 入力
| 関数 | 説明 |
|---|---|
| `keyDown(name)` | 文字列キー名で押下判定。`KEY_*` 定数がある名前はすべて使える（`"A"`〜`"Z"` / `"0"`〜`"9"` / `"UP"/"DOWN"/"LEFT"/"RIGHT"/"SPACE"/"SHIFT"/"TAB"/"ENTER"/"ESC"` など）。大小文字は問わない（`keyDown("w")` も可） |
| `keyPressed(name)` | 同上（押した瞬間） |

> 以前は 16 個の固定表しか引けず、`keyDown("R")` / `keyDown("1")` / 小文字が**黙って false** を返していた（エラーも警告も無し）。今は `KEY_<大文字>` へフォールバックするので素直に書ける。

#### actions（キー割り当て。リマップ可能な入力）
キー直読みの代わりに「アクション名」で入力を取る。プレイヤーがキーを変えられる作りにするならこちら。

| 関数 | 説明 |
|---|---|
| `actions.bind(name, binding [, x, y, z])` | `name` に割り当てを足す。`binding` はキー（`KEY_*`）・マウス（`MOUSE_LEFT/RIGHT/MIDDLE`）・パッドのボタン（`PAD_A` など）・パッドの軸の方向（`PAD_LX_POS` / `"PAD_LX+"`）。数値でも文字列（`"KEY_SPACE"` `"PAD_DPAD_UP"` `"PAD_RT"`）でもよい。複数はリストで渡す: `actions.bind("jump", {KEY_SPACE, PAD_A})`。軸の方向のしきい値は `{"PAD_LX+", threshold=0.3}`（既定 0.5）。x/y/z は寄与ベクトル（移動なら方向、省略時 `(1,0,0)`。末尾の数値として渡す） |
| `actions.bindAxis(name, {neg=, pos=, axis=, deadzone=})` | 軸アクション。`neg` / `pos` は押している間 -1 / +1 になる割り当て（1 つかリスト）、`axis` は `PAD_LX` `PAD_LY` `PAD_RX` `PAD_RY` `PAD_LT` `PAD_RT`、`deadzone` の既定は 0.2 |
| `actions.axis(name)` | 軸アクションの値（-1..1）。キーとスティックのうち絶対値が大きい方 |
| `actions.vector(name)` | `x, y`（長さは最大 1）。`bind` の寄与 `(x, y)` に、軸アクション `"<name>.x"` / `"<name>.y"` を足して合成する。斜めは長さ 1 に丸める |
| `actions.get(name)` | 押されている割り当ての寄与を合算して `x, y, z` を返す（移動ベクトル） |
| `actions.down(name)` / `actions.pressed(name)` | いずれかの割り当てが押されているか / このフレームで押されたか（軸の方向は、しきい値を越えた瞬間） |
| `actions.glyph(name)` | 今のデバイスに合ったボタンの名前（`"Space"` / `"A"` / `"LS Right"` / `"Left Click"`）。画像ではなく名前だけ。なければ空文字 |
| `actions.bindings(name)` | 割り当ての名前のリスト（`{"KEY_SPACE", "PAD_A"}`。順番は `rebind` の番号） |
| `actions.rebind(name, index, binding)` | `index`（1 始まり）番目の割り当てを差し替える。成功で `true` |
| `actions.clear(name)` / `actions.clearAll()` | 割り当てを消す（軸アクションも） |
| `actions.count(name)` | その名前に割り当たっている数 |
| `actions.save()` | 現在の割り当てを `input_bindings.json`（プロジェクト）へ保存 |
| `actions.saveUserBindings()` | 現在の割り当てを `%APPDATA%\UnoEngine\UserInput\<プロジェクト名>\user_bindings.json`（ユーザーの上書き）へ保存。次回から、含まれるアクションだけプロジェクトの定義を置き換える。配布ゲームでは `actions.save()` と同じ（プレイヤーの `input.bin`） |
| `input:lastDevice()` | 最後に操作したデバイス。`"keyboard"`（キーボード+マウス）か `"gamepad"` |

デバイスが切り替わると `OnInputDeviceChanged(dev)` が呼ばれる（game.lua のグローバル関数 / 各スクリプトの `OnInputDeviceChanged(self, dev)` / イベント `events:on("OnInputDeviceChanged", ...)`。`dev` は上と同じ文字列）。
同じフレームにキーとパッドの両方が入ったときは今のデバイスのまま。持っていないスクリプトには何も呼ばない。

```lua
function OnStart()
  actions.bind("move", KEY_W, 0, 0,  1)
  actions.bind("move", KEY_S, 0, 0, -1)
  actions.bind("jump", KEY_SPACE)
end
function OnUpdate(dt)
  local x, y, z = actions.get("move")
  if actions.pressed("jump") then --[[ ... ]] end
end
```

> - `actions.bind` の割り当ては、キー / マウス / パッドのボタン / パッドの軸の方向を混ぜて渡せる。
>   数値の `PAD_*`（`PAD_A` など）は「パッドのボタン」として読む。`PAD_DPAD_UP` `PAD_START` `PAD_BACK` `PAD_LSTICK` `PAD_RSTICK` `PAD_DPAD_DOWN/LEFT/RIGHT` は
>   数値だとキーの番号と区別できないので、文字列（`"PAD_DPAD_UP"`）で渡す。読めない名前は Lua のエラーになる（名指しで出る）。
> - 保存先の `input_bindings.json` は、従来の `key`（数値）に加えて `bind`（名前）としきい値、軸アクションの `"$axes"` を持つ。旧版は `"$axes"` を読み飛ばす。
>   配布ゲームのプレイヤー保存（`input.bin`）は軸アクションとしきい値を持たない（軸は `bindAxis` でスクリプトが毎回定義する）。
> - 複数の割り当てを 1 回で渡すときは、`{...}` のリストか文字列を並べる。`actions.bind("a", KEY_A, KEY_B)` のように数値を並べると、2 つ目以降は寄与ベクトルとして読まれる（従来どおり）。
> - 実機のパッドが無い環境（サブPC など）では、パッドの値は常に 0。`lastDevice` も `"keyboard"` のまま。
> - 同じ `(name, key)` を何度 bind しても**積み増さない**（寄与は上書き）。
>   `bind` は Play / Stop / シーン切替のたびにスクリプトごと再実行されるので、
>   積み増すと**2 回目の Play で移動速度が 2 倍**になってしまう。
> - `actions.save()` した `input_bindings.json` は**ゲームのビルドにも同梱される**（exe の隣）。
>   起動時に読み込まれ、その上からスクリプトの `bind` が乗る。

### Actor（名前付きエンティティの薄ラッパー）
```lua
local a = actor("Player", { speed=5, solid={"Wall1","Wall2"}, half=0.5 })
```
| メソッド | 説明 |
|---|---|
| `a:entity()` | 対応 Entity（無効なら nil） |
| `a:valid()` | 有効か |
| `a:pos()` | 現在位置（Vec3） |
| `a:setPos(x, y, z)` | 位置設定 |
| `a:moveTopDown(dt, scheme?)` | 見下ろし移動。scheme=`"WASD"`(既定)/`"Arrows"`。solid に当たると軸ごと停止（壁沿いスライド） |
| `a:reached(other, radius?=1.0)` | 相手 Actor に届いたか（XZ 距離） |

### カメラ追従
| 関数 | 説明 |
|---|---|
| `cameraFollow(target, opts)` | 見下ろし追従。opts=`{name="GameCamera",height=13,back=8,pitch=55}` |
| `cameraTPS(target, opts)` | 三人称トレイルカメラ（マウス不要）。opts=`{name,dist,height,pitch,yaw,follow}` |
| `cameraLockOn(playerPos, targetPos, opts, state)` | ロックオンカメラ。戻り=カメラ yaw（度） |

### シーン遷移の別名 / 汎用
| 関数 | 説明 |
|---|---|
| `goToScene(path, dur?)` | `fadeToScene` の別名 |
| `win(dur?)` | `nextScene()` を呼ぶ |
| `clamp(v, lo, hi)` | クランプ |
| `lerp(a, b, t)` | 線形補間 |
| `angleDelta(from, to)` | 角度の最短差（度・-180..180） |

---

## 6. VFX / パーティクル API

### fx（即時放出）
```lua
fx:burst{ x=, y=, z=, count=16, kind="fire", ... }   -- 飛散
fx:ring{ ... }                                        -- 放射状リング
fx:beam{ x0=,y0=,z0=, x1=,y1=,z1=, width=, kind= }    -- 連続ビーム/火柱/稲妻
fx:pulse(amt?=0.5)                                     -- 画面パルス（クロマ+放射ブラー）
fx:clear()                                             -- 全消去
```

#### 置いてある放出器を鳴らす（v1.18.0+）

`fx:burst` は「その場で撒く」即時放出。**Inspector や `dx12_vfx_apply` で組んだ多層エフェクト
（炎＋煙＋火の粉）を鳴らす**のはこちら。

```lua
fx:play("Explosion")             -- 全レイヤーを最初から鳴らす
fx:play(enemy, "Sparks")         -- レイヤー名を指定（Entity でも名前でも可）
fx:stop("Rain")                  -- 放出を止める（出ている粒は寿命で消える）
for _, name in ipairs(fx:layers("Torch")) do log(name) end   -- レイヤー名の一覧
```

| 関数 | 戻り | 説明 |
|---|---|---|
| `fx:play(target, layerName?)` | bool | 放出開始。`looping=false` のワンショットを**好きな瞬間に出せる**唯一の Lua 経路 |
| `fx:stop(target, layerName?)` | bool | 放出停止 |
| `fx:layers(target)` | table | レイヤー名の配列（名前が空なら `"Layer 1"` 等） |

`target` は**エンティティ名（string）か Entity**。見つからない／`ParticleEmitter` が無い／
レイヤー名が違う場合は `false` を返して**警告をログに出す**（黙って何も起きない、にはならない）。
Trigger の `PlayEffect` / `StopEffect` とまったく同じ操作なので、人が配線した結果と一致する。

#### 1 回再生と当たり（`fx:spawn`）

`.uvfx`（斬撃・魔法陣・爆発など）を「この位置・向き・大きさで 1 回」出し、終わったら自動で消す。**Play 中だけ**使える。

```lua
fx:spawn{ asset = "p_slash_arcane", x = p.x, y = p.y, z = p.z, yaw = self.yaw,
          onEvent = function(hit)              -- 当たりの時刻に 1 回ずつ
            for _, e in ipairs(scene:findAll("Enemy")) do
              local q = e.transform.position
              local dx, dy, dz = q.x - hit.x, q.y - hit.y, q.z - hit.z
              if dx*dx + dy*dy + dz*dz < hit.radius * hit.radius then e:send("Damage", 10) end
            end
          end }
```

| キー | 既定 | 説明 |
|---|---|---|
| `asset` | 必須 | プリセット名（`p_slash_arcane`）か assets 相対の `.uvfx` |
| `x, y, z` / `yaw, pitch, roll` / `scale` | 0 / 0（度）/ 1 | 置き方。エフェクトの前は +Z |
| `timeScale` | 1 | 再生速度。当たりの時刻も一緒に変わる |
| `onEvent` | 無し | `hit = { name, x, y, z, radius, entity }`。位置はワールド、`radius` は大きさを掛けた後 |
| `life` | 自動 | 消すまでの秒。既定は、エフェクトの長さ + 粒子が消えるまで。ループするもの（炎など）は `life` を書くか `e:destroy()` で消す |
| `lights` / `seed` / `name` | true / 自動 / `fx_名前` | 周りを照らすか / 形の種 / エンティティ名 |
| `screen` | true | 画面の揺れ・閃光・スローなど（`.uvfx` の `screen[]`）を効かせるか |

- 戻り値は `Entity`（`setParent` で手や剣に付ける、`destroy()` で途中で止める）。名前違いや 256 個を超えたときは `nil` と警告ログ。
- 途中で消すと、残りの当たりは来ない。コンポーネントから出したものは、そのコンポーネントが消えると `onEvent` だけ呼ばれなくなる（絵は最後まで出る）。
- `fx:setTimeScale(entity, 速さ)` は、再生中の `.uvfx` の速さを変える（1 = ふつう、0 = 止める。当たりの瞬間だけ遅くする、など）。`Vfx` を持たなければ `false`。
- 初めて出すエフェクトは、シェーダーの準備を裏で行い、終わったレイヤーから描く（ゲームは止まらない）。場面に置いた `.uvfx` と、スクリプトに `"...uvfx"` か `asset = "名前"` と書いてあるものは、場面を読み込んだときに自動で準備を始める。
- `fx:preload{ "p_slash_arcane", "fx/boss.uvfx" }` は、名前を組み立てて出すものや、大きな煙・炎（焼いた立体）を、使う前に用意しておく。受け付けた数を返す。`fx:isReady()` が `true` になれば全部終わっている（読み込み画面や暗転の間に待つ）。
- `fx:setScreenAmount(0..1)` は画面の反応（揺れ・閃光・暗転・放射ぼけ・色ずれ）の全体の強さ。設定画面の「画面の揺れ」に使う。Play の開始で 1 に戻る。`fx:getScreenAmount()` で読む。`screen[]` の `timeScale`（当たりの瞬間のスロー）には掛からない。
- 時計は絵と同じ実時間。`time.setScale` は掛からない（遅くするなら `timeScale`）。一時停止では止まる。
- シーンに置いてあるエフェクトの当たりは届かない（`fx:spawn` で出したものだけ）。
- 途中で速さを変えるには `fx:setTimeScale(entity, s)`（0 = 止める。エフェクトを持たなければ `false`）。
- 使える名前・長さ・当たりの時刻は MCP の `dx12_vfx_list` か `docs/VFX_LAYERS.md`。

**burst / ring のテーブルキー**:
`x,y,z`（位置）/ `count`（個数）/ `dx,dy,dz`（方向）/ `spread`（拡散）/ `speed,speedVar` / `size,sizeEnd` / `life,lifeVar` /
`r,g,b`（開始色）/ `rEnd,gEnd,bEnd`（終了色）/ `rMid,gMid,bMid`（中間色）/ `intensity`（HDR・>1 でブルーム）/
`gravity` / `drag` / `up`（上向きバイアス）/ `stretch`（速度方向ストレッチ）/ `turbStrength,turbFreq`（カール乱流）/
`flicker,flickerFreq`（明滅）/ `blend`（0=加算,1=α前乗算）/ `kind`

**kind**（文字列 or 数値）: `glow`(0) / `fire`(1) / `smoke`(2) / `spark`(3) / `magic`(4) / `electric`=`lightning`(5) / `ring`=`shockwave`(6) / `star`=`flare`(7)
**beam の kind**: `energy`(0) / `electric`=`lightning`(1) / `fire`(2)

### FX.*（派手プリセット）
| 関数 | 説明 |
|---|---|
| `FX.explosion(x,y,z, scale?, r?,g?,b?)` | 爆発（フラッシュ+火球+火花+リング+煙） |
| `FX.shockwave(x,y,z, count?, speed?, r?,g?,b?)` | 衝撃波リング+放射光筋 |
| `FX.spark(x,y,z, count?, r?,g?,b?)` | 着弾火花 |
| `FX.trail(x,y,z, r?,g?,b?)` | 軌跡/オーラ点（毎フレーム呼ぶ） |
| `FX.supernova(x,y,z, scale?)` | レベルアップ超新星 |
| `FX.hit(amount?)` | ヒット時の画面パルス |
| `FX.beam(x0,y0,z0, x1,y1,z1, r?,g?,b?, width?, kind?, intensity?)` | 連続ビーム（毎フレーム） |
| `FX.lightning(x0,y0,z0, x1,y1,z1, r?,g?,b?, width?)` | 稲妻ビーム |
| `FX.pillar(x,y,z, height?, radius?, r?,g?,b?)` | 動的火柱 |

### vfx（統一窓口）
```lua
vfx.register(name, fn)            -- コードプリセット登録
vfx.play(name, x, y, z, scale?)   -- Effekseer 実体があれば優先、無ければコード
```
既定登録済み: `"explosion"` / `"supernova"` / `"spark"` / `"hit"`

### shader（カスタムシェーダーの自由枠・v1.18.0+）

割り当てただけでは `effectValue` も `shaderParams` も **全部 0**。波の高さ 0・流速 0 の水面のように
「貼ったのに何も起きない」状態になるので、値を入れて初めて動く。

```lua
local s = shader.get("Sea")            -- { path, effect, p1..p4, b1..b3 } / 無ければ nil
shader.set("Sea", { effect = 0.4 })    -- 渡した項目だけ書く（部分更新）
shader.set("Sea", { p1 = 0.6, b2 = 2.0 })
shader.set("Sea", { params = {0.6, 1.2, 0.35, 0} })   -- まとめて渡す形も可

-- 時間で動かす（溶ける / 水位が上がる）。shader は関数 API なので補間は自分で書く
function OnUpdate(self, dt)
  self.t = (self.t or 0) + dt
  shader.set("Sea", { effect = math.min(self.t / 3.0, 1.0) })
end
```

| 関数 | 戻り | 説明 |
|---|---|---|
| `shader.get(target)` | table\|nil | `path` / `effect` / `p1..p4`（`shaderParams`）/ `b1..b3`（`shaderParamsB`） |
| `shader.set(target, t)` | bool | `effect` `p1..p4` `b1..b3` `params` `paramsB` のうち**渡したものだけ**書く |

各値の意味は**シェーダー自身のヘッダコメント**にある（MCP なら `dx12_read_shader` で読める）。
ルート定数経由なので毎フレーム呼んでも安い。カスタムシェーダー未割り当ての相手に書くと
値は保存されるが誰も読まないので、1 度だけ警告を出す。

### uifx.*（ゲーム内UIの定番演出ワンライナー）
`e` は Entity かエンティティID（ボタンイベントの `e.source` そのまま）。実体は `scene:tweenUi` の組み合わせ。

| 関数 | 説明 |
|---|---|
| `uifx.punch(e, s?, dur?)` | ボタンを押した感（一瞬膨らんで戻る。既定 1.15倍/0.22秒） |
| `uifx.flash(e, r?, g?, b?, dur?)` | 色フラッシュ（既定=白く光る。ダメージ赤は `uifx.flash(e, 3, 0.3, 0.3)`） |
| `uifx.shake(e, amp?, dur?)` | 振動（既定 10px/0.4秒。減衰付き） |
| `uifx.hit(e, amp?)` | 赤フラッシュ + 振動（被ダメの定番セット） |
| `uifx.bounceIn(e, dur?)` | ぽよんと登場（0 からバウンドで等倍へ） |
| `uifx.flipIn(e, dur?)` | ぺしゃんこ→開く（フリップ風。結果表示/カード公開） |
| `uifx.popOut(e, dur?)` | 縮んで消える（ポップアップを閉じる） |
| `uifx.fadeIn(e, dur?)` / `uifx.fadeOut(e, dur?)` | フェード（fadeOut 後もクリックは残る。消し切るなら `scene:hideUi`） |
| `uifx.stagger(list, step?, fn, ...)` | リスト項目の順次入場（間隔の相場 0.05〜0.10秒）。`fn` に下の slideIn 系/popIn を渡す |
| `uifx.slideInLeft/Right/Up(e, delay?, dist?, dur?)` | 方向スライド入場（`expo`。delay 付き=stagger と組む） |
| `uifx.popIn(e, delay?, dur?)` | ぽんと出る（delay 対応版 bounceIn） |
| `uifx.countTo(e, to, dur?, fmt?)` | 数字ロール（スコア/所持金。`fmt` 例 `"%06d"`） |
| `uifx.fillTo(e, v, dur?, easing?)` | ゲージをなめらかに増減（fillAmount 絶対値 0..1） |
| `uifx.damageBar(front, ghost, v, ghostDelay?)` | ゴーストバー付きダメージ（本体即落ち+背後バーが遅れて追従=遅延削れ） |
| `uifx.wiggle(e, deg?, dur?)` | 注目のゆらぎ（通知バッジを左右にクイックに振る） |
| `uifx.heartbeat(e, s?, dur?)` | ドクドク2連パルス（クールダウン完了/低HP警告） |

```lua
events:on("startClicked", function(e)
  uifx.punch(e.source)   -- クリックの気持ちよさはこれ1行
end)
```

---

## 7. ECS コンポーネント全一覧

（`src/ecs/Components.h`。Inspector / SceneSerializer / MCP `set_component` で扱える）

### 基本
| コンポーネント | フィールド（既定値） |
|---|---|
| `NameTag` | `name` |
| `Tag` | `tags`（string 配列。`scene:queryByTag` で列挙） |
| `DataComponent` | `values`（動的 key→DataValue。Lua から読み書き） |
| `Transform` | `position`,`rotation`(Euler度),`scale`,`quaternion`,`useQuaternion`,`parent`(親エンティティ) |
| `MeshRenderer` | `modelPath`, `overrideMetallic=-1`, `overrideRoughness=-1`, `uvScaleU=1`, `uvScaleV=1`（UVタイリング。頂点へ焼き込み）, `uvScrollU/uvScrollV=0`（UVスクロール uv/秒。滝/溶岩/コンベア）, `animFrames=0`+`animFps=8`+`animCols=0`+`animRow=0`+`animRows=0`+`animMode=0`（連番アニメ。板ポリの炎/爆発、アニメする看板）— Inspector は「UV & Anim」セクション |
| `GridPlane` | `enabled=true`（エディタグリッド床） |

### ライト
| コンポーネント | フィールド（既定値） |
|---|---|
| `PointLight` | `color=(1,1,1)`, `intensity=1`, `range=10`, `castShadows=false`（同時最大2灯、カメラ近い順） |
| `DirectionalLight` | `direction=(0,-1,0)`, `color=(1,1,1)`, `intensity=1`, `ambient=0.25`（CSM4分割で常時影あり） |
| `SpotLight` | `color`, `intensity=3`, `range=15`, `direction=(0,-1,0)`, `innerConeDeg=18`, `outerConeDeg=28`, `castShadows=false`（同時最大4灯、カメラ近い順） |

### カメラ / 2D / 音
| コンポーネント | フィールド（既定値） |
|---|---|
| `CameraComponent` | `fovDegrees=60`, `nearClip=0.1`, `farClip=1000`, `isActive=false`, `projection`(Perspective/Orthographic), `orthoSize=10` |
| `Sprite2D` | `texturePath`, `layer=0`, `size=(1,1)`, `uvMin`,`uvMax`, `color=(1,1,1,1)`, `worldSpace=true`, `billboard=false`, `animFrames=0`(フリップブック総フレーム。>0でuvMin/Max自動), `animFps=8`, `animCols=0`(0=animFrames), `animRow=0`, `animRows=0`(0=自動), `animMode=0`(0=ループ 1=単発 2=往復), `scrollU/scrollV=0`(UVスクロール 単位/秒。animFrames>0中は無視) |
| `AudioSource` | `clipPath`, `volume=1`, `loop=false`, `spatial=true`, `playOnStart=true`, `minDistance=1`, `maxDistance=30`, `bus=""`（空 = sfx）, `priority=128`（0..255） |
| `AudioReverbZone` | `preset="room"`（none/generic/closet/room/smallroom/largeroom/bathroom/stoneroom/hallway/stonecorridor/hall/cave/sewer/hangar/forest/city/outdoor/underwater）, `shape=0`（0=箱 1=球）, `halfExtents=(4,2.5,4)`, `radius=5`, `fadeDistance=2`, `wet=0.5`, `priority=0`（重なったら大きい方が内側）, `enabled=true`。形は Transform のローカル空間（回転・スケール込み）。リスナーが入ると響きが補間で切り替わる |
| `VirtualGeometry` | `vgeoPath=""`（assets 相対 or 絶対の `.vgeo`。空なら同エンティティの MeshRenderer.modelPath）, `enabled=true`。仮想ジオメトリ（Nanite 風）。`MeshRenderer.modelPath` に `.vgeo` を指定するとプロキシ（通常メッシュ）が従来経路で描かれ、TLAS・影・ピッキング・物理はプロキシを見る。P2 時点では GPU カリングの統計だけで描画はしない（ON/OFF はシーン設定 `virtualGeometry.enabled`、既定 OFF） |

**連番アニメ（UIImage / Sprite2D / MeshRenderer 共通）**: UV 計算は `renderer/SpriteAnim.h` の純関数を3者で共有する
（テクスチャを `animCols` x `animRows` グリッドとみなし `frame = floor(t*animFps)` のセルを写す。`animCols=0`=横1行ストリップ、
`animRows=0`=自動 `animRow + ceil(animFrames/animCols)`。アニメ行の下に別アニメ行が続くシートでは `animRows` を明示する）。
`animMode`: 0=ループ / 1=単発（最終フレームで停止。`is*AnimDone` で終了検知） / 2=往復（周期は `2*animFrames-2` ＝両端が2回続かない）。
MeshRenderer はシーン JSON では `uvScroll`（`{u,v}`）と `flipbook`（`{frames,fps,cols,row,rows,mode}`）のキーで保存され、
実装はルート定数 `b2 uvScaleOffset` を PS が `uv = texCoord * xy + zw` として使う方式＝**頂点バッファ再生成なし**（毎フレーム変えても安価）。
優先順は 連番 > UVスクロール で、頂点へ焼き込む `uvScaleU/V`（タイリング）とスクロールは併用できる。
既定の `Forward` / `ForwardSkinned` でのみ効く（カスタムシェーダーは自前で b2 を読む必要がある）。

### アニメーション
| コンポーネント | 説明 |
|---|---|
| `SkeletalAnimation` | スケルタル（skeleton/animator/clips）。`Entity:playAnim*` で再生。モデルのロード時に自動で付く |
| `AnimatorController` | ステートマシン（`.animfsm` アセット）。`graphPath` / `playOnStart` / `speed` / `eventChannel`。付いていれば `Animator` を上書き駆動する。→ `docs/ANIMATION.md`<br>★`applyRootMotion` は**未実装**（保存はされるがランタイムが一切読まない。計画05 Step 9）。false のままにすること |
| `FootIK` | 接地補正（2 ボーン解析 IK + 地面レイキャスト + 腰下げ + 面法線）。ボーン名が空なら自動推定。**Play 中のみ動く** |
| `NodeAnimationComp` | ノードアニメーション |

### 物理
| コンポーネント | フィールド（既定値） |
|---|---|
| `RigidBody` | `motionType=Dynamic`, `mass=1`, `restitution=0.4`, `friction=0.3`, `linearDamping=0.02`, `angularDamping=0.01`, `useGravity=true` |
| `BoxCollider` | `halfExtents=(0.5,0.5,0.5)`, `offset` |
| `SphereCollider` | `radius=0.5`, `offset` |
| `CapsuleCollider` | `radius=0.5`, `halfHeight=1`, `offset` |
| `ConvexHullCollider` | `points`(頂点), `offset` |
| `CharacterController` | `radius=0.4`, `halfHeight=0.6`, `offset`, `mass=70`, `maxSlopeDeg=50`, `stepHeight=0.3`, `jumpSpeed=6`, `gravityScale=1`（RigidBody と排他） |

### スクリプト / ゲームロジック
| コンポーネント | フィールド |
|---|---|
| `LuaScript` | `scriptPath`, `enabled=true`, `props`（公開プロパティのインスタンス値） |
| `Gimmick` | `kind`(0=StaticWall/1=SpikePulse/2=SlideX/3=SlideZ), `period=4`, `phase`, `amplitude=1.6`, `threshold=0.5`, `solid=true`, `deadly=false` |
| `ParticleEmitter` | §8 参照（配置できるエフェクト部品） |
| `Trigger` | §8 参照（範囲イベント部品） |
| `Brain` | ゲーム AI の頭脳（Play 中のみ。§3 の ai）。`enabled`, `targets="MainCamera"`（名前のカンマ区切り / `tag:x`）, `seed=1`, 思考 `thinkInterval=0.1` `hysteresis=0.1` `minCommitTime=0.3`, 視覚 `sightRange=20` `sightFov=140` `nearSense=2` `eyeHeight=1.6` `targetHeight=1` `confirmTime=0.3` `sightInterval=0.1`, 聴覚 `hearingScale=1` `occlusion=0.5`, 記憶 `memoryTime=10`, 移動 `useCrowd=true` `agentRadius=0.5` `maxSpeed=3.5` `maxAccel=20` `separation=2` `wallMargin=0` `turnRate=10`, `debugDraw=true`。黒板・記憶・得点は実行時の状態（保存されない） |

### デカール（投影デカール）

`DecalComponent`（jsonKey `decal`）。Transform の scale が投影ボックス（ローカル単位立方体）で、
**ローカル −Y 方向へ 1 枚テクスチャを投影する**（無回転で置けばそのまま床に落ちる）。
テクスチャは**シーン設定 `decalAtlas`（assets 相対の 1 枚）+ 下の UV 矩形**で指す。

| フィールド（既定値） | 説明 |
|---|---|
| `atlasUV=[0,0,1,1]` | アトラス内のカラー矩形 (u0, v0, 幅, 高さ) |
| `atlasUVNormal=[0,0,0,0]` | 同・法線マップ矩形。高さ ≤ 0 で法線ブレンド無し |
| `tint=[1,1,1]` / `opacity=1` | カラーへの乗算 / 全体の不透明度 |
| `emissive=[0,0,0]` | 加算する自己発光（HDR。ブルームに乗る） |
| `normalStrength=1` | 法線ブレンドの強さ |
| `roughness=-1` / `metallic=-1` | 受け面の値を上書き。**負なら変更しない** |
| `angleFadeDeg=60` | 投影軸と受け面法線の角度がこれを超えたら消える（急斜面での引き伸ばし防止） |
| `fadeEdge=0.1` | 箱の縁からのフェード幅（ローカル座標） |
| `sortOrder=0` | 小さいものから下に重なる |

**制限（v1）**:
- シーン合計 **256 枚** / 1 クラスタ **16 枚**。超過分は無言で描かれない。
- **クラスタードライティングが有効なときだけ描画される**（正射カメラ / カメラプレビュー /
  アセットサムネイル / `settings.json` の `render_clustered=0` では出ない）。
- **カスタムシェーダ（`assets/shaders/*.hlsl`）のメッシュには乗らない**。デカールは
  内製の `Forward.hlsl` / `ForwardSkinned.hlsl` の中で適用しているため。
- **深度プリパスの G-Buffer には反映されない**ので、SSR / SSGI はデカールの無い法線・
  ラフネスを見る（濡れた床デカールを貼っても反射のボケ方は変わらない）。
- デカールが 1 枚でもあるシーンではフォワード PS のコストが上がる。**0 枚のシーンでも
  レジスタ圧で +0.06 ms/1080p 程度**（実測。`[branch]` で本体はスキップされる）。

---

## 8. データ駆動オーサリング

エディタで配置・JSON で記述できる「コードを書かないゲームロジック」。`--validate` で参照グラフを検証可能。

### ParticleEmitter（配置エフェクト）
| フィールド（既定値） | 説明 |
|---|---|
| `kind=0` | 見た目: 0=Glow,1=Fire,2=Smoke,3=Spark,4=Magic,5=Electric,6=Ring,7=Star |
| `blend=0` | 0=加算 / 1=α前乗算（煙） |
| `rate=30` | 連続放出レート（個/秒。0 で連続なし） |
| `playOnStart=true` / `looping=true` / `duration=1` | 再生制御（looping=false で duration 秒のワンショット） |
| `dir=(0,1,0)`,`spread=0.4`,`speed=3`,`speedVar=0.4` | 放出方向・速度 |
| `size=0.3`,`sizeEnd=0`,`life=0.8`,`lifeVar=0.3` | サイズ・寿命 |
| `color=(1,0.6,0.2)`,`colorEnd=(1,0.12,0.05)` | 開始/終了色 |
| `intensity=3`,`gravity=0`,`drag=1`,`up=0`,`stretch=0` | HDR/物理/ストレッチ |

Trigger の `PlayEffect` / `StopEffect` で発火・停止できる。

### Trigger（範囲イベント）
| フィールド（既定値） | 説明 |
|---|---|
| `shape=0` | 0=Box,1=Sphere |
| `halfExtents=(1,1,1)` | Box サイズ（Transform.scale 乗算） |
| `radius=1` | Sphere 半径 |
| `offset` | 判定中心ローカルオフセット |
| `filter`（空=Player） | 反応する対象エンティティ名 |
| `once=false` | 一度発火で無効化 |
| `actions` | TriggerAction の配列 |

### TriggerAction
```jsonc
{ "when": 0, "type": 4, "target": "WinBurst", "str": "", "num": 0, "vec": [0,0,0] }
```
- **when**: 0=Enter / 1=Exit / 2=Stay
- **type**（アクション種類）:

| # | type | 動作 |
|---|---|---|
| 0 | `Enable` | target の LuaScript を有効化 |
| 1 | `Disable` | target の LuaScript を無効化 |
| 2 | `Destroy` | target を削除 |
| 3 | `Move` | target を vec だけ相対移動 |
| 4 | `PlayEffect` | target の ParticleEmitter を放出開始 |
| 5 | `StopEffect` | target の ParticleEmitter を停止 |
| 6 | `PlaySound` | target の AudioSource を再生 |
| 7 | `LoadScene` | str のシーンへ即切替 |
| 8 | `FadeToScene` | str のシーンへフェード切替（num=秒） |
| 9 | `SetProperty` | target の実行中スクリプトの `self[str] = num` |
| 10 | `EmitEvent` | イベントバスへ `events:emit(str, {value=num, target=...})` |
| 11 | `SetShaderParam` | target のカスタムシェーダーの `str` パラメーターへ `num` を即代入 |
| 12 | `AnimShaderParam` | `str` パラメーターを `num` → `vec[0]` へ `vec[1]` 秒・`vec[2]`(イージング) で動かす |

### ScriptProp（プロパティ）型
`Float`(0) / `Int`(1) / `Bool`(2) / `String`(3) / `Vec3`(4) / `Color`(5) / `Entity`(6)

---

## 9. コマンドラインフラグ

`DX12Engine.exe [フラグ]`（`src/main.cpp`）

| フラグ | 動作 |
|---|---|
| （なし） | 配布レイアウト（exe 隣に `game.json`）ならゲームモード、無ければエディタ |
| `--game` | ゲームモードで起動 |
| `--editor` | 強制エディタ起動 |
| `--build [<projectDir>]` | ヘッドレスでゲームをビルド（exe+DLL+assets を `build/game/` へ出力） |
| `--validate <scene.json>` | ヘッドレスでシーンの参照グラフを検証（参照切れ・スクリプト不在を報告）。終了コード 0=PASS / 1=FAIL、`validate_report.txt` 出力 |
| `--updated` | 自動アップデート適用後の再起動マーカー（内部用） |
| `--project <dir>` | ランチャーを飛ばして指定プロジェクトを開く（自動 Play はしない） |
| `--ui-tests` | UI 自動テストのエンジンを有効にして起動（手動実行用の窓が出る） |
| `--ui-tests-run-all [--project <dir>]` | 全 UI テストを走らせて終了。**`--project` は必須**。付けないと前回プロジェクトを復元せずランチャー画面で止まり、`exit 2` で「エディタが開いていない」と言って何も実行しない。終了コード 0=全通過 / 1=失敗あり / 2=起動条件不足。結果は `ui_test_results.xml` |
| `--ui-tests-deep --project <dir>` | 超詳細診断（12 種）だけを走らせて終了。条件と終了コードは上と同じ |
| `--ui-tests-speed=<0\|1\|2>` | 実行速度（0=Fast / 1=Normal / 2=Cinematic） |
| `--ui-motion` | 検証用。`--background` / 仮想入力でも UI の動き（モーダルの開閉の補間など）を使う。既定ではどちらも即時なので、人が普通に起動したときだけ出る表示の不具合の再現に使う |

---

## 10. MCP（AI ブリッジ）ツール一覧

起動中のエディタを Claude Code / Codex から操作する MCP サーバ（`tools/mcp-server`。配布は
[ryuto-alt/dx12-mcp](https://github.com/ryuto-alt/dx12-mcp)）。ツール名は `dx12_` 接頭辞で **全 153 種**。
ここは全ツールの一覧（1 行説明）。**params / 返り値・遅延同期・error_code・セキュリティモデルは
[`MCP.md`](MCP.md) が正**。エンジンのディスパッチ表そのものは `dx12_describe_mcp_params` で引ける。

### 10-1. 疎通と辞書（まず最初に叩く）
| ツール | 説明 |
|---|---|
| `dx12_ping` | 疎通確認。mode / entityCount / sceneGeneration / currentScene / sceneDirty と各種ディレクトリの絶対パスを返す |
| `dx12_get_mode` | Editor / Playing |
| `dx12_describe_components` | コンポーネント辞書（jsonKey / fields / default）。`set_component` を書く前に引く |
| `dx12_describe_mcp_params` | **エンジンのディスパッチ表そのもの**（method ごとの引数キーと型）|
| `dx12_describe_lua_api` | Lua から実際に読める API の辞書。**MCP で見えるコンポーネントと Lua の API は違う** |
| `dx12_describe_anim_graph` | `.animfsm` の構造（ステート / 遷移 / 条件 / ブレンドツリー / レイヤー / マスク）|

### 10-2. シーンを読む
| ツール | 説明 |
|---|---|
| `dx12_list_entities` | エンティティ一覧（`name_prefix` / `component_type` で絞れる）|
| `dx12_get_entity` | 1 体の全コンポーネント値 |
| `dx12_find_entity` | 名前で 1 体引く |
| `dx12_query_entities` | tag / XZ 範囲でクエリ |
| `dx12_get_hierarchy` | 親子ツリー |
| `dx12_get_bounds` | シーン全体 or 指定エンティティのワールド AABB |
| `dx12_list_scenes` / `dx12_list_assets` | シーン一覧 / アセット一覧（model/texture/script/audio/scene/prefab/shader）|
| `dx12_asset_info` | アセットのメタ情報（**スケール 1 で置いたときの実寸 AABB**・頂点数・ボーン数・アニメ）|
| `dx12_get_scene_settings` | スカイボックス / IBL |
| `dx12_list_lights` | ライト一覧と灯数バジェット（合計 1024 灯・1 クラスタ 128 灯、影スロット spot4 / point2）|
| `dx12_project_world_to_screen` | ワールド座標 → 画面ピクセル。「ゲーム画面の中央に居るか」を**数値で**検証できる |
| `dx12_get_log` | エンジンログ末尾 N 行 |

### 10-3. Lua を読む・直す
| ツール | 説明 |
|---|---|
| `dx12_read_lua_component` | 既存 `.lua` のソースをそのまま読む |
| `dx12_get_lua_component_state` | LuaScript の現在のプロパティ値（未上書きの既定値込み）と `loadError` / traceback |
| `dx12_lua_test` | `<project>/tests/**/*.test.lua` を `DX12Engine.exe --lua-test` の別プロセスで走らせる（窓なし・GPU なし）。`{project, pattern?, timeoutSec?, verbose?, engine?}` → `{ok, exitCode, total, passed, failed, cases[]（失敗のみ）, passedNames, errors}`。書き方は SCRIPTING.md「Lua のテスト」 |
| `dx12_get_script_errors` | **壊れている LuaScript を全部**（`dx12_play` が `scriptErrors>0` を返したら次はこれ）。各エラーに `file` / `line` / `stack[]`、task / timer / イベントのエラーは `asyncErrors[]`、game.lua のエラーは `globalError` |
| `dx12_set_lua_property` | プロパティを 1 つ書き換える（Playing 中は即再注入）|
| `dx12_reload_scripts` | 実行時エラーで死んだスクリプトを **Play を止めずに**復帰させる |
| `dx12_reload_assets` | **書き換えたテクスチャ/モデルをエディタ再起動なしで読み直す**（DCC ツールと行き来するとき用。シーンは開き直さず、いま置かれている `MeshRenderer` の参照だけ張り替える）|
| `dx12_eval_lua` | 任意 Lua をその場実行（デバッグ用）|

### 10-4. 編集（同期）
| ツール | 説明 |
|---|---|
| `dx12_set_transform` | 位置 / 回転（Euler or クォータニオン）/ スケール |
| `dx12_set_component` / `dx12_remove_component` | コンポーネントの設定 / 除去 |
| `dx12_set_parent` / `dx12_group_entities` | 親子付け / 空の親（`folder` 指定ならフォルダ）へまとめる（見た目は不変・Undo 可）|
| `dx12_ungroup_folder` | フォルダを 1 段解除（中身は 1 つ上へ・ワールド位置は不変・Undo 可）|
| `dx12_rename_entity` / `dx12_select_entity` | リネーム / 選択（インスペクタに出す）|
| `dx12_look_at` / `dx12_snap_to_ground` | 別のエンティティ（or 座標）へ向ける / 下の面へ接地させる |
| `dx12_scatter` | seed 付きで一括配置（ランダム / グリッド・接地・ヨー乱数・スケール範囲）|
| `dx12_scene_write` | **シーン JSON を直接書く**。数十体以上を一気に並べるなら spawn より桁違いに速い |
| `dx12_save_scene` | 保存（省略で現在シーンへ上書き）|
| `dx12_undo` / `dx12_redo` | ★**MCP の編集はほとんど Undo に積まれない**。`willUndo` で何が戻るか見てから使う |

### 10-5. マテリアル・シェーダー
| ツール | 説明 |
|---|---|
| `dx12_set_pbr` | metallic / roughness / UV スケール / **透明**（`alphaMode` = auto / opaque / mask / blend、`alphaCutoff`、`opacity`）|
| `dx12_set_color` | 基本色（頂点色の乗算）|
| `dx12_set_texture` | スロット指定でテクスチャ上書き（albedo / normal / metalRoughness）|
| `dx12_material_apply` | **PBR 4 点セット（BaseColor / Normal / ORM / Height）を 1 回で**。素材フォルダから用途を推定 |
| `dx12_set_mesh_shader` / `dx12_set_sprite_shader` | カスタム HLSL の割当（メッシュ用 / Sprite2D 用は別契約）|
| `dx12_create_shader` / `dx12_read_shader` | カスタムシェーダーの作成（書込後にコンパイル検証）/ 読み取り |

### 10-6. 生成・削除（遅延同期＝本物の値が返る）
| ツール | 説明 |
|---|---|
| `dx12_create_entity` | box/sphere/plane/empty/camera/light_*/particle_emitter/trigger/ui_* を生成 |
| `dx12_spawn_box` / `dx12_spawn_sphere` | 位置・スケール・色・metallic/roughness まで 1 コールで（足場 / 壁 / 床）|
| `dx12_spawn_coin` | 収集アイテム（金色の円盤 + tag `coin`）|
| `dx12_spawn_model` / `dx12_spawn_prefab` | モデル（.gltf/.glb/.fbx/.obj）/ プレハブを配置 |
| `dx12_duplicate_entity` / `dx12_delete_entity` | 複製（子孫ごと）/ 削除 |
| `dx12_create_prefab` | 選択エンティティを `.prefab` にする |
| `dx12_create_lua_component` / `dx12_attach_lua_component` | `.lua` を書く（**書込前に構文検証**）/ 貼る |
| `dx12_import_asset` / `dx12_move_asset` / `dx12_delete_asset` | 外部ファイルの取り込み / 移動・リネーム（参照は GUID で追従）/ 削除（参照元を報告）|

### 10-7. シーン / プロジェクト / ビルド
| ツール | 説明 |
|---|---|
| `dx12_open_scene` / `dx12_new_scene` | シーンを開く / 新規（★`sceneDirty=true` のまま撃つと未保存の変更が消える）|
| `dx12_open_project` | プロジェクトを開く（ランチャーのクリック相当。ロードは数フレーム非同期）|
| `dx12_validate_scene` | `--validate` をヘッドレス子プロセスで実行し、参照切れ / スクリプト不在を報告 |
| `dx12_build_game` | ゲームをビルド（暗号化パック + ゲーム専用 exe）。裏ジョブで即応答し、進捗は engine method `get_build_status`、中止は `cancel_build`。プロジェクトに `assets/fonts/` のフォントが無いとき、エンジン同梱の Noto Sans JP(SIL OFL)を pak へ入れ、出力の `licenses/` にライセンス文を置く |

### 10-8. 再生・入力シミュレーション・計測
| ツール | 説明 |
|---|---|
| `dx12_play` / `dx12_stop` | Play / Stop（`play` は `scriptErrors` を返す）|
| `dx12_key_down` / `dx12_key_up` / `dx12_key_press` | 合成キー入力（Lua の `isKeyDown` / `isKeyPressed` に効く）|
| `dx12_step_frames` | **N フレーム進んでから応答する同期バリア**。入力を効かせてから観測するために挟む |
| `dx12_get_play_session` | 直近の Play 1 回ぶんの記録（操作イベント / fps サンプル / エラー）。**人間に遊ばせて読む**用 |
| `dx12_perf_stats` | fps / frameMs / CPU / パス別 GPU 時間 / ドローコール / カリング +「GPU 律速か CPU 律速か」の判定 + `luaTop[]`（Lua のスクリプト別・コールバック別の処理時間の上位。`script` / `callback` / `avgMs` / `maxMs` / `calls` / `frameMs`）|
| `dx12_benchmark` | 規模の梯子を測るベンチハーネス |
| `dx12_diagnose` | エンジン診断を機械可読 JSON で（`summary.errors > 0` だけが失敗）|

### 10-9. 物理クエリ・ピック
| ツール | 説明 |
|---|---|
| `dx12_raycast` | **物理コライダー**基準（Playing 中のみ意味がある）|
| `dx12_raycast_precise` | **描画メッシュの三角形**基準（Editor でも使える）|
| `dx12_pick` | 画面座標 → 三角形精密ヒット列（アイコンも拾える）|
| `dx12_overlap_box` / `dx12_overlap_sphere` | 範囲内の物理ボディ列挙（Playing 中）|
| `dx12_get_physics_state` | 速度 / 接地判定など（Playing 中）|

### 10-10. カメラと「絵」の確認
| ツール | 説明 |
|---|---|
| `dx12_get_editor_camera` / `dx12_set_editor_camera` | エディタカメラの取得 / 設定 |
| `dx12_focus_camera` / `dx12_focus_and_screenshot` | 対象へ寄る / 寄って撮る |
| `dx12_screenshot` | **ポスト前**のシーン RT（幾何・ライティングの素の値を見るとき）。★W2-A5 の変更点: 床グリッドをポスト後のオーバーレイへ移したので、`gizmos:true` でもグリッドは**写らない**（以前はシーン RT にグリッドの線が入っていた）。グリッドを含めて見たいときは `dx12_screenshot_final`（`gizmos:true`）か `dx12_ui_screenshot` |
| `dx12_screenshot_final` | **バックバッファ**（ポスト後）。**見た目の判断は必ずこちら**（TAA の解決結果もここ）。`gizmos:true`（既定）で床グリッドが写る（TAA ON でも消えない・露出に左右されない）。`gizmos:false` では写らない |
| `dx12_screenshot_game_view` | アクティブなゲームカメラ視点（**Play せずに**構図を確認できる）。★W2-A5（BUG-52）: エディタの床グリッドとアイコンは写らない |
| `dx12_get_viewport_prefs` / `dx12_set_viewport_prefs` | ビューポートの表示設定。`{grid:{enabled, snapLinked, opacity}, selectionMarks}`（部分更新）。`snapLinked` は細線の間隔を「ギズモのスナップ量（移動）」に合わせる。`grid.legacy:true` は旧のグリッド（フォワードのパス 2。TAA で消える）へ戻す A/B 用（環境変数 `UNO_LEGACY_GRID=1` でも起動時に切り替えられる）。`grid.maskOnly:true` はデバッグ出力（ビューポートを黒で塗り、グリッドの被覆だけを白で描く。`screenshot_final` の gizmos:true で撮る。露出・DoF に依らずビット一致する検査用） |
| `dx12_screenshot_from` | 任意の視点から 1 枚 |
| `dx12_ui_screenshot` | ウィンドウ全体（ImGui パネル / ギズモ込み）|
| `dx12_render_debug` | 法線 / 深度 / ラフネス / メタリック / 速度 などの可視化バッファ |
| `dx12_camera_path` | 経路に沿って連写 → コンタクトシート 1 枚。静止画では出ないゴースト / LOD ポップ / ちらつき探し |
| `dx12_look_compare` | 参照画像との**測光比較**（輝度ヒストグラム / コントラスト / CCT / 彩度 / 黒潰れ・白飛び）と補正指示 |
| `dx12_view_texture` / `dx12_preview_model` | テクスチャを見る / モデルを一時 spawn して撮って消す（シーンは汚さない）|

★スクショに `deterministic:true` を付けると時間依存（deband ディザ / グレイン / TAA ジッタ / SSGI / フォグ）を
止めて撮るので、**2 枚がピクセル一致する**（A/B のピクセル差分を取るときに使う）。

### 10-11. ライティング・ポストプロセス
| ツール | 説明 |
|---|---|
| `dx12_set_sun` | 太陽の向き（timeOfDay か azimuth/elevation）・色（color / kelvin）・強度・環境光 |
| `dx12_apply_lighting_preset` | 昼 / 夕暮れ / 夜 / 屋内 / ホラー / スタジオ（エディタのプリセットと同じ実装）|
| `dx12_get_post_process` / `dx12_set_post_process` | 約 25 種のポストエフェクト |
| `dx12_get_ssao` / `dx12_set_ssao` | SSAO |
| `dx12_get_ssr` / `dx12_set_ssr` | スクリーン空間反射 |
| `dx12_get_ssgi` / `dx12_set_ssgi` | スクリーン空間 GI |
| `dx12_get_contact_shadow` / `dx12_set_contact_shadow` | コンタクトシャドウ |
| `dx12_get_normal_filter` / `dx12_set_normal_filter` | 法線マップフィルタリング（分散→ラフネス / 平均法線の復元。既定 ON）|
| `dx12_get_shadow_pcss` / `dx12_set_shadow_pcss` | PCSS ソフトシャドウ |
| `dx12_get_dxr` / `dx12_set_dxr` | レイトレーシング（対応 GPU のみ）|
| `dx12_get_taa` / `dx12_set_taa` | TAA |
| `dx12_get_volumetric_fog` / `dx12_set_volumetric_fog` | ボリュメトリックフォグ |
| `dx12_get_occlusion` / `dx12_set_occlusion` | Hi-Z オクルージョンカリング（GPU 律速のときだけ効く）|
| `dx12_set_scene_settings` | スカイボックス / IBL |

### 10-12. 地形・スカルプト
| ツール | 説明 |
|---|---|
| `dx12_terrain_create` | ハイトフィールド地形を作る（同名があれば設定更新＝冪等）|
| `dx12_terrain_generate` | fBm で一発生成（なだらかな丘 / 峡谷 / 険しい山脈）|
| `dx12_terrain_sculpt` | ブラシで彫る（raise/lower/smooth/flatten/noise）|
| `dx12_terrain_erode` | 熱浸食（安息角を超えた斜面を崩す）|
| `dx12_terrain_set_layers` / `dx12_terrain_paint` / `dx12_terrain_autopaint` | 4 レイヤースプラットの割当 / 手塗り / 高さ・傾斜からの自動塗り |
| `dx12_terrain_splat_info` / `dx12_terrain_sample` | 塗り分けの要約 / 高さ・法線・傾斜の問い合わせ（配置の自動化に使う）|
| `dx12_sculpt_create` | スカルプト素体（box/sphere/plane/cylinder）|
| `dx12_sculpt_make_editable` | 既存モデルから「彫れるコピー」を作る（元アセットは読むだけ）|
| `dx12_sculpt_brush` | 頂点スカルプト（draw/pull/push/smooth/flatten/pinch/noise/grab + 対称）|

### 10-13. ナビメッシュ
| ツール | 説明 |
|---|---|
| `dx12_navmesh_build` | シーンのメッシュから歩行面を焼く（ボクセル化 → 領域 → 輪郭 → 凸ポリゴン）|
| `dx12_navmesh_settings` | エージェント半径 / 高さ / またげる段差 / 歩ける最大傾斜 / セルサイズ |
| `dx12_navmesh_info` | 焼けているか・ポリゴン数・カバー範囲 |
| `dx12_navmesh_path` | A* + ファネルで経路を引く |
| `dx12_navmesh_sample` | 座標を歩行面へ落とす |
| `dx12_navmesh_raycast` | 壁との精密な交差（「真っ直ぐ行けるか」）|
| `dx12_navmesh_debug` | シーンビューにワイヤを重ねる（MCP のスクショにも写る）|
| `dx12_navmesh_clear` | 破棄（Editor 限定）|

### 10-14. ゲーム内 UI
| ツール | 説明 |
|---|---|
| `dx12_ui_design_brief` | ジャンル × 画面目的から構図・制約・アンチパターンを生成（UI を作る前に引く）|
| `dx12_ui_compose` | dock / stack / grid と意味的 role から制約付きの UI 一式を生成 |
| `dx12_ui_tree` | UI 階層・解決した矩形・文字 / 装飾 / 入力 / レイアウト情報 |
| `dx12_ui_audit` | 崩れ・可読性・入力遮断・過装飾を自動監査 |
| `dx12_ui_compare` | 参照 UI 画像と現在の UI を横並び 1 枚に合成 + ピクセル差分率 |
| `dx12_install_font` | Google Fonts から `.ttf` を取り込む（日本語 UI には日本語対応フォントを）|

### 10-15. アニメーション / ネットワーク / バッチ
| ツール | 説明 |
|---|---|
| `dx12_play_anim` | クリップ再生（クロスフェード）または FSM ステートへ遷移 |
| `dx12_get_anim_state` | 現在のクリップ / ステート / レイヤー / FSM パラメータ / フット IK の解決結果 |
| `dx12_set_anim_param` | FSM パラメータ（float / bool / trigger）を外から叩く |
| `dx12_net_status` / `dx12_net_setup` / `dx12_net_launch_test_client` | マルチプレイの状態 / 次の Play のロール設定 / 2 窓テスト用クライアント起動 |
| `dx12_batch` | 複数 op を順次実行（往復削減。`stopOnError` あり）|


## 11. C++ 主要モジュール API

エンジンを C++ から埋め込む / 拡張する場合の **主要クラスの public API**（よく使うものを抜粋）。全クラスは `namespace dx12e`。
※ここに無い graphics 低レベル層（`GraphicsDevice` / `SwapChain` / `DescriptorHeap` / `PipelineState` / `RootSignature` / `Buffer` / `Texture` / `FrameResources` / `CommandQueue` 等）、エディタ（`EditorLayer` / 各 Panel / `UndoSystem`）、VFS/pak、Project 系は内部実装寄りのため未収載。必要なら追記する。

### Application（`core/Application.h`）— アプリ基盤・メインループ
| メソッド | 説明 |
|---|---|
| `Initialize(hInstance, nCmdShow, gameMode=false, ...)` | ウィンドウ生成・全サブシステム初期化 |
| `Run()` | メインループ開始（戻ってこない） |
| `Shutdown()` | 全リソース解放（GPU メンバを明示 reset） |
| `BuildGameStandalone()` | ヘッドレスでゲームをビルド（`--build` の実体） |

> 描画・Play/Stop・プロジェクト読込・Git 等は private なオーケストレーション。埋め込みは基本 `Initialize → Run → Shutdown` のみ。

### Scene（`scene/Scene.h`）— エンティティ管理
| メソッド | 説明 |
|---|---|
| `Initialize(resourceManager, device, srvHeap, cmdList)` | 初期化 |
| `Spawn(name, modelPath, pos, rot={0,0,0}, scale={1,1,1})` → Entity | モデル生成 |
| `SpawnPlane(name, pos, size=50, gridShader=false)` → Entity | 平面 |
| `SpawnBox(name, pos, rot, scale)` → Entity | ボックス |
| `SpawnSphere(name, pos, radius=0.5)` → Entity | 球 |
| `Remove(entity)` / `Clear()` | 削除 / 全消去 |
| `Update(dt)` | 更新 |
| `ForEachEntity(fn)` | NameTag+Transform を持つ全エンティティを巡回（テンプレート） |
| `FindEntity(name)` → Entity | 名前検索 |
| `GetEntityCount()` → size_t | 総数 |
| `QueryByTag(tag)` → vector\<entity\> | タグでクエリ |
| `QueryInBox(minX, minZ, maxX, maxZ, tag="")` → vector\<entity\> | XZ 矩形クエリ |
| `GetDevice()` / `GetRegistry()` | デバイス / entt レジストリ参照 |
| `GetPostSettings()` / `GetSkyboxSettings()` / `GetSSAOSettings()` | シーン単位の描画設定（読み書き） |

`SkyboxSettings`: `envMapPath`(.dds), `iblIntensity=1`, `skyboxIntensity=1`, `drawSkybox=true`

### Entity（`scene/Entity.h`）— ECS ハンドルの薄ラッパー
| メソッド | 説明 |
|---|---|
| `AddComponent<T>(args...)` → T& | コンポーネント追加 |
| `GetComponent<T>()` → T& | 取得 |
| `HasComponent<T>()` → bool | 有無 |
| `RemoveComponent<T>()` | 削除 |
| `GetHandle()` → entt::entity / `IsValid()` → bool | ハンドル / 有効性 |
| `operator== / !=` | 比較 |

### Camera（`renderer/Camera.h`）— FPS / 正射カメラ
| メソッド | 説明 |
|---|---|
| `SetPerspective(fovYRad, aspect, nearZ, farZ)` | 透視投影設定 |
| `SetOrthographic(viewHeight, aspect, nearZ, farZ)` | 正射投影設定 |
| `SetAspect(aspect)` / `IsOrthographic()` | アスペクト / 正射判定 |
| `LookAt(eye, target, up={0,1,0})` | 注視（固定カメラ） |
| `MoveForward/MoveRight/MoveUp(dist)` / `Rotate(yawΔ, pitchΔ)` | 移動 / 回転 |
| `GetViewMatrix() / GetProjectionMatrix() / GetViewProjMatrix()` | 行列取得 |
| `GetPosition()/SetPosition()` `GetForward()` `GetYaw()/GetPitch()` `SetYaw()/SetPitch()` | 状態 |
| `GetFovY()/GetAspect()/GetNearZ()/GetFarZ()` | CSM カスケード用ゲッター |
| `Get/SetMoveSpeed()` `Get/SetMouseSensitivity()` | 速度 / 感度 |

### Mesh（`renderer/Mesh.h`）— ジオメトリ
| メソッド | 説明 |
|---|---|
| `Initialize(device, vertices, indices)` | 任意メッシュ生成 |
| `InitializeAsBox/AsPlane/AsSphere(device, ...)` | プリミティブ生成 |
| `FinishUpload()` | アップロード完了処理 |
| `GetVertexBuffer()/GetIndexBuffer()/GetIndexCount()` | バッファ |
| `SetMaterial(mat)/GetMaterial()/GetMaterialMutable()` | マテリアル |
| `GetAABBMin()/GetAABBMax()` | バウンディング |
| `GetPositions()` / `GetVertexColor()` | 頂点座標 / 代表色 |
| `ApplyUVScale(device, u, v)` | UV タイリング（VB 再作成・GPU 同期） |
| `SetVertexColor(device, r, g, b, a=1)` | 頂点カラー一括（生成時に1回） |
| `static GetInputLayout()/GetInputLayoutCount()` | 入力レイアウト |

`Vertex`: `position` / `normal` / `color` / `texCoord` / `tangent` / `boneIndices` / `boneWeights`

### Material（`renderer/Material.h`）— PBR マテリアル（struct）
`albedoTexture` / `normalMapTexture` / `metalRoughnessTexture`（R=未使用,G=roughness,B=metallic）/ `defaultMetallic=1` / `defaultRoughness=1` / `srvBlockIndex`

### PhysicsSystem（`physics/PhysicsSystem.h`）— Jolt 物理
Lua の `physics:*`（§3）の C++ 実体。加えて以下を持つ:
| メソッド | 説明 |
|---|---|
| `Initialize()` / `Update(dt, registry)` / `Shutdown()` | ライフサイクル |
| `RegisterBody / UnregisterBody / UnregisterAllBodies(registry, entity)` | 剛体の登録/解除 |
| `RegisterCharacter / UnregisterCharacter / UnregisterAllCharacters` | CharacterVirtual の登録/解除 |
| `StepCharacters(fixedDt, registry)` / `SyncCharactersToTransforms(registry)` | キャラ更新 |
| `ApplyForce / ApplyImpulse / SetLinearVelocity / GetLinearVelocity / SetPosition(bodyId, ...)` | 物理操作（bodyId 指定） |
| `Raycast(origin, dir, maxDist=1000, ignoreBody, ignoreEntity, includeCharacters=true)` → RaycastHit | レイキャスト（キャラはカプセルとして判定） |
| `OverlapBox / OverlapSphere(center, ..., out, cap, ignoreEntity)` → size_t | 空間クエリ（バッファ書き込み。形状判定・キャラ含む） |
| `SetEventBus(bus)` | 接触イベントの配信先（`engine.contact.enter/exit`） |
| `SetPaused(b)` / `Step(dt)` / `Step(dt, registry)` / `SetGravity(g)` | 時間モデル（`Step(dt, registry)` は Transform へ書き戻す手動ステップ） |
| `GetStats()` → PhysicsStats | 診断値（上限・使用量・上限超過 `updateErrorFlags`・作れなかったボディ数・捨てたステップ数。MCP `get_physics_state`） |
| `IsInitialized()` / `ResetAccumulator()` | 状態 |

`RaycastHit`(C++): `hit` / `distance` / `bodyId` / `point` / `normal` / `instanceIndex` / `entity`

### AudioSystem（`audio/AudioSystem.h`）— XAudio2 / X3DAudio
Lua の `audio:*`（§3）の C++ 実体。構成は `mastering ← master ← music/sfx/ambience/voice/ui/(ユーザー定義)`
＋ `reverb`（XAudio2CreateReverb の戻り）。各バスの最後に VolumeMeter APO（フェーダー後のメーター）。加えて:
| メソッド | 説明 |
|---|---|
| `Initialize(assetsDir)` / `Shutdown()` / `SetAssetsDir(dir)` | ライフサイクル。`DX12_AUDIO_DEVICE=none` で「音声デバイス無し」を再現できる |
| `SetListener(px,py,pz, fx,fy,fz, ux,uy,uz)` | 3D リスナー設定（通常カメラ） |
| `Play(PlayParams)` → id | 汎用の再生口（Lua の `play` と同じ。bus/priority/pos/reverb/stream/fadeIn/ループ点） |
| `PlaySFXSpatial(path, x,y,z, minD, maxD, vol=1, loop=false, bus="", priority=128)` → id | 空間 SFX |
| `UpdateSpatialEmitter(id, x,y,z)` / `SetOcclusion(id, amount)` | エミッタ追従 / 遮蔽 |
| `Update(dt)` | Play 中だけ: 空間ボイスの距離・X3DAudio の定位・遮蔽の平滑 |
| `Tick(realDt)` | **毎フレーム（Editor / 一時停止中も）**: 終了検出・仮想⇔実の入れ替え・フェード・スナップショット・リバーブ・ストリームの受け渡し・メーター |
| `SetReverbZones(zones)` | その フレームのリバーブ域（Application がリスナー位置から重みを出して渡す） |
| `ResetMixForStop()` | Play → Stop でスナップショット・既定の響き・ゾーンを初期状態へ |
| `GetBuses()` / `GetVoices()` / `GetSnapshotState()` / `GetReverbState()` / `GetStreamStats()` | 読み出し（ミキサー窓と MCP `audio_state` が使う） |

純粋ロジックは `audio/AudioMath.h`（奪う相手の選び方・仮想化のヒステリシス・距離減衰・スナップショットと
リバーブ域の補間・メーターの針・I3DL2 プリセット表）と `audio/AudioStreamRing.h`（ストリームのリングとループ点）。
それぞれ `tests/audio_math_test.cpp` / `tests/audio_stream_test.cpp` で検査している。
ストリーミング（`audio/AudioStream.h`）は OGG を圧縮のまま持ち、ワーカースレッドが 16384 フレーム × 12 チャンクの
リングへデコードし、メイン（Tick）は XAudio2 へ渡すだけ。メインが 200ms 以上止まるとワーカーが代わりに渡す。

### ParticleSystem（`renderer/ParticleSystem.h`）— CPU sim + GPU インスタンシング
Lua の `fx:*`（§6）の C++ 実体。
| メソッド | 説明 |
|---|---|
| `Initialize(device, rtvFormat, dsvFormat, shaderDir)` | 初期化 |
| `Emit(EmitParams)` / `EmitBeam(BeamParams)` | 放出 |
| `Update(dt)` / `Clear()` | 更新 / 全消去 |
| `Render(cmd, viewProj, camRight, camUp, camPos)` | 描画（scene パス内・HDR RT バインド済み） |
| `SetSceneDepth(srv, projA, projB, invRTW, invRTH)` / `DisableSceneDepth()` | ソフトパーティクル深度 |
| `SetTime(t)` / `AddPulse(amount)` / `GetPulse()` / `AliveCount()` | 状態 |

enum `ParticleKind`: Glow/Fire/Smoke/Spark/Magic/Electric/Ring/Star ／ `ParticleBlend`: Additive/AlphaPremul ／ `BeamKind`: Energy/Electric/Fire
`EmitParams` / `BeamParams` のフィールドは §6 の fx テーブルキーと対応。

### InputSystem（`input/InputSystem.h`）— Raw Input + XInput
| メソッド | 説明 |
|---|---|
| `Initialize(hwnd)` / `Update(dt)` | 初期化 / フレーム開始時（dt はパッド振動タイマー消費用。既定 0） |
| `IsKeyDown/IsKeyPressed/IsAsyncKeyDown(vk)` | キー判定 |
| `GetMouseDeltaX/Y()` `IsMouseCaptured()` `IsRightMouseDown()` | マウス |
| `SetMouseCapture(b)` / `ToggleMouseCapture()` | キャプチャ |
| `OnKeyDown/OnKeyUp/OnRawInput/OnMouseButton/OnFocusLost` | WndProc から呼ぶ |
| `IsPadConnected(pad)` / `GetConnectedPadCount()` | XInput 接続状態（pad=0..3、`kMaxGamepads`=4） |
| `IsPadButtonDown/Pressed/Released(pad, button)` | ボタン判定（`button` は `XINPUT_GAMEPAD_*` ビット値） |
| `GetPadLeftStickX/Y / GetPadRightStickX/Y(pad)` | スティック（`GamepadState` 内で円形デッドゾーン適用済み、-1..1） |
| `GetPadLeftTrigger/RightTrigger(pad)` | トリガー（デッドゾーン適用済み、0..1） |
| `SetPadVibration(pad, left, right)` | 振動（`XInputSetState` ラップ。0.0..1.0） |
| `SetPadVibrationTimed(pad, left, right, sec)` | sec 秒後に `Update()` 内で自動停止する振動 |

`Update()` 内 `UpdateGamepads(dt)` が毎フレーム4台分 `XInputGetState` をポーリングし、`GamepadState`（`buttons`/`prevButtons` でエッジ判定、`vibrationTimeLeft` でタイマー振動を管理）を更新する。`xinput.lib` は `src/input/CMakeLists.txt` で `PRIVATE` リンク。

### ScriptEngine（`scripting/ScriptEngine.h`）— Lua ランタイム
| メソッド | 説明 |
|---|---|
| `Initialize(scene, input, camera, audio, physics, assetsDir)` | 初期化（バインド登録＋prelude） |
| `SetAssetsDir / SetParticleSystem / SetEventBus(...)` | 依存注入 |
| `LoadScript(path)` / `LoadScriptFromString(code, name)` | スクリプト読込 |
| `SetScreenSize(w, h)` | `SCREEN_W/H` 公開 |
| `CallOnStart()` / `CallOnUpdate(dt)` | グローバル `game.lua` ライフサイクル |
| `AttachScriptToEntity(e, path)` / `DetachScriptFromEntity(e)` | アタッチ |
| `GetPropertySchema(path)` / `InvalidatePropertySchema(path)` | `properties` 解析 |
| `OnPlayStart()` / `OnPlayStop()` / `UpdateAttachedScripts(dt)` / `UpdateTriggers(dt)` | Play ライフサイクル |
| `ReloadScript(e)` | ホットリロード |
| `CheckLuaSyntax(code, err)` → bool | 構文チェック（実行しない・MCP create 用） |
| `GetLastError()` / `ClearError()` | エラー |
| `SetLoadScene/NextScene/Quit/Transition/Ui*Callback(...)` | ゲーム制御コールバック注入（Application が結線） |

`ScriptPropDef`: `name` / `type` / `def`(既定値) / `hasRange` / `minVal` / `maxVal` / `label`

### ResourceManager（`resource/ResourceManager.h`）— アセットキャッシュ
| メソッド | 説明 |
|---|---|
| `Initialize(device, srvHeap, cmdList)` | 初期化 |
| `GetOrLoadTexture(path, cmdList, srgb=true)` → Texture* | テクスチャ（キャッシュ） |
| `GetOrLoadModel(path, cmdList)` → CachedModel* | モデル（キャッシュ） |
| `GetOrLoadEmbeddedTexture(key, data, size, hint, cmdList)` | 埋め込みテクスチャ |
| `GetDefaultWhite/Normal/MetalRoughnessTexture()` | デフォルトテクスチャ |
| `FinishUploads()` | アップロード完了 |

### ModelLoader（`resource/ModelLoader.h`）— Assimp ローダー（static）
| メソッド | 説明 |
|---|---|
| `static LoadFromFile(device, cmdList, path, resourceManager)` → ModelData | glTF/OBJ/FBX 読込（メッシュ/マテリアル/スケルトン/アニメ） |
| `static LoadAnimationsFromFile(path, skeleton)` → clips | アニメだけ追加読込 |

### SceneSerializer（`scene/SceneSerializer.h`）— シーン JSON（static）
| メソッド | 説明 |
|---|---|
| `Save / Load(scene, path, assetsDir)` | シーン保存 / 読込 |
| `ApplyOverrides(scene, path, assetsDir)` | Transform/Material のみ上書き |
| `SaveToString / LoadFromString(...)` | インメモリ（Play→Stop 復元） |
| `SerializeEntity / InstantiateEntity / DuplicateEntity(...)` | 単一エンティティ（複製/クリップボード） |
| `SerializeSubtree / InstantiateSubtree(...)` | サブツリー（親子込み） |
| `SavePrefab / InstantiatePrefab(...)` | プレハブ .prefab |

### SceneFlow（`scene/SceneFlow.h`）— シーン遷移グラフ
`assets/sceneflow.json` と対応（`start` + 各シーンの `next`/`onFail`）。
| メソッド | 説明 |
|---|---|
| `Load(path) / LoadFromString(json) / Save(path)` / `IsLoaded()` | I/O |
| `Start() / SetStart(s)` | 開始シーン |
| `Next(currentRel) / OnFail(currentRel)` | 次 / 失敗時の遷移先 |
| `SetNext(scene, next) / SetOnFail(scene, onFail)` / `Flow()` | 編集 / 全体取得 |

---

<!-- ==== lane-A begin ==== -->
<!-- ==== lane-A end ==== -->

<!-- ==== lane-B begin ==== -->
## TAA v2 とリアクティブマスク（W2-BD-B2）

`quality = 0`（既定）は従来の TAA と 1 命令も変わらない。`quality = 1` で compute の TAA v2（`shaders/post/TaaV2.hlsl`）になる。TAA が有効（`set_taa enabled:true`）で、速度プリパスが走るフレームから効く。

| 項目 | 内容 |
|---|---|
| MCP `get_taa_v2` / `set_taa_v2` | `quality` / `reactiveEnabled` / `reactiveScale`（1）/ `reactiveThreshold`（0.05）/ `reactiveMax`（0.9）/ `disoccRelDepth`（0.03）/ `velFeedbackPx`（8）/ `stableGammaMin`（0.75）/ `stableFrames`（16）/ `mipBiasOffset`（-0.5）ほか。Undo 1 件 |
| MCP `get_reactive_stats` | マスクを書いたフレーム数・pre のコピー数・解像度・VRAM・VFX の被覆を描いたか・v2 の履歴の VRAM |
| Lua `taa.v2.get(name)` / `set(name, v)` / `setMany{}` / `names()` | 項目名は MCP と同じ |

- リアクティブマスクは「TAA（v2）・TAAU・DLSS のどれか有効、主ビュー、粒子（旧系）か UnoFX の生きている粒子が 1 つ以上」のフレームだけ作る。それ以外は何も記録しない。
  `BeforeParticles` でシーン色を R11G11B10 へ写し、ポストの中（`BeforeTemporal`。`GpuTimer::PostFX` の内数）で差分から R8 を書く（`d = max_rgb(|post-pre|) / max(max_rgb(post), 0.05)`、`r = saturate(d * reactiveScale)`、しきい値未満は 0、上限は `reactiveMax`。歪みの画素は `reactiveMax`）。
- **半透明のメッシュ（`sortKey == 3`）はマスクに入らない**（`BeforeParticles` より前に描かれるため）。この対策は W3 の MH-7 と PI-07 で入れる。
- DLSS には `pInBiasCurrentColorMask` を渡さない（`pInTransparencyMask` の A/B は W3 の PI-07）。
- v2 の履歴は自前の RGBA16F 2 枚（a = 安定度）と前の線形深度 R16F 2 枚。カメラのカット・リサイズ・シーンの読み込みで `TaaPass::InvalidateHistory()` が全部捨てる。

## TAAU（表示解像度の履歴）と RCAS（W2-BD-B7）

DLSS の無い PC 向けの、エンジン内蔵の時間方向アップスケール。内部解像度 = 表示 × `taauScale`（既定 0.67）で描き、履歴を**表示解像度**で持つ。
選ぶのは `set_upscaler {mode:"taau"}`（`taa.enabled` が要る）。保存は `settingsV2.taa.upscalerV2 = "taau"`（古いビルドは TAA のまま開く。`SceneSerializer` の `taa.upscaler` には `"taa"` で落ちる）。
`quality`（v2 の native）とは独立で、TAAU は常に v2 の compute（`shaders/post/TaaV2.hlsl` の `TAAU` 版 = `TaaV2Taau_CS.cso`）で解く。

| 項目 | 内容 |
|---|---|
| MCP `set_upscaler {mode:"taau"}` / `get_upscaler` の `taau` | 選択と現状（C の所有。`resolveCapable` は TaaPass が TAAU の PSO を持つか） |
| MCP `get_taau_stats` | `requested` / `active` / `resolvedByTaau`、`internal` と `display` の解像度、`phaseCount`（0.67 で 18）、`mipBias`（TAAU）と `dlssMipBias`（差は常に 0.5）、`rcas`（`applied` / `sharpness` / `ms` = `GpuTimer::Upscale`）、`taaMs`、`historyVramBytes` |
| 設定 | `set_taa_v2` の `taauScale`（0.33..1）/ `rcasEnabled` / `rcasSharpness`（stops。0 = 最も強い）/ `mipBiasOffset` |
| C++ | `upscale::PlanRenderSizes`（大きさの計画。画面も撮影中のオフスクリーンもこの 1 関数）、`TaauMipBias`、`TaauGatherWeights`、`TaauAlpha`、`RcasLobe*`（`renderer/TaauMath.h`）。`TaaPass::Resize(dev, rW, rH, oW, oH)` / `SetTaauOutput` / `OutW` / `OutH` |

- 出力の画素の中心 `q = (o + 0.5) * (内部 / 表示)`（内部 px・角が 0）。画素 i の本当の位置は `i + 0.5 - jitter`。中心の内部画素 `i0 = floor(q + jitter)` の 3x3 を、距離 `d` の重み `exp(-2.29 (k d)²)` で再構成する。
  **設計の式は `k = 1`（内部 px の単位）。実装は `k = kTaauKernelScale = 1.5`**（`taa_torture_fx` の FLIP で 1.0 / 1.5 / 2.0 を比べ、1.0 は眠いので 1.5。2.0 は 1.5 と同等）。HLSL の `TAAU_KS` と C++ の定数は同じ値にすること。
- 混ぜる比率 `alpha = (1 - feedback) * saturate(W_center / W_ref)`（`W_ref` は d = 0.5 の重み）。履歴が無効 / 遮蔽解除は 1。リアクティブは内部解像度のままバイリニアで読む。
- 遮蔽解除は、期待の深度を前フレームの履歴の位置の 3x3 の [最小, 最大] と比べる。**奥へ外れた（手前の物が退いた）ときだけ**捨て、手前へ外れた（新しい面）のは動く画素だけ捨てる
  （内部 0.67 倍では細い線が位相ごとに当たったり外れたりするので、手前側で捨てると線が毎フレーム点線になる）。静止した細い形状（前フレームの近傍に深度の段差がある画素）は、履歴を近傍の箱へ切らない。
- ミップバイアス = `log2(内部 / 表示) + mipBiasOffset`（0.67 で約 -1.08。DLSS の `log2(r/d) - 1.0` より 0.5 段甘い）。`ReactiveMaskFeature` が `BeforeShadows` で張る。DLSS の作成中に TAA へ縮退したフレームは TAAU でも DLSS でもないので native v2 の値（`mipBiasOffset` のみ）へ戻る。
- ジッタの位相数 = `JitterPhaseCount(内部, 表示)`（0.67 で 18。`ApplicationRender.cpp` の RQ-C9）。
- **RCAS**（FidelityFX の RCAS。MIT。`third_party/NOTICE`）: TAAU の出力を可逆のトーンマップ `x / (1 + max(rgb))` の中で鮮鋭化して戻す（HDR のリニアへ直接かけない）。履歴は鮮鋭化しない（帰還させない）。
  書き込みは `RcasFeature`（`AfterUpscale`、帯 200）が `GpuTimer::Upscale` の中で行い、`TaaPass::Resolve` は RCAS の出力テクスチャの SRV を返す（`RcasFeature` が居ない環境では Resolve の中で書く）。
- VRAM（1080p・内部 1286x724）: 履歴 16.6MB x 2 + prevZ 4.1MB x 2 + RCAS の出力 16.6MB = 約 58MB。
- 計測（1080p・内部 1286x724、RTX 5060、窓なし）: `Taa` 0.26ms + `Upscale`（RCAS）0.06ms。
- 画質の比較: `node tools/bench/taau_eval.mjs`（参照 = 表示の 2 倍で 64 フレーム蓄積。要 `pip install flip-evaluator`）と `tools/bench/temporal_metrics.mjs --settings '{"upscaler":{"mode":"taau"}}'`。

## カラーパイプライン（Combine-LUT）と物理カメラ（W3-B4 / B5 / B6）

- **Combine-LUT**: 色の変換（ホワイトバランス → AP1 → ColorCorrect（全体 x シャドウ / ミッド / ハイライト）→ トーンマップ → 表示用の符号化）を 48^3 の 3D LUT（RGBA16F、約 864KB）へ焼き、ポストの uber パスは 1 回のサンプルで済ませる。
  再生成は鍵（`CombineLutKey`）が変わったときだけ（露出は LUT の後ろ側ではなく前に掛けるので鍵に入らない）。入力は 22 段のログ形（シェーパー。`shaders/post/ColorShaper.hlsli`）。
  `cgV2On` が OFF で `tonemapper < 6` のときは LUT を使わず従来の直接計算（既定の絵・保存・指紋は不変）。
- **CPU 基準**: `src/renderer/ColorPipeline.h`（`EvalDisplay`）。`shaders/post/CombineLut.hlsl` と式が一対一（片方を直したら両方）。`tests/color_pipeline_test.cpp` と `tests/tonemap_gpu_test.cpp`（GPU 対 CPU の ΔE2000）が見張る。
- **トーンマッパー ID**: 0 ACES / 1 AgX（簡易）/ 2 なし / 3 UE Filmic / 4 線形 / 5 PBR Neutral / **6 AgX 完全版**（`agxLook` 0 Base / 1 Punchy / 2 Golden）/ **7 Uno DRT**（`drtPeakNits`。独自の DRT。65^3 の表を `%LOCALAPPDATA%/UnoEngine/drtcache` に保存）。AgX の行列は `tools/color/agx_matrices.py` が出す。
- **V2 のポスト欄**（既定値のとき保存もハッシュもしない）: `cgV2On` / `wbMode`（0 白の補正 / 1 色温度）/ `wbTempK`（既定 6500）/ `wbTint` / `cc*`（`ccGlobal*` `ccShadows*` `ccMidtones*` `ccHighlights*` の saturation / contrast / gamma / gain / offset）/ `ccShadowsMax` `ccHighlightsMin` `ccHighlightsMax` / `agxLook` / `drtPeakNits` / `dofSensorHeightMm`。
- **物理カメラ**（`PhysicalCameraComponent`。付いていない / `enabled=false` は従来どおり）: `sensorW/H` [mm] / `focalMm` / `fStop` / `shutterS` / `iso` / `focusDist` / `drive*`。
  露出モード 3（「カメラ」）のとき `EV100 = log2(N^2 / t) - log2(ISO / 100)` を手動露出（モード 1）へ渡す。被写界深度は F 値・焦点距離・センサ高・合焦距離を渡す（DoF の ON / OFF は人の設定）。モーションブラー強度 = シャッター秒 x fps。
  描画の視野角は CameraComponent の `fovDegrees` のまま（連動しない。インスペクターの「画角を CameraComponent へ反映」で 1 回だけ書ける）。
  | 入口 | 内容 |
  |---|---|
  | MCP `get_physical_camera` / `set_physical_camera` | `entity` か `name`。set は指定した項目だけ更新（コンポーネントが無ければ付ける）。戻りに `ev100` と `vfovDeg` |
  | Lua `physicalCamera.get(name, key)` / `set(name, key, v)` / `ev100(name)` / `names()` | キー名は MCP と同じ |
<!-- ==== lane-B end ==== -->

<!-- ==== lane-C begin ==== -->
<!-- ==== lane-C end ==== -->

<!-- ==== lane-D begin ==== -->
<!-- ==== lane-D end ==== -->

---

*このドキュメントは `src/scripting/ScriptEngine.cpp` / `src/ecs/Components.h` / `src/main.cpp` / `docs/MCP.md` および各モジュールの公開ヘッダ（`src/**/*.h`）から抽出。API を追加・変更したら本ファイルも更新すること。*
