---@meta
-- ============================================================
--  Uno Engine — Lua API 型定義（LuaLS / EmmyLua アノテーション）
--  VSCode の Lua 拡張（sumneko.lua）がこれを読むと、エンジン API の
--  補完・ホバードキュメント・引数ヒント・型チェックが効くようになる。
--
--  ◆ 正（source of truth）: src/scripting/ScriptEngine.cpp
--      RegisterBindings / RegisterPhysicsBindings / RegisterEventsBinding
--  ◆ prelude 由来の高レベルヘルパー（actor / cameraFollow / FX / vfx …）は
--      dx12e-prelude.lua にある（正: LoadPrelude の kPrelude 文字列）
--  ◆ エンジン側で Lua API を追加・変更したら必ずこのファイルも更新すること
--
--  ※ このファイルは実行されない（---@meta 宣言済みの定義専用ファイル）
-- ============================================================

-- ============================================================
-- 型: Vec3 / Transform / Entity
-- ============================================================

---3次元ベクトル（DirectX::XMFLOAT3 のラッパー）
---@class Vec3
---@field x number
---@field y number
---@field z number
Vec3 = {}

---Vec3 を生成する
---```lua
---local v = Vec3.new(1, 2, 3)
---tf.position = Vec3.new(x, y, z)  -- 位置は Vec3 丸ごと代入が安全
---```
---@param x? number
---@param y? number
---@param z? number
---@return Vec3
function Vec3.new(x, y, z) end

---エンティティの変換情報
---@class Transform
---@field position Vec3 位置
---@field rotation Vec3 回転（オイラー角・度）
---@field scale Vec3 拡縮

---`e:hasComponent(...)` に渡せるコンポーネント型名
---@alias ComponentName
---| "Transform"
---| "NameTag"
---| "Tag"
---| "DataComponent"
---| "MeshRenderer"
---| "SkeletalAnimation"
---| "NodeAnimation"
---| "GridPlane"
---| "PointLight"
---| "DirectionalLight"
---| "SpotLight"
---| "Camera"
---| "Sprite2D"
---| "AudioSource"
---| "Gimmick"
---| "RigidBody"
---| "BoxCollider"
---| "SphereCollider"
---| "CapsuleCollider"
---| "ConvexHullCollider"
---| "CharacterController"
---| "LuaScript"
---| "ParticleEmitter"
---| "TrailRenderer"
---| "DecalComponent"
---| "Trigger"
---| "NetworkIdentity"
---| "NetworkTransform"
---| "UICanvas"
---| "UIRect"
---| "UIImage"
---| "UIText"
---| "UIButton"
---| "UISlider"
---| "UIToggle"
---| "UIScrollView"
---| "UILayout"
---| "UIAnimator"
---| "UIAnimPlayer"
---| "SpriteAnimator"
---| "PrefabLink"

---シーン内のエンティティ
---@class Entity
---@field name string エンティティ名（読み取り専用）
---@field id integer 数値 ID（events の data.source / data.other と同じ値。比べて「誰の出来事か」を判定する。読み取り専用）
---@field transform Transform Transform（読み書き可）
local Entity = {}

---有効なエンティティか（削除済み/未発見なら false）
---@return boolean
function Entity:isValid() end

---このエンティティの Lua コンポーネントの `self`（状態テーブル）を返す。別のコンポーネントの hp などを読む用。
---name は `"Health"`・`"Health.lua"`・`"components/Health.lua"` のどれでもよい（省略で付いている Lua コンポーネント）。
---無い・まだ OnStart 前・エラーで止まっているときは nil。
---```lua
---local h = enemy:getScript("Health")
---if h then h.hp = h.hp - 10 end
---```
---@param name? string
---@return table|nil self
function Entity:getScript(name) end

---相手の `OnMessage(self, name, ...)` を呼ぶ（その場ではなく、同じフレームの更新の最後にまとめて配信）。
---引数は number / string / boolean / Entity / Vec3 / 浅いテーブル（コピー）。相手に Lua コンポーネントが無ければ false。
---相手が OnMessage を持たないときは警告ログを 1 度だけ出して捨てる。
---@param name string メッセージ名
---@param ... any
---@return boolean sent
function Entity:send(name, ...) end

---親を付け替える。parent に nil で親なし。keepWorld（既定 true）= ワールドの位置・向き・大きさを保つ。
---自分や子孫を親にする（循環）・Transform が無いときは何もせず false。
---@param parent Entity|nil
---@param keepWorld? boolean
---@return boolean ok
function Entity:setParent(parent, keepWorld) end

---親（無ければ nil）
---@return Entity|nil
function Entity:getParent() end

---直接の子（Entity の配列。ヒエラルキーの並び順）
---@return Entity[]
function Entity:children() end

---破棄する（`scene:remove(e)` と同じ後始末: OnDestroy → 購読・タイマーの解除 → 削除）。
---delay（秒）を渡すとその秒数後（Play 停止で取り消し）。数値以外を渡すとエラー。
---**子孫も一緒に消す**（子 → 親の順。子にも OnDestroy が呼ばれ、消えた親を指す子は残らない）。`scene:remove(e)` も同じ。
---@param delay? number
function Entity:destroy(delay) end

---コンポーネントを持っているか。未知の型名は警告ログが出る
---@param type ComponentName
---@return boolean
function Entity:hasComponent(type) end

---スケルタルアニメをクリップ番号で再生（クロスフェード）
---@param clipIndex integer 0始まり
---@param blendDuration number クロスフェード秒
function Entity:playAnim(clipIndex, blendDuration) end

---スケルタルアニメをクリップ名で再生（クロスフェード）
---@param name string クリップ名
---@param blendDuration number クロスフェード秒
function Entity:playAnimByName(name, blendDuration) end

---アニメのループ ON/OFF
---@param loop boolean
function Entity:setLooping(loop) end

---スケルタルアニメの再生速度倍率（既定 1.0、2.0 で 2 倍速、0 で一時停止）。
---移動速度と足の同期に使う。
---@param speed number
function Entity:setAnimSpeed(speed) end

---アニメクリップ数
---@return integer
function Entity:getAnimCount() end

---アニメクリップ名を取得
---@param index integer 0始まり
---@return string
function Entity:getAnimName(index) end

--=============================================================================
-- カメラの出力先（レンダーターゲット）。Camera を持つエンティティで使う。
-- 材質のテクスチャに "rt:<name>" を指定する（scene:setMaterialTexture / シーン JSON）と、その絵が貼られる。
--=============================================================================

---カメラの出力先を名前付きオフスクリーン RT にする（既定 512x384・毎フレーム。大きさは 8..2048）。
---Play と配布ビルドだけ描く。同時に使えるのは 8 本まで。同じ名前のカメラが複数あれば先の 1 台だけが描く。
---@param name string
---@param width? integer
---@param height? integer
---@param everyNFrames? integer N フレームに 1 回だけ描く（既定 1）
function Entity:setRenderTarget(name, width, height, everyNFrames) end

---RT への描画を止める / 再開する（止めても最後の絵は貼られ続ける）。
---@param enabled boolean
function Entity:setRenderTargetEnabled(enabled) end

---N フレームに 1 回だけ描く（1 = 毎フレーム）。
---@param n integer
function Entity:setRenderTargetEvery(n) end

---出力先を外して RT を解放する（rt:<name> を貼った材質は黒になる）。
function Entity:clearRenderTarget() end

---設定と実行状態。無ければ nil。rendered = これまでに描いた回数、ready = RT が確保できている。
---@return {name:string, width:integer, height:integer, enabled:boolean, every:integer, rendered:number, ready:boolean}|nil
function Entity:getRenderTarget() end

--=============================================================================
-- アニメーションステートマシン（.animfsm / AnimatorController）
-- グラフの構造はアセット側。Lua が触るのはパラメータだけ。
-- AnimatorController が無いときは黙って no-op / 既定値を返す。
--=============================================================================

---FSM の float パラメータを書く（例 setAnimFloat("speed", 3.2)）
---@param name string
---@param value number
function Entity:setAnimFloat(name, value) end

---FSM の bool パラメータを書く
---@param name string
---@param value boolean
function Entity:setAnimBool(name, value) end

---FSM のトリガを立てる（1 回だけ。条件を満たした遷移が消費する）
---@param name string
function Entity:setAnimTrigger(name) end

---FSM の float パラメータを読む（無ければ 0）
---@param name string
---@return number
function Entity:getAnimFloat(name) end

---FSM の bool パラメータを読む（無ければ false）
---@param name string
---@return boolean
function Entity:getAnimBool(name) end

---現在のステート名（無ければ ""）
---@param layer integer? 省略で 0
---@return string
function Entity:getAnimStateName(layer) end

---現ステートの正規化時間 0..1（攻撃の当たり判定窓などに使う）
---@param layer integer? 省略で 0
---@return number
function Entity:getAnimNormalizedTime(layer) end

---ステートへ強制遷移（デバッグ / カットシーン用）
---@param stateName string
---@param blendDuration number? 省略で 0.2
function Entity:playAnimState(stateName, blendDuration) end

---レイヤー重み 0..1（上半身レイヤーのフェードイン等）
---@param layer integer
---@param w number
function Entity:setAnimLayerWeight(layer, w) end

---レイヤー重みを読む
---@param layer integer
---@return number
function Entity:getAnimLayerWeight(layer) end

--=============================================================================
-- フット IK（接地補正）。FootIK コンポーネントが要る。Play 中のみ動く。
--=============================================================================

---フット IK の効きを実行時に変える 0..1
---@param w number
function Entity:setFootIKWeight(w) end

---フット IK の効きを読む
---@return number
function Entity:getFootIKWeight() end

---フット IK のレイが地面に当たっているか
---@param rightFoot boolean? true で右足、省略/false で左足
---@return boolean
function Entity:isFootGrounded(rightFoot) end

---UIアニメクリップ(.uianim)を頭から再生する。UIAnimPlayer が無ければ自動で付く。
---clipPath 省略時は既に割り当てられているクリップを再生。
---@param clipPath string? assets 相対（例 "uianim/menu_open.uianim"）
function Entity:playUiAnim(clipPath) end

---UIアニメの再生を止める（姿勢はその場で固定）
function Entity:stopUiAnim() end

---UIアニメを任意時刻へシークする。再生中かどうかは変えない
---@param t number 秒（0..クリップの尺）
function Entity:setUiAnimTime(t) end

---UIアニメの再生速度。負の値で逆再生、0 で一時停止
---@param speed number
function Entity:setUiAnimSpeed(speed) end

---スプライトシート(.spranim)のシーケンスを頭から再生する。
---SpriteAnimator が無ければ自動で付く。同じ名前を再指定しても頭から再生し直す。
---@param seqName string シーケンス名（例 "run"）
function Entity:playSprite(seqName) end

---スプライト連番アニメの再生を止める
function Entity:stopSprite() end

---スプライトシートを差し替える（再生位置は 0 に戻る）
---@param sheetPath string assets 相対（例 "spriteanim/player.spranim"）
function Entity:setSpriteSheet(sheetPath) end

---ライト（PointLight / DirectionalLight / SpotLight）の統一プロキシ
---@class Light
---@field type "point"|"directional"|"spot" 種類（読み取り専用）
---@field id integer エンティティ ID（読み取り専用。Flicker のキーに使われる）
---@field intensity number 強さ
---@field color Vec3 色（読みは値コピー。補間中に from を掴んでも動かない）
---@field direction Vec3 向き（directional / spot のみ。書き込み時に正規化される）
---@field range number 距離（point / spot のみ。directional は 0）
---@field ambient number 環境光（directional のみ＝シーン全体）
---@field innerAngle number 内コーン角・度（spot のみ）
---@field outerAngle number 外コーン角・度（spot のみ）
---@field castShadows boolean 影を落とすか（point / spot のみ）
---注: 持っていない型のプロパティは「読むと既定値・書くと無視」。型分岐を書かなくてよい
local Light = {}

---@return boolean
function Light:isValid() end

---色を 3 数値で書く近道（Vec3 を作らずに済む）
---@param r number
---@param g number
---@param b number
function Light:setColor(r, g, b) end

---向きを 3 数値で書く近道（正規化される）
---@param x number
---@param y number
---@param z number
function Light:setDirection(x, y, z) end

---このエンティティのライト成分を返す。無ければ nil
---@return Light|nil
function Entity:light() end

---ライトを後付けする。既にあればそれを返す
---@param kind? "point"|"directional"|"dir"|"sun"|"spot" 既定 "point"
---@return Light
function Entity:addLight(kind) end

---付いているライト成分を全部外す（消灯ではなく削除＝CB 枠が空く）
function Entity:removeLight() end

---Camera コンポーネントの垂直 FOV（度）
---@return number
function Entity:getFov() end

---Camera コンポーネントの垂直 FOV を設定する（度）。
---ズームは毎フレーム絶対値で書く（renderer 側へ書いても翌フレームに戻る）。
---@param deg number
function Entity:setFov(deg) end

-- ============================================================
-- scene: エンティティの取得・生成・検索
-- ============================================================

---`scene:gimmicks()` が返す要素
---@class GimmickInfo
---@field e Entity
---@field name string
---@field kind string
---@field period number
---@field phase number
---@field amplitude number
---@field threshold number
---@field solid boolean
---@field deadly boolean

---@class Scene
local Scene = {}

---名前でエンティティを取得（見つからない場合も Entity は返る → `:isValid()` で確認）
---@param name string
---@return Entity
function Scene:findEntity(name) end

---モデル（gltf/fbx/obj）を生成
---@param name string
---@param modelPath string assets/ からの相対パス
---@param pos Vec3
---@param rot Vec3 オイラー角（度）
---@param scale Vec3
---@return Entity
function Scene:spawn(name, modelPath, pos, rot, scale) end

---平面（床）を生成
---@param name string
---@param pos Vec3
---@param size number
---@param grid boolean true でグリッド表示
---@return Entity
function Scene:spawnPlane(name, pos, size, grid) end

---箱を生成
---@param name string
---@param pos Vec3
---@param rot Vec3 オイラー角（度）
---@param scale Vec3
---@return Entity
function Scene:spawnBox(name, pos, rot, scale) end

---球を生成
---@param name string
---@param pos Vec3
---@param radius number
---@return Entity
function Scene:spawnSphere(name, pos, radius) end

---エンティティを削除
---@param entity Entity
function Scene:remove(entity) end

---数値 id（`entity.id` / events の `source` / `other`）から Entity を得る。
---世代つき: 削除されて id が使い回された別物は nil になる。
---@param id integer
---@return Entity|nil
function Scene:entityById(id) end

---名前が一致する、またはタグを持つエンティティを全部返す（Entity の配列。無ければ空）
---@param nameOrTag string
---@return Entity[]
function Scene:findAll(nameOrTag) end

---プレハブ（.prefab）を生成する。生成はフレーム境界で行われるので、その場では Entity が返らない。
---代わりに要求番号を返し、生成後にコールバック `cb(entity)` が呼ばれる（失敗は `cb(nil, 理由)`）。
---pos / rot は Vec3 かテーブル。パスは assets 相対（`..`・絶対パスは拒否）。
---```lua
---scene:instantiate("prefabs/enemy.prefab", Vec3(0, 1, 5), nil, function(e) e.transform.position.x = 3 end)
---```
---@param path string
---@param pos? Vec3
---@param rot? Vec3 オイラー角（度）
---@param cb? fun(entity: Entity|nil, err?: string)
---@return integer requestId
function Scene:instantiate(path, pos, rot, cb) end

---エンティティ総数
---@return integer
function Scene:getEntityCount() end

---UV タイリングを設定（**生成時に1回だけ**。GPU 同期を伴うため毎フレーム禁止）
---@param e Entity
---@param u number
---@param v number
function Scene:setUVScale(e, u, v) end

---頂点カラーで着色（**生成時に1回だけ**。GPU 同期を伴うため毎フレーム禁止。
---instanced メッシュは per-instance 色になり同期なし＝弾などはこちら）
---@param e Entity
---@param r number 0..1
---@param g number 0..1
---@param b number 0..1
function Scene:setColor(e, r, g, b) end

---Sprite2D::effectValue を書き換える（カスタムシェーダー(`shaderPath`)へ渡す汎用の進捗/強度値）。
---頂点属性として補間されるだけなので毎フレーム呼んでもGPU同期無しで安価（ディゾルブ演出の進捗送りなどに）。
---対象エンティティが Sprite2D を持たない場合は何もしない。
---@param e Entity
---@param value number 意味はシェーダー依存（例: 0..1 の消滅/出現進捗）
function Scene:setSpriteEffect(e, value) end

---MeshRenderer::effectValue を書き換える（カスタムシェーダーへ渡す汎用の進捗/強度値、
---Sprite2D::effectValue のメッシュ版）。ルート定数なので毎フレーム呼んでも安価
---（GPU同期・VB再生成なし、マテリアル/テクスチャには一切影響しない）。
---対象エンティティが MeshRenderer を持たない場合は何もしない。
---@param e Entity
---@param value number 意味はシェーダー依存（例: 0..1 の消滅/出現進捗）
function Scene:setMeshEffect(e, value) end

---Sprite2D::shaderParams を書き換える（カスタムシェーダーへ渡す汎用パラメーター4つ、TEXCOORD2）。
---effectValue と同じ頂点属性経路なのでバッチを壊さず毎フレーム呼んでも安価。
---対象エンティティが Sprite2D を持たない場合は何もしない。
---@param e Entity
---@param x number 意味はシェーダー依存
---@param y number
---@param z number
---@param w number
function Scene:setSpriteParams(e, x, y, z, w) end

---Sprite2D の不透明度（color.a）を書き換える（0..1）。半透明フェード演出用。毎フレーム可。
---@param e Entity
---@param alpha number 0..1
function Scene:setSpriteAlpha(e, alpha) end

---Sprite2D の uvMin/uvMax を直接指定する（アトラス切り出しの実行時切替）。
---連番アニメ（animFrames>0）が有効な間は描画時に上書きされるので効かない。
---@param e Entity
---@param u0 number
---@param v0 number
---@param u1 number
---@param v1 number
function Scene:setSpriteUV(e, u0, v0, u1, v1) end

---Sprite2D の UVスクロール速度（単位/秒）を設定する（溶岩表面・滝・背景ループ）。
---連番アニメ（animFrames>0）が有効な間はそちらが優先されて無視される。
---@param e Entity
---@param su number 横スクロール速度
---@param sv number 縦スクロール速度
function Scene:setSpriteScroll(e, su, sv) end

---Sprite2D の連番アニメ（スプライトシート）を設定する。テクスチャを cols x N のグリッドと
---みなし、frame = floor(t*fps) のセルを uvMin/uvMax の代わりに使う。
---**呼ぶたび再生位置が頭に戻る**＝攻撃モーション等の切替がこれ1発で書ける。
---```lua
---scene:setSpriteAnim(player, 8, 12, 8, 1)   -- 8コマ/12fps/横8列/シートの1行目(=walk行)
---scene:setSpriteAnim(player, 0, 0, 0, 0)    -- 停止して uvMin/uvMax 指定に戻す
---```
---@param e Entity
---@param frames integer 総フレーム数（0 で停止し UV 指定に戻る）
---@param fps number 再生速度（フレーム/秒。<=0 は 8 とみなされる）
---@param cols integer シートの列数（0 = frames と同じ = 横1行ストリップ）
---@param row integer シート内の開始行（複数アニメを行で並べたシート用）
function Scene:setSpriteAnim(e, frames, fps, cols, row) end

---Sprite2D の再生モードを設定する。再生位置は頭に戻る。
---@param e Entity
---@param mode integer 0=ループ 1=単発（最終フレームで停止） 2=往復（ピンポン）
function Scene:setSpriteAnimMode(e, mode) end

---Sprite2D の連番アニメを頭から再生し直す（設定は変えない）。
---@param e Entity
function Scene:restartSpriteAnim(e) end

---単発（animMode=1）の再生が終わったか。ループ/往復は常に false。
---爆発スプライトを消す / 次の行動へ進む判定に使う。
---```lua
---if scene:isSpriteAnimDone(explosion) then scene:remove(explosion) end
---```
---@param e Entity
---@return boolean
function Scene:isSpriteAnimDone(e) end

---MeshRenderer::shaderParams を書き換える（カスタムシェーダーへ渡す汎用パラメーター4つ。
---HLSL側は cbuffer PerObjectConstants の effectValue の後ろに float4 shaderParams; を足して読む）。
---ルート定数なので毎フレーム呼んでも安価。対象エンティティが MeshRenderer を持たない場合は何もしない。
---@param e Entity
---@param x number 意味はシェーダー依存
---@param y number
---@param z number
---@param w number
function Scene:setMeshParams(e, x, y, z, w) end

---メッシュの材質のテクスチャをインスタンス単位で差し替える。path に "rt:<name>" を渡すと、
---同じ名前の CameraRenderTarget を持つカメラの絵（テレビ・モニター・監視カメラ）が貼られる。
---emissive は貼っただけでは光らない（emissiveIntensity も要る）。submesh 省略 = 全サブメッシュ。
---@param e Entity
---@param slot string "albedo" | "normal" | "metalRoughness" | "emissive"
---@param path string assets 相対パス / "rt:<name>" / ""（上書きを外す）
---@param submesh? integer
---@return boolean
function Scene:setMaterialTexture(e, slot, path, submesh) end

---上書き中のテクスチャパス（無ければ ""）。
---@param e Entity
---@param slot string
---@param submesh? integer
---@return string
function Scene:getMaterialTexture(e, slot, submesh) end

---MeshRenderer の UVスクロール速度（uv/秒）を設定する（滝・溶岩・コンベア・流れる雲）。
---頂点は触らずルート定数へ積むだけなので毎フレーム呼んでも安価（VB再生成なし）。
---uvScaleU/V（UVタイリング）とは併用できる＝タイル済みの UV の上をスクロールする。
---既定の Forward / ForwardSkinned でのみ効く（カスタムシェーダーは自前で b2 を読む必要がある）。
---@param e Entity
---@param su number 横スクロール速度
---@param sv number 縦スクロール速度
function Scene:setMeshUvScroll(e, su, sv) end

---MeshRenderer の連番アニメを設定する（炎/水しぶき/爆発の板ポリ、アニメする看板やモニタ）。
---アルベドを cols x N グリッドとみなしてコマ送りする。有効時は UVタイリング/UVスクロールより優先。
---**呼ぶたび再生位置が頭に戻る**。UV 計算は Sprite2D / UIImage と同じ。
---@param e Entity
---@param frames integer 総フレーム数（0 で停止）
---@param fps number 再生速度（フレーム/秒）
---@param cols integer シートの列数（0 = frames と同じ = 横1行ストリップ）
---@param row integer シート内の開始行
function Scene:setMeshAnim(e, frames, fps, cols, row) end

---MeshRenderer の再生モードを設定する。再生位置は頭に戻る。
---@param e Entity
---@param mode integer 0=ループ 1=単発（最終フレームで停止） 2=往復（ピンポン）
function Scene:setMeshAnimMode(e, mode) end

---MeshRenderer の連番アニメが単発再生を終えたか（ループ/往復は常に false）。
---@param e Entity
---@return boolean
function Scene:isMeshAnimDone(e) end

-- --- ゲーム内UI（retained-mode、UICanvas/UIRect/UIImage/UIText/UIButton）操作 ---
-- UI要素はエディタ（Hierarchy の「UI」サブメニュー等）でツリーを組んで配置し、
-- 以下のヘルパーで実行時に値だけ書き換える。ボタンのクリックは `events:on` で受ける
-- （下の EventBus 節、および `docs/index.html` の「ゲーム内UI（コンポーネント方式）」参照）。
-- 要素が重なった場合は最前面だけが反応する（UIImage.raycastBlock=true（既定）がクリックを遮る。
-- UIText は遮らない。子要素がクリックを吸っても親ボタンへバブリングする）。

---UIText::text を書き換える（スコア・残機・メッセージ）。対象が UIText を持たない場合は何もしない。
---タイプライター（UIText.typewriterSpeed > 0）は文字列が変わると先頭から再生し直す＝会話送りがこれ1発で書ける。
---UIText.rich=true ならテキスト内のインラインタグがスパン装飾として解釈される:
---`[c=RRGGBB]色[/c]`・`[wave]うねり[/wave]`・`[shake]震え[/shake]`・`[rainbow]虹[/rainbow]`
---（入れ子なし・閉じ忘れは文末まで・不正/未知のタグはそのまま表示。wrap とは非両立＝wrap 優先。
---タイプライターの文字数はタグ除去後で数える）。
---```lua
---scene:setUiText(msg, "[c=ff5566]DANGER[/c] を [wave]避けろ[/wave]")
---```
---@param e Entity
---@param text string
function Scene:setUiText(e, text) end

---タイプライター速度（文字/秒）を設定して先頭から再生する。0 で無効＝即全表示（スキップに使える）。
---UTF-8 のコードポイント単位で1文字ずつ現れる（日本語も1文字ずつ）。Play 中のみ進む。
---```lua
---scene:setUiText(msg, "勇者は 荒野を 歩いていた……")
---scene:setUiTypewriter(msg, 20)   -- 20文字/秒
---```
---@param e Entity
---@param charsPerSec number 文字/秒。0 で即全表示
function Scene:setUiTypewriter(e, charsPerSec) end

---タイプライターが全文まで到達したか（会話の「クリックで次へ」判定用）。
---typewriterSpeed=0 や UIText 無しは true。
---```lua
---if keyPressed("SPACE") then
---  if scene:isUiTypewriterDone(msg) then nextLine()
---  else scene:setUiTypewriter(msg, 0) end   -- 途中なら全文表示へスキップ
---end
---```
---@param e Entity
---@return boolean
function Scene:isUiTypewriterDone(e) end

---UIText::text を読む。対象が UIText を持たない場合は空文字列を返す。
---@param e Entity
---@return string
function Scene:getUiText(e) end

---UI要素の色を書き換える（0..1）。UIImage を持っていればそちら優先、無ければ UIText。
---どちらも持たない場合は何もしない。
---@param e Entity
---@param r number 0..1
---@param g number 0..1
---@param b number 0..1
---@param a number 0..1
function Scene:setUiColor(e, r, g, b, a) end

---UI要素の表示/非表示を切り替える。UIRect を持っていればそちら（自身と子孫ごと隠れる）、
---UIRect が無く UICanvas のみ持つ場合（キャンバス自身）は UICanvas.visible を切り替える。
---@param e Entity
---@param visible boolean
function Scene:setUiVisible(e, visible) end

---UIImage::texturePath を差し替える（assets/ からの相対パス）。対象が UIImage を持たない場合は何もしない。
---@param e Entity
---@param path string assets/ からの相対パス
function Scene:setUiTexture(e, path) end

---UIImage の UVスクロール速度（uv/秒）を設定する。uvMax>1（タイル繰り返し）と併用すると
---流れるストライプ / 警告帯 / コンベアのパターンアニメになる。
---連番アニメ（animFrames>0）中と、9-slice / shape≠0 では無効。
---```lua
---scene:setUiUvScroll(warningStripe, 0.5, 0)
---```
---@param e Entity
---@param su number 横スクロール速度
---@param sv number 縦スクロール速度
function Scene:setUiUvScroll(e, su, sv) end

---UIImage の連番アニメ（スプライトシート）を設定する。テクスチャを cols x N のグリッドと
---みなしてコマ送りする（爆発/回復/レベルアップのエフェクト、常時回るローダー）。
---**呼ぶたび再生位置が頭に戻る**。有効中は uvMin/uvMax と uvScroll を無視し、
---9-slice / shape≠0 では無効。エディタ中もプレビュー再生する。
---```lua
---scene:setUiAnim(hitFx, 16, 12, 4, 0)   -- 4x4=16コマを 12fps で
---scene:setUiAnim(hitFx, 0, 0, 0, 0)     -- 停止して uvMin/uvMax 指定に戻す
---```
---@param e Entity
---@param frames integer 総フレーム数（0 で停止し UV 指定に戻る）
---@param fps number 再生速度（フレーム/秒。<=0 は 8 とみなされる）
---@param cols integer シートの列数（0 = frames と同じ = 横1行ストリップ）
---@param row integer シート内の開始行
function Scene:setUiAnim(e, frames, fps, cols, row) end

---UIImage の再生モードを設定する。再生位置は頭に戻る。
---単発=ヒット/回復の演出、往復=待機アイコンの呼吸、ループ=常時回るローダー。
---@param e Entity
---@param mode integer 0=ループ 1=単発（最終フレームで停止） 2=往復（ピンポン）
function Scene:setUiAnimMode(e, mode) end

---UIImage の連番アニメを頭から再生し直す（設定は変えない）。
---@param e Entity
function Scene:restartUiAnim(e) end

---UIImage の連番アニメが単発再生を終えたか（ループ/往復は常に false）。
---```lua
---if scene:isUiAnimDone(hitFx) then scene:setUiVisible(hitFx, false) end
---```
---@param e Entity
---@return boolean
function Scene:isUiAnimDone(e) end

---UIImage::fillAmount（表示割合 0..1）を設定する。HPバー/ゲージ用。
---クリップ方式なのでテクスチャ/9-slice/角丸すべてで「端から現れる」挙動になる
---（方向は Inspector の「Fill 方向」= UIImage.fillDir で設定）。
---```lua
---scene:setUiFill(hpBar, hp / maxHp)
---```
---@param e Entity
---@param amount number 0..1（範囲外はクランプされる）
function Scene:setUiFill(e, amount) end

---UIImage::fillAmount を返す。対象が UIImage を持たない場合は 0。
---@param e Entity
---@return number
function Scene:getUiFill(e) end

---UIRect::rotation（視覚回転・度・時計回り）を設定する。ピボット点回りに掛かり、
---子孫も一緒に回る。レイアウトは軸平行のまま。対象が UIRect を持たない場合は何もしない。
---```lua
---scene:setUiRotation(banner, -8)   -- ペルソナ風の斜めバナー
---```
---@param e Entity
---@param deg number 度（時計回り正）
function Scene:setUiRotation(e, deg) end

---UIRect::rotation を返す。対象が UIRect を持たない場合は 0。
---@param e Entity
---@return number
function Scene:getUiRotation(e) end

---UISlider の現在値（実値 minValue..maxValue）を返す。無ければ 0。
---値の変更はプレイヤー操作時に onChangeEvent（e.value = 実値）で通知される。
---```lua
---events:on("volumeChanged", function(e) audio:setMasterVolume(e.value) end)
---```
---@param e Entity
---@return number
function Scene:getUiSlider(e) end

---UISlider の値を設定する（minValue..maxValue へクランプ）。
---スクリプト起因の変更では onChangeEvent は発火しない（ハンドラの再帰防止）。
---@param e Entity
---@param v number
function Scene:setUiSlider(e, v) end

---UIToggle の状態を返す。無ければ false。
---切替はプレイヤー操作時に onChangeEvent（e.value = 1/0）で通知される。
---@param e Entity
---@return boolean
function Scene:getUiToggle(e) end

---UIToggle の状態を設定する（onChangeEvent は発火しない）。
---@param e Entity
---@param on boolean
function Scene:setUiToggle(e, on) end

---UIScrollView のスクロール量(px)を返す（x, y の2値）。無ければ 0, 0。
---@param e Entity
---@return number x
---@return number y
function Scene:getUiScroll(e) end

---UIScrollView のスクロール量(px)を設定する。翌フレームの描画で
---0..(コンテンツ−ビュー) にクランプされるので、大きい値を入れれば「一番下へ」になる。
---@param e Entity
---@param x number
---@param y number
function Scene:setUiScroll(e, x, y) end

---UI要素をトゥイーンで動かす（イージング付きアニメーション）。対象は UIRect 必須。
---`dx/dy` はレイアウト（UIRect offset）を実際に動かす＝終了位置でクリックも効く。
---`scale/alpha/rotate/color` は見た目だけ（自分と子孫にまとめて掛かる。レイアウトは不変）。
---`scaleX/scaleY` で非等方＝スカッシュ&ストレッチ/フリップ風（scale は両方へ）。
---`color={r,g,b}` は RGB 乗算の絶対目標値（1 超えで白フラッシュ。完了後も持続＝{1,1,1} へ戻して解除）。
---`shake` は振幅px の振動で duration かけて 0 へ減衰（shakeFreq=Hz、既定 24）。
---`fill` は UIImage.fillAmount を絶対目標値へ＝ゲージのなめらか増減（from は現在値）。
---`countTo` は UIText へ数字ロール（カウントアップ演出）。countFrom 省略時は現在テキストの
---数値解釈（＝連続加算が自然に繋がる）。countFmt は printf 書式（"%d"/"%05d"/"%.1f"）。
---`onComplete` は完了フレームに 1 回呼ばれる（SE 同期・演出チェーン用）。
---同時に複数指定でき、連続で呼べば重ねがけもできる。Play 中のみ動く。連打で重なりすぎる
---場面は scene:stopUiTweens(e) で打ち切ってから掛け直す。
---定番演出は uifx.punch / uifx.flash / uifx.countTo 等のワンライナーが楽（プレリュード参照）。
---```lua
----- メニューを右へ 200px、0.4秒 バウンスで
---scene:tweenUi(menu, { dx = 200, duration = 0.4, easing = "bounce" })
----- じわっと消す（消えた後もクリックは残るので hideUi と使い分け）
---scene:tweenUi(popup, { alpha = 0, duration = 0.3 })
----- ダメージで赤フラッシュ + 振動
---scene:tweenUi(hpBar, { color = {3, 0.3, 0.3}, duration = 0.1 })
---scene:tweenUi(hpBar, { color = {1, 1, 1}, duration = 0.25, delay = 0.1 })
---scene:tweenUi(hpBar, { shake = 10, duration = 0.4 })
----- HPゲージをなめらかに減らす
---scene:tweenUi(hpFill, { fill = 0.35, duration = 0.3, easing = "out" })
----- スコアの数字ロール（完了時に SE）
---scene:tweenUi(scoreText, { countTo = 12800, countFmt = "%06d", duration = 0.8,
---                           easing = "expo", onComplete = function() audio:playSFX("se/coin.wav") end })
----- ぺしゃんこから開く（フリップ風）
---scene:tweenUi(card, { scaleY = 1, duration = 0.35, easing = "back" })
---```
---@param e Entity|integer 対象（ボタンクリックの data.source をそのまま渡してもよい）
---@param params { dx?: number, dy?: number, scale?: number, scaleX?: number, scaleY?: number, alpha?: number, rotate?: number, color?: number[], shake?: number, shakeFreq?: number, fill?: number, countTo?: number, countFrom?: number, countFmt?: string, onComplete?: fun(), duration?: number, delay?: number, easing?: "linear"|"in"|"out"|"inOut"|"back"|"bounce"|"elastic"|"expo"|"inBack"|"inOutBack"|"quint"|"sine" }
function Scene:tweenUi(e, params) end

---進行中の tween を全部打ち切り、視覚値（拡縮/透明度/回転/カラー）を既定へ戻す
---（DOTween の Kill 相当。ボタン連打で tween が積み重なるのを防ぐ）。
---UIAnimator の出現/ループアニメには影響しない。
---@param e Entity|integer
function Scene:stopUiTweens(e) end

---UI要素を表示して、UIAnimator の出現アニメを最初から再生する
---（UIAnimator が無ければ setUiVisible(e, true) と同じ）。
---@param e Entity|integer
function Scene:showUi(e) end

---UI要素を出現アニメの逆再生で消す（自分と子孫ごと。消えた後はクリックも通らない）。
---UIAnimator が無い/出現アニメ「なし」なら即座に非表示。戻すのは showUi（setUiVisible では戻らない）。
---@param e Entity|integer
function Scene:hideUi(e) end

---Gimmick コンポーネント付き全エンティティをパラメータ付き配列で返す
---@return GimmickInfo[]
function Scene:gimmicks() end

---タグ一致エンティティの**名前**配列を返す（RTS の群選択など）
---```lua
---for _, name in ipairs(scene:queryByTag("enemy")) do local a = actor(name) end
---```
---@param tag string
---@return string[]
function Scene:queryByTag(tag) end

---XZ 矩形内（＋任意タグ）のエンティティ**名前**配列を返す（矩形選択）
---@param minX number
---@param minZ number
---@param maxX number
---@param maxZ number
---@param tag? string
---@return string[]
function Scene:queryInBox(minX, minZ, maxX, maxZ, tag) end

---太陽（最初の DirectionalLight）を Light で返す。無ければ nil
---@return Light|nil
function Scene:sun() end

---ライト本数と上限（point + spot の合計 1024 灯、1 クラスタ 128 灯。超えた分は無言で描画されない）
---@return { point: integer, spot: integer, directional: integer, total: integer, maxTotal: integer, maxPerCluster: integer, maxPoint: integer, maxSpot: integer }
function Scene:lightCount() end

---環境光（影の明るさ）。実体は DirectionalLight.ambient で、読みは最初の太陽から
---@return number
function Scene:getAmbient() end

---環境光を設定する（全 DirectionalLight へ書く）
---@param v number
function Scene:setAmbient(v) end

---リアルタイム影（CSM）が ON か
---@return boolean
function Scene:getShadowsEnabled() end

---リアルタイム影の ON/OFF。false で影パスごとスキップ
---@param b boolean
function Scene:setShadowsEnabled(b) end

---スカイボックス / IBL の設定
---@return { envMapPath: string, iblIntensity: number, skyboxIntensity: number, drawSkybox: boolean }
function Scene:getSkybox() end

---スカイボックス / IBL を設定する（渡したキーだけ上書き。envMapPath の実行時差し替えは非対応）
---@param t { iblIntensity?: number, skyboxIntensity?: number, drawSkybox?: boolean }
function Scene:setSkybox(t) end

---画面分割。0/1=解除、2..4=分割（クランプ）。区画 1=メインカメラ（フルポスト）、2..4=setSplitView のカメラ。
---n=2 は既定で左右、layout="rows" なら上下（layout は n=2 のみ有効）。3/4 は 2x2。区画の間は 2px。
---ゲームの絵のときだけ有効、Play 停止 / シーン切替で解除。
---@param n integer
---@param layout? "cols"|"rows"
function Scene:setSplitScreen(n, layout) end

---分割数（分割していなければ 0）
---@return integer
function Scene:getSplitScreen() end

---区画 i（2..4）のカメラ。位置→注視点、上は +Y。毎フレーム呼ぶ。
---区画 2..4 はトーンマップのみ（ブルーム / TAA / パーティクル無し）、影は区画 1 のものを読む。
---@param i integer 2..4
---@param px number
---@param py number
---@param pz number
---@param tx number
---@param ty number
---@param tz number
---@param fovDeg? number 縦 FOV（度）。既定 60
function Scene:setSplitView(i, px, py, pz, tx, ty, tz, fovDeg) end

---ゲーム矩形全体の物理 px（ui:text / ui:rect の座標系の大きさ）
---@return number w
---@return number h
function Scene:getViewSize() end

---区画 i（1..4）の矩形。ゲーム矩形の原点から見た ui 座標そのまま（2px の隙間込み）。
---分割なし / i が n 超過は全体 0,0,w,h
---@param i integer
---@return number x
---@return number y
---@return number w
---@return number h
function Scene:getSplitRect(i) end

---シーン（エンティティの生成・検索・クエリ）
---@type Scene
scene = nil

-- ============================================================
-- input: キーボード / マウス
-- ============================================================

---@class Input
local Input = {}

---キーが押されている間ずっと true
---@param vk integer KEY_* 定数
---@return boolean
function Input:isKeyDown(vk) end

---キーを押した瞬間だけ true
---@param vk integer KEY_* 定数
---@return boolean
function Input:isKeyPressed(vk) end

---非同期キー状態（GetAsyncKeyState 相当）
---@param vk integer KEY_* 定数
---@return boolean
function Input:isAsyncKeyDown(vk) end

---マウスキャプチャ中か
---@return boolean
function Input:isMouseCaptured() end

---マウスキャプチャ（カーソル拘束）の ON/OFF
---@param b boolean
function Input:setMouseCapture(b) end

---右クリック中か
---@return boolean
function Input:isRightMouseDown() end

---マウス X 移動量（視点操作用）
---@return number
function Input:getMouseDeltaX() end

---マウス Y 移動量（視点操作用）
---@return number
function Input:getMouseDeltaY() end

---指定パッドが接続されているか
---@param pad integer 0..3
---@return boolean
function Input:isPadConnected(pad) end

---接続中のパッド台数
---@return integer
function Input:getConnectedPadCount() end

---ゲームパッドボタンが押されている間ずっと true
---@param pad integer 0..3
---@param button integer PAD_* 定数
---@return boolean
function Input:isPadButtonDown(pad, button) end

---ゲームパッドボタンを押した瞬間だけ true
---@param pad integer 0..3
---@param button integer PAD_* 定数
---@return boolean
function Input:isPadButtonPressed(pad, button) end

---最後に操作したデバイス。切り替わると OnInputDeviceChanged(dev) が呼ばれる
---@return "keyboard"|"gamepad"
function Input:lastDevice() end

---ゲームパッドボタンを離した瞬間だけ true
---@param pad integer 0..3
---@param button integer PAD_* 定数
---@return boolean
function Input:isPadButtonReleased(pad, button) end

---左スティック X（デッドゾーン適用済み、-1..1）
---@param pad integer 0..3
---@return number
function Input:getPadLeftStickX(pad) end

---左スティック Y（デッドゾーン適用済み、-1..1）
---@param pad integer 0..3
---@return number
function Input:getPadLeftStickY(pad) end

---右スティック X（デッドゾーン適用済み、-1..1）
---@param pad integer 0..3
---@return number
function Input:getPadRightStickX(pad) end

---右スティック Y（デッドゾーン適用済み、-1..1）
---@param pad integer 0..3
---@return number
function Input:getPadRightStickY(pad) end

---左トリガー押し込み量（デッドゾーン適用済み、0..1）
---@param pad integer 0..3
---@return number
function Input:getPadLeftTrigger(pad) end

---右トリガー押し込み量（デッドゾーン適用済み、0..1）
---@param pad integer 0..3
---@return number
function Input:getPadRightTrigger(pad) end

---振動（motor は 0.0..1.0。left=低周波・強モーター、right=高周波・弱モーター）
---@param pad integer 0..3
---@param leftMotor number
---@param rightMotor number
function Input:setPadVibration(pad, leftMotor, rightMotor) end

---seconds 秒後に自動で振動を止める振動（ワンショット/パルス向け）
---@param pad integer 0..3
---@param leftMotor number
---@param rightMotor number
---@param seconds number
function Input:setPadVibrationTimed(pad, leftMotor, rightMotor, seconds) end

---カーソルの下に UI がある（暗幕やボタンがクリックを吸う）
---@return boolean
function Input:isUiCapturingMouse() end

---方向 / 決定入力を UI が使っている（フォーカスが UI に乗っている）。
---ゲーム側で `if input:isUiCapturingNav() then return end` のように自分で止めること
---@return boolean
function Input:isUiCapturingNav() end

---キーボード / マウス / ゲームパッド入力
---@type Input
input = nil

-- ============================================================
-- camera: アクティブカメラの低レベル操作
-- （通常は prelude の cameraFollow / cameraTPS / cameraLockOn を使う）
-- ============================================================

---@class Camera
local Camera = {}

---前後移動
---@param amt number
function Camera:moveForward(amt) end

---左右移動
---@param amt number
function Camera:moveRight(amt) end

---上下移動
---@param amt number
function Camera:moveUp(amt) end

---回転
---@param dyaw number
---@param dpitch number
function Camera:rotate(dyaw, dpitch) end

---@return Vec3
function Camera:getPosition() end

---@param v Vec3
function Camera:setPosition(v) end

---@return number
function Camera:getYaw() end

---@return number
function Camera:getPitch() end

---@param v number
function Camera:setYaw(v) end

---@param v number
function Camera:setPitch(v) end

-- ★以下の 4 つはエディタのフライ操作専用。これを読むのは EngineMode::Editor の
--   経路だけなので、Play 中や配布したゲームでは呼んでも何も起きない。
--   ゲーム内のマウス感度・移動速度は自前で持つこと。
---@return number
function Camera:getMoveSpeed() end

---@param v number
function Camera:setMoveSpeed(v) end

---@return number
function Camera:getMouseSensitivity() end

---@param v number
function Camera:setMouseSensitivity(v) end

---ワールド座標 → 正規化スクリーン座標（左上原点・0..1）。
---頭上のダメージ数値・名前表示などに（`ui:text(u*SCREEN_W, v*SCREEN_H, ...)`）
---@param x number
---@param y number
---@param z number
---@return number u, number v, boolean visible 背面/画面外は visible=false
function Camera:project(x, y, z) end

---アクティブカメラ
---@type Camera
camera = nil

-- ============================================================
-- audio: BGM / SE / 3D 空間オーディオ
-- ============================================================

---@class AudioSystem
local AudioSystem = {}

---BGM を再生。同じパスでも頭出しする（流し続けたいときは getCurrentBGM で判定して呼ばない）
---@param path string assets/ からの相対パス（例: "audio/bgm.wav"。.ogg は自動でストリーミング）
---@param loop? boolean ループ（既定 true）
---@param fade? number 今の曲からクロスフェードする秒（省略 = 即切り替え）
function AudioSystem:playBGM(path, loop, fade) end

---playBGM(path, loop, sec) と同じ（クロスフェード）
---@param path string
---@param sec? number 既定 2
---@param loop? boolean 既定 true
function AudioSystem:crossfadeBGM(path, sec, loop) end

---BGM のループ範囲（イントロ付きの曲に）
---@param startSec number
---@param endSec? number 省略 / 0 = 曲の終わりまで
function AudioSystem:setBGMLoopPoints(startSec, endSec) end

---いま流している BGM のパス
---@return string
function AudioSystem:getCurrentBGM() end

---@return boolean
function AudioSystem:isBGMPlaying() end

function AudioSystem:stopBGM() end
function AudioSystem:pauseBGM() end
function AudioSystem:resumeBGM() end

---再生中 BGM の位置を秒指定でジャンプ（ループ設定は維持。イントロスキップ等に）
---@param seconds number 曲頭からの秒数（曲長超過はループ内に丸め）
function AudioSystem:seekBGM(seconds) end

---BGM の再生速度倍率（ピッチ連動）。1=通常、0.5=半速+1オクターブ下。スローモ演出用
---@param ratio number 0.05〜2.0 にクランプ。playBGM で新曲開始時に 1.0 へ戻る
function AudioSystem:setBGMRate(ratio) end

---空間SFXのリスナー位置を上書き（プレイヤー中心の定位に）。毎フレーム呼ぶ想定
---@param x number
---@param y number
---@param z number
function AudioSystem:setListener(x, y, z) end

---2D 効果音を再生（撃ちっぱなし。ループ音を後で止めたいときは playSFXId）
---@param path string assets/ からの相対パス
---@param loop? boolean 既定 false
---@param vol? number 音量（既定 1.0）
function AudioSystem:playSFX(path, loop, vol) end

---ID を返す 2D 効果音（ループ音を stopVoice で止められる）
---@param path string
---@param loop? boolean 既定 false
---@param vol? number 既定 1.0
---@return integer id 世代つき（鳴り終わった後の古い ID は無視される）。失敗は -1
function AudioSystem:playSFXId(path, loop, vol) end

---ID を返す 3D 空間効果音
---@param path string
---@param x number
---@param y number
---@param z number
---@param minD number
---@param maxD number
---@param vol? number
---@param loop? boolean
---@return integer id
function AudioSystem:playSpatialId(path, x, y, z, minD, maxD, vol, loop) end

---汎用の再生口（バス指定つき）。pos を渡すと 3D 空間音、渡さなければ 2D
---```lua
---audio:play("audio/se/door.wav", { bus="sfx", volume=0.8, pos=Vec3.new(x,y,z), maxDistance=30 })
---```
---@param path string
---@param opts? AudioPlayOptions
---@return integer id 失敗は -1（上限に達して全部こちらより大事なときも -1）
function AudioSystem:play(path, opts) end

---長い環境音を OGG のままストリーミングで鳴らす（play{stream=true} と同じ。既定は ambience バス・ループ）
---@param path string
---@param opts? AudioPlayOptions 使われるのは bus / volume / pitch / loop / reverb / fadeIn / loopStart / loopEnd
---@return integer id
function AudioSystem:playStream(path, opts) end

---audio:play / playStream のオプション（全部省略可）
---@class AudioPlayOptions
---@field bus? string 既定は master 直下（playStream は "ambience"）。"sfx" "music" "ambience" "voice" "ui" か createBus したバス
---@field volume? number 既定 1
---@field pitch? number 既定 1
---@field loop? boolean 既定 false（playStream は true）
---@field priority? integer 0..255（大きいほど大事。既定 128）
---@field pos? Vec3Like 渡すと 3D 空間音
---@field minDistance? number 既定 1
---@field maxDistance? number 既定 30
---@field reverb? number リバーブ送りの倍率（既定 1）
---@field stream? boolean .ogg の 2D をストリーミング（既定 false）
---@field fadeIn? number
---@field loopStart? number 秒
---@field loopEnd? number 秒

---その 1 本を sec 秒かけて音量 target へ。止めない（ダッキング / 後からフェードイン）
---@param id integer
---@param target number 0..1
---@param sec number
function AudioSystem:fadeVoice(id, target, sec) end

---空間音源の位置を更新（動く物に音を追従させる）
---@param id integer
---@param x number
---@param y number
---@param z number
function AudioSystem:moveVoice(id, x, y, z) end

---その 1 本だけ止める（stopAllSFX の巻き添えを避ける）
---@param id integer
---@param fade? number 秒。音量を 0 まで下げてから止める（省略 / 0 = 即停止）
function AudioSystem:stopVoice(id, fade) end

---@param id integer
---@param priority integer 0..255
function AudioSystem:setVoicePriority(id, priority) end

---@param id integer
---@param volume number 0..1
function AudioSystem:setVoiceVolume(id, volume) end

---@param id integer
---@param ratio number 再生速度＝ピッチ 0.1..2.0
function AudioSystem:setVoicePitch(id, ratio) end

---まだ鳴っているか（仮想ボイス中も true）
---@param id integer
---@return boolean
function AudioSystem:isVoicePlaying(id) end

---ユーザー定義バス（サブミックス）を作る。既にあれば何もしない。入れ子 8 段まで。
---"editor" はエディタの UI 効果音用の予約名で作れない（警告ログ + false）
---@param name string
---@param parent? string 既定 "master"
---@return boolean
function AudioSystem:createBus(name, parent) end

---バス音量（master / music / sfx は setMasterVolume 等の別名）
---@param name string
---@param volume number 0..4（1 超は増幅）
function AudioSystem:setBusVolume(name, volume) end

---@param name string
---@return number volume 無いバスは 0
function AudioSystem:getBusVolume(name) end

---@param name string
---@param muted boolean
function AudioSystem:setBusMute(name, muted) end

---@param name string
---@return boolean
function AudioSystem:isBusMuted(name) end

---@param name string
---@param hz number 0 = 無し（上限は出力サンプルレート/6 ≒ 8kHz）
function AudioSystem:setBusLowpass(name, hz) end

---@param name string
---@return number hz
function AudioSystem:getBusLowpass(name) end

---バスのリバーブ送り量
---@param name string
---@param send number 0..1
function AudioSystem:setBusReverbSend(name, send) end

---@param name string
---@return number
function AudioSystem:getBusReverbSend(name) end

---バスごとの実ボイス上限（子孫のバスも数える）
---@param name string
---@param n integer 0 = 上限なし
function AudioSystem:setBusVoiceLimit(name, n) end

---@param name string
---@return integer
function AudioSystem:getBusVoiceLimit(name) end

---実ボイス（本当に XAudio2 で鳴らす本数）の全体上限。超えた分は優先度の低い順に仮想ボイスへ落ちる
---@param n integer 既定 32
function AudioSystem:setMaxVoices(n) end

---@return integer
function AudioSystem:getMaxVoices() end

---実ボイス / 仮想ボイス（音は出さず位置だけ進めている）の本数
---@return integer real
---@return integer virtual
function AudioSystem:getVoiceCount() end

---バスのメーター（フェーダー後の dBFS。-120 = 無音）
---@param name string
---@return number peakDb
---@return number rmsDb
function AudioSystem:getBusLevel(name) end

---バス名の一覧（親 → 子の順。master が先頭）
---@return string[]
function AudioSystem:getBuses() end

---スナップショット（バス設定の組）を定義する。値はバスのユーザー音量に掛ける補正
---```lua
---audio:defineSnapshot("chase", { music = {volume=1.0}, ambience = {volume=0.3}, sfx = {lowpass=1200} })
---```
---@param name string
---@param buses table<string, {volume?: number, db?: number, lowpass?: number}> バス名 → 補正（volume は線形 0..4、db でも書ける、lowpass は Hz・0 = 無し）
---@return boolean
function AudioSystem:defineSnapshot(name, buses) end

---スナップショットへ遷移する（"default" = 補正なし）。音量は線形、ローパスは対数で補間
---@param name string
---@param sec? number 既定 0.5
---@return boolean
function AudioSystem:setSnapshot(name, sec) end

---いまのスナップショット名
---@return string
function AudioSystem:getSnapshot() end

---@return string[]
function AudioSystem:getSnapshots() end

---AudioReverbZone の外で使う既定の響き（Play を止めると none に戻る）
---@param preset string getReverbPresets の名前。未知なら false
---@param wet? number 0..1（既定 0.35）
---@return boolean
function AudioSystem:setReverb(preset, wet) end

---@return string[]
function AudioSystem:getReverbPresets() end

---3D 空間効果音を再生（距離減衰）
---@param path string assets/ からの相対パス（モノラル前提）
---@param x number
---@param y number
---@param z number
---@param minD number 減衰開始距離
---@param maxD number 聞こえなくなる距離
---@param vol? number 音量（既定 1.0）
---@param loop? boolean ループ（既定 false）
---@return integer id 再生 ID（`playSpatialId` と同じ値。受け取らなくてもよい）
function AudioSystem:playSpatial(path, x, y, z, minD, maxD, vol, loop) end

---全 SE 停止
function AudioSystem:stopAllSFX() end

---@param v number 0..1
function AudioSystem:setMasterVolume(v) end

---@param v number 0..1
function AudioSystem:setBGMVolume(v) end

---@param v number 0..1
function AudioSystem:setSFXVolume(v) end

---@return number
function AudioSystem:getMasterVolume() end

---@return number
function AudioSystem:getBGMVolume() end

---@return number
function AudioSystem:getSFXVolume() end

---@return string[]
function AudioSystem:getBGMList() end

---@return string[]
function AudioSystem:getSFXList() end

---オーディオフォルダを再スキャン
function AudioSystem:rescan() end

---BGM / SE / 3D 空間オーディオ
---@type AudioSystem
audio = nil

-- ============================================================
-- display: 映像設定（オプション画面用）。set 系は即適用 + settings.json に保存され、
-- ゲームモード起動時に自動適用される（窓の形を変える設定はエディタでは適用しない）。
-- ★VSync だけは窓の形を変えないので、エディタでも保存・復元される。
-- ============================================================

---@class DisplayApi
local DisplayApi = {}

---垂直同期の ON/OFF
---@param b boolean
function DisplayApi:setVSync(b) end

---@return boolean
function DisplayApi:getVSync() end

---フレームレート上限（VSync OFF 時のみ有効。0=無制限）
---@param fps integer
function DisplayApi:setFpsLimit(fps) end

---@return integer
function DisplayApi:getFpsLimit() end

---画面モード切り替え
---@param mode "windowed"|"borderless"|"fullscreen"
function DisplayApi:setWindowMode(mode) end

---@return "windowed"|"borderless"|"fullscreen"
function DisplayApi:getWindowMode() end

---解像度変更（ウィンドウ=クライアントサイズ / フルスクリーン=ディスプレイモード。ボーダレス中は保存のみ）
---@param w integer
---@param h integer
function DisplayApi:setResolution(w, h) end

---現在の解像度（クライアント領域）
---@return integer w, integer h
function DisplayApi:getResolution() end

---プライマリモニタが対応する解像度一覧（昇順）
---@return {w:integer, h:integer}[]
function DisplayApi:getResolutions() end

---描画の内部解像度の倍率（0.25..1.0。保存しない）。変えると次フレームの先頭で RT を作り直す（時間履歴は捨てる）ので、頻繁には変えない。
---view-size・撮影の解像度にも掛かる。
---@param s number
function DisplayApi:setRenderScale(s) end

---現在の描画の内部解像度の倍率
---@return number
function DisplayApi:getRenderScale() end

---@type DisplayApi
display = nil

-- ============================================================
-- game: シーンをまたぐ状態とセーブスロット。
-- game.state は Play 開始で空・Stop で捨てる。数値・文字列・真偽・入れ子のテーブルだけ入れられる
-- （関数・Entity・循環参照は、保存・シーン切替の時点で名指しのエラー）。
-- 呼び方は `.`（`game.saveState("a")`。`:` ではない）。戻り値は (true) か (false, "理由")。
-- 保存先は settings.json と同じ場所の gamestate/<スロット>.json（スロット名は英数字と _ - の 64 文字まで）。
--
-- 任意のコールバック（定義したスクリプトだけ呼ばれる）:
--   function OnFixedUpdate(self, dt) end   -- 物理の固定ステップごと（Jolt を進める直前）。game.lua は OnFixedUpdate(dt)
--   function OnLateUpdate(self, dt) end    -- 全エンティティの OnUpdate の後。game.lua は OnLateUpdate(dt)
--   function OnContactEnter(self, other, contact) end  -- 非トリガー同士の接触の開始。other は Entity
--   function OnContactStay(self, other, contact) end   -- 触れている間、毎フレーム
--   function OnContactExit(self, other, contact) end   -- 離れたとき
--   contact = { point = Vec3, normal = Vec3（相手から自分へ向く）, impulse = number（Enter だけ。接触時の衝撃の概算） }
-- ============================================================

---@class GameApi
---@field state table  シーンを切り替えても残るテーブル
local GameApi = {}

---game.state をスロットへ保存する（一時ファイル→置き換え。壊れない）
---@param slot string
---@return boolean ok
---@return string? err
function GameApi.saveState(slot) end

---スロットを読んで game.state を差し替える（古い `local s = game.state` は別のテーブルになる）
---@param slot string
---@return boolean ok
---@return string? err
function GameApi.loadState(slot) end

---@param slot string
---@return boolean
function GameApi.hasState(slot) end

---@param slot string
---@return boolean deleted
function GameApi.deleteState(slot) end

---@type GameApi
game = nil

-- ============================================================
-- physics: 当たり判定・剛体・キャラクターコントローラ
-- ============================================================

---レイキャスト結果
---@class RaycastHit
---@field hit boolean 当たったか
---@field distance number 距離
---@field point Vec3 衝突点
---@field normal Vec3 法線
---@field entity Entity? 当たった相手（剛体・インスタンス群・キャラ）。無ければ nil
---@field fraction number 当たった距離の割合（0..1。distance / maxDist。キャストでは形状が動けた割合）
---@field layer integer 当たった相手のレイヤー（0..31。不明なら -1）

---クエリの共通オプション（raycast / raycastAll / 各キャスト / overlap の最後の引数）
---@class PhysicsQueryOpts
---@field mask? integer|string|(integer|string)[] 当たる相手のレイヤー。名前の配列 {"Enemy","Default"} / 名前 / ビット列。省略 = IgnoreRaycast 以外の全部（`layers.mask(...)` でも作れる）
---@field ignore? Entity|Entity[] 除外するエンティティ（剛体・インスタンス群・キャラ）
---@field triggers? boolean 予約（Trigger 部品は物理体を持たないので今は効果なし）
---@field all? boolean sphereCast / capsuleCast / boxCast: 当たった全部を距離順の配列で返す

---物理レイヤー（0..31 の名前つき。名前と衝突行列はプロジェクトの assets/physics_layers.json、エディタは「エンジン設定 > 物理レイヤー」）
---@class LayersApi
---@field count integer 32
---@field DEFAULT integer 0
---@field PLAYER integer 1
---@field ENEMY integer 2
---@field PROJECTILE integer 3
---@field TRIGGER integer 4
---@field IGNORE_RAYCAST integer 5
---@field name fun(i: integer): string レイヤー i の名前（無ければ ""）
---@field index fun(name: string): integer 名前から番号（無ければ -1。大文字小文字は区別しない・"Layer 7" も可）
---@field mask fun(...: integer|string): integer 名前・番号の並びからビット列を作る（`layers.mask("Enemy","Default")`）
---@field except fun(...: integer|string): integer 全レイヤーから指定を除いたビット列
---@field all fun(): integer 全レイヤーのビット列
---@field collides fun(a: integer|string, b: integer|string): boolean 2 つのレイヤーが衝突するか（衝突行列）
layers = {}

---@class PhysicsSystem
local PhysicsSystem = {}

---メッシュ頂点から Convex Hull コライダーを自動生成（既にコライダーがあればスキップ・最大256頂点）
---@param e Entity
function PhysicsSystem:autoCollider(e) end

---ボックスコライダーを追加（既にあればスキップ）
---@param e Entity
---@param hx number half extents X
---@param hy number half extents Y
---@param hz number half extents Z
function PhysicsSystem:addBoxCollider(e, hx, hy, hz) end

---球コライダーを追加（既にあればスキップ）
---@param e Entity
---@param radius number
function PhysicsSystem:addSphereCollider(e, radius) end

---カプセルコライダーを追加（既にあればスキップ）
---@param e Entity
---@param radius number
---@param halfHeight number
function PhysicsSystem:addCapsuleCollider(e, radius, halfHeight) end

---剛体を追加（既にあればスキップ）
---@param e Entity
---@param motionType integer MOTION_STATIC / MOTION_KINEMATIC / MOTION_DYNAMIC
---@param mass number 質量
function PhysicsSystem:addRigidBody(e, motionType, mass) end

---剛体を削除
---@param e Entity
function PhysicsSystem:removeRigidBody(e) end

---力を加える（継続的な押し）
---@param e Entity
---@param force Vec3
function PhysicsSystem:applyForce(e, force) end

---撃力を加える（瞬間的な衝撃・ジャンプやノックバック）
---@param e Entity
---@param impulse Vec3
function PhysicsSystem:applyImpulse(e, impulse) end

---@param e Entity
---@param vel Vec3
function PhysicsSystem:setVelocity(e, vel) end

---@param e Entity
---@return Vec3
function PhysicsSystem:getVelocity(e) end

---物理ボディの位置を直接セット
---@param e Entity
---@param pos Vec3
function PhysicsSystem:setPosition(e, pos) end

---レイキャスト
---```lua
---local hit = physics:raycast(origin, dir, 100)
---if hit.hit then log("距離:", hit.distance) end
---```
---キャラ（CharacterController）にも当たる。始点が自分のカプセルの中なら自分は無視される。
---@param origin Vec3
---@param dir Vec3
---@param maxDist number
---@param opts? Entity|PhysicsQueryOpts Entity なら従来どおりそのエンティティを無視。表なら {mask=, ignore=, triggers=}
---@return RaycastHit
function PhysicsSystem:raycast(origin, dir, maxDist, opts) end

---レイが貫く全部を距離順に返す（近い順）
---@param origin Vec3
---@param dir Vec3
---@param maxDist number
---@param opts? PhysicsQueryOpts
---@return RaycastHit[]
function PhysicsSystem:raycastAll(origin, dir, maxDist, opts) end

---球を dir へ動かして最初に当たる相手を返す（当たらなければ hit=false。opts.all=true なら全部の配列）
---@param origin Vec3 球の中心
---@param radius number
---@param dir Vec3
---@param maxDist number
---@param opts? PhysicsQueryOpts
---@return RaycastHit|RaycastHit[]
function PhysicsSystem:sphereCast(origin, radius, dir, maxDist, opts) end

---カプセル（両端の球の中心 p0 / p1 + 半径）を dir へ動かして最初に当たる相手を返す
---@param p0 Vec3
---@param p1 Vec3
---@param radius number
---@param dir Vec3
---@param maxDist number
---@param opts? PhysicsQueryOpts
---@return RaycastHit|RaycastHit[]
function PhysicsSystem:capsuleCast(p0, p1, radius, dir, maxDist, opts) end

---箱を dir へ動かして最初に当たる相手を返す
---@param center Vec3
---@param half Vec3 half extents
---@param rotation Vec3? 回転（度のオイラー。nil = 無回転）
---@param dir Vec3
---@param maxDist number
---@param opts? PhysicsQueryOpts
---@return RaycastHit|RaycastHit[]
function PhysicsSystem:boxCast(center, half, rotation, dir, maxDist, opts) end

---エンティティの物理レイヤーを変える（RigidBody / CharacterController）。番号 0..31 か名前
---@param e Entity
---@param layer integer|string
---@return boolean 物理体が無い・名前が無いときは false
function PhysicsSystem:setLayer(e, layer) end

---エンティティの物理レイヤー番号（物理体が無ければ 0）
---@param e Entity
---@return integer
function PhysicsSystem:getLayer(e) end

---ボックスと重なっているエンティティを列挙（相手の実形状で判定。キャラも含む）
---@param center Vec3
---@param half Vec3 half extents
---@param maxResults? integer 既定 32
---@param ignoreEntity? Entity 結果から除く
---@return Entity[]
function PhysicsSystem:overlapBox(center, half, maxResults, ignoreEntity) end

---球と重なっているエンティティを列挙（相手の実形状で判定。キャラも含む）
---@param center Vec3
---@param radius number
---@param maxResults? integer 既定 32
---@param ignoreEntity? Entity 結果から除く
---@return Entity[]
function PhysicsSystem:overlapSphere(center, radius, maxResults, ignoreEntity) end

---物理タイムステップを止める / 再開する
---@param p boolean
function PhysicsSystem:setPaused(p) end

---手動で 1 ステップ進める（pause 中の駒送り用）。Transform へも書き戻す（キネマティック・キャラも 1 ステップ進む）
---@param dt number
function PhysicsSystem:step(dt) end

---重力ベクトルを設定
---@param g Vec3
function PhysicsSystem:setGravity(g) end

---キャラクターコントローラを付与（既にあればスキップ。RigidBody と排他）
---@param e Entity
---@param radius number
---@param halfHeight number
function PhysicsSystem:addCharacterController(e, radius, halfHeight) end

---水平移動入力（world XZ の目標速度）。**毎フレーム呼ぶ**。呼ばないフレームは停止
---@param e Entity
---@param vx number
---@param vz number
function PhysicsSystem:move(e, vx, vz) end

---ジャンプ要求（接地中のみ有効）
---@param e Entity
---@param amount? number ジャンプ速度（省略/0以下なら既定 jumpSpeed）
function PhysicsSystem:jump(e, amount) end

---接地しているか
---@param e Entity
---@return boolean
function PhysicsSystem:isGrounded(e) end

---任意座標へ即テレポートする（復帰処理にはこれ）。
---CharacterController > RigidBody > Transform の優先で処理先を切り替え、CC は縦速度もリセットする。
---@param e Entity
---@param x number
---@param y number
---@param z number
function PhysicsSystem:warp(e, x, y, z) end

---物理（Jolt）: 当たり判定・剛体・キャラ操作
---@type PhysicsSystem
physics = nil

---静的（動かない床・壁）
MOTION_STATIC = 0
---キネマティック（スクリプトで動かす）
MOTION_KINEMATIC = 1
---動的（物理シミュレーションに任せる）
MOTION_DYNAMIC = 2

-- ============================================================
-- events: 疎結合イベントバス（Play 中のみ有効）
-- ============================================================

---@class EventBus
local EventBus = {}

---イベントを購読する。**Play 中のみ有効。`OnStart()` 内で登録すること**。
---Trigger の EmitEvent アクションもここに届く。物理接触は
---`engine.contact.enter` / `engine.contact.exit`（data.source / data.other にエンティティID）。
---UIButton は `onClickEvent` に設定した名前で release-inside 確定時に emit される
---（data.source にボタンのエンティティID。data は他キー無し）。
---コンポーネントの中で呼ぶとそのコンポーネントの購読になり、エンティティの削除・リロード・Play 停止で自動解除される。
---`opts.global = true` で所有者なし（Play 停止まで残る）。game.lua から呼んだものも所有者なし。
---@param name string イベント名
---@param fn fun(data: table) ハンドラ（data はテーブル。source/other（数値 id）と sourceEntity/otherEntity（Entity）があり得る）
---@param opts? { global?: boolean } `{ global = true }` で所有者なし
---@return integer id `events:off(id)` に渡す購読ID（失敗時 0）
function EventBus:on(name, fn, opts) end

---購読を個別解除（`on` が返した id）
---@param id integer
function EventBus:off(id) end

---イベントを発火（同期。ハンドラが全部返ってから戻る）。data は `{ key = val, ... }`。
---値は number / string / boolean に加えて **Entity・Vec3・浅いテーブル**（1 段のテーブルはコピーして渡す。
---受け手が書き換えても送り手や他の受け手に見えない。関数・userdata・入れ子のテーブルは警告して落とす）。
---`data.source` / `data.other` に Entity を入れると、受け手には `source` / `other`（数値 id）に加えて
---`sourceEntity` / `otherEntity`（Entity。`:isValid()` で生死を確認）が届く。
---@param name string
---@param data? table
function EventBus:emit(name, data) end

---全購読を解除（Play 開始時に自動 clear される）
function EventBus:clear() end

---疎結合イベントバス
---@type EventBus
events = nil

-- ============================================================
-- net: オンラインマルチプレイ（リッスンサーバー方式・ENetベース）
-- 接続イベントは events:on("net.clientConnected"|"net.clientDisconnected"|"net.hostStarted"|"net.disconnected", fn) で購読
-- ============================================================

---@class NetPlayerInfo
---@field id integer clientId（ホストは0）
---@field rtt integer 往復遅延(ms)
---@field bytesSent number 累積送信バイト数(概算)
---@field bytesReceived number 累積受信バイト数(概算)

---@class Net
local Net = {}

---リッスンサーバーとして待ち受け開始（自分もプレイヤーとして参加）
---@param port? integer 省略時は network.json の defaultPort
---@return string err 空文字列なら成功
function Net:host(port) end

---サーバーへ接続開始。**非同期**（成立/失敗は net.clientConnected / net.disconnected イベントで分かる）
---@param ip string
---@param port? integer 省略時は network.json の defaultPort
---@return string err 空文字列なら「試行開始できた」（接続成立を保証しない）
function Net:join(ip, port) end

---切断（サーバー/クライアントどちらでも呼べる）
function Net:disconnect() end

---@return boolean
function Net:isServer() end
---@return boolean
function Net:isClient() end
---@return boolean
function Net:isConnected() end

---自分の clientId（未接続時は0、ホストは常に0）
---@return integer
function Net:localClientId() end

---接続中のプレイヤー一覧
---@return NetPlayerInfo[]
function Net:players() end

---エンティティをネットワーク複製する（**サーバー専用**）。prefabPath は assets 相対
---（例 "prefabs/Player.prefab"）。実際の生成はフレーム境界(`net.spawned`イベントで分かる)。
---@param prefabPath string
---@param x number
---@param y number
---@param z number
---@param owner? integer 所有者clientId（省略時ホスト=0）
---@return integer netId 採番されたnetId（失敗時0）
---@return string err
function Net:spawn(prefabPath, x, y, z, owner) end

---ネットワーク複製エンティティを破棄する（**サーバー専用**。即時実行）
---@param entity Entity NetworkIdentityを持つエンティティ
---@return string err 空文字列なら成功
function Net:despawn(entity) end

---netId からエンティティを引く（`net.spawned`ハンドラ等から使う）
---@param netId integer
---@return Entity entity 見つからなければ isValid()==false
function Net:findByNetId(netId) end

---@class NetInputCommand
---@field moveX? number
---@field moveZ? number
---@field aimYaw? number
---@field aimPitch? number
---@field buttons? integer ゲーム定義ビットフラグ
---@field jump? boolean

---ローカル入力をサーバーへ送信する（**クライアント専用**）。毎フレーム(OnUpdate)呼ぶこと
---（呼ばなかったフレームは前回値が送られ続ける）
---@param input NetInputCommand
function Net:setInput(input) end

---@class NetInputState
---@field moveX number
---@field moveZ number
---@field aimYaw number
---@field aimPitch number
---@field buttons integer
---@field jump boolean

---entity(NetworkIdentityの`_owner`)の最新入力を読む（**サーバー専用**）
---@param entity Entity
---@return NetInputState
function Net:getInput(entity) end

---サーバーへRPC送信（**クライアント専用**）。引数は number/string/boolean/Vec3 のみ
---@param name string
---@vararg number|string|boolean|Vec3
---@return string err 空文字列なら成功
function Net:rpc(name, ...) end

---全クライアントへRPC送信（**サーバー専用**）
---@param name string
---@vararg number|string|boolean|Vec3
---@return string err
function Net:rpcAll(name, ...) end

---特定クライアントへRPC送信（**サーバー専用**）
---@param clientId integer
---@param name string
---@vararg number|string|boolean|Vec3
---@return string err
function Net:rpcClient(clientId, name, ...) end

---RPCハンドラを登録する。fn(senderClientId, ...)（senderは受信側から見た相手。
---クライアントが受ける場合は常にサーバー=0）
---@param name string
---@param fn fun(sender: integer, ...)
function Net:onRpc(name, fn) end

---127.0.0.1:port だけに bind する非ブロッキング UDP ソケットを開く（`0.0.0.0` や外部 IP には触れない）。
---ファイル経由の IPC（Defender / OneDrive が毎回走査する）の代わり。
---Play 停止・スクリプト再読込・GC で自動的に閉じる。`net.udpOpen(p)` でも `net:udpOpen(p)` でも呼べる。
---@param port integer 1024..65535
---@return UdpSocket|nil sock 使用中などで失敗すると nil
---@return string|nil err 失敗の理由
function Net:udpOpen(port) end

---`net.udpOpen` が返すループバック専用の UDP ソケット
---@class UdpSocket
local UdpSocket = {}

---次の 1 通。無ければ nil（ブロックしない）。1 通の上限は 64 KiB
---@return string|nil
function UdpSocket:recv() end

---溜まっている分をすべて読み捨て、最後の 1 通だけ返す（毎フレーム最新の入力だけ欲しいとき）。無ければ nil
---@return string|nil
function UdpSocket:recvLatest() end

---127.0.0.1:port へ送る。1 通 60 KiB まで（超える・閉じている・port が範囲外なら false）
---@param port integer 1..65535
---@param text string
---@return boolean
function UdpSocket:send(port, text) end

---閉じる（何度呼んでもよい）
function UdpSocket:close() end

---マルチプレイ（ENet, リッスンサーバー方式）
---@type Net
net = nil

-- ============================================================
-- ui: ゲーム内 HUD（即時モード・OnUpdate 内で毎フレーム呼ぶ / Play 中のみ）
-- 簡易/デバッグ用の即時 API。恒常的な UI（メニュー・HUD 一式）はエディタで組む
-- retained-mode の UICanvas/UIRect/UIImage/UIText/UIButton（上の Scene:setUi* 参照）を推奨。
-- ============================================================

---@class GameUi
local GameUi = {}

---テキストを描画（スコア・残機・メッセージ）
---@param x number ピクセル（SCREEN_W / SCREEN_H で調整）
---@param y number
---@param text string
---@param size? number フォントサイズ（既定 24）
---@param r? number 0..1（既定 1）
---@param g? number 0..1（既定 1）
---@param b? number 0..1（既定 1）
---@param a? number 0..1（既定 1）
function GameUi:text(x, y, text, size, r, g, b, a) end

---ボタンを描画。**押されたフレームで true** を返す（タイトルメニュー等）
---@param x number
---@param y number
---@param w number
---@param h number
---@param label string
---@return boolean pressed
function GameUi:button(x, y, w, h, label) end

---画像を描画
---@param x number
---@param y number
---@param w number
---@param h number
---@param path string assets/ からの相対パス
function GameUi:image(x, y, w, h, path) end

---塗りつぶし矩形（HP バー・パネル背景）
---@param x number
---@param y number
---@param w number
---@param h number
---@param r? number 0..1（既定 1）
---@param g? number 0..1（既定 1）
---@param b? number 0..1（既定 1）
---@param a? number 0..1（既定 1）
---@param rounding? number 角丸半径（既定 0）
function GameUi:rect(x, y, w, h, r, g, b, a, rounding) end

---ゲーム内 HUD（即時モード）
---@type GameUi
ui = nil

-- ============================================================
-- fx: 即時パーティクル / VFX（座標はワールド、色は 0..1、intensity>1 で白熱＝ブルームで光る）
-- ============================================================

---パーティクルの質感プリセット
---@alias FxKind
---| "glow" 柔らかい光球
---| "fire" fbm 炎（温度ランプ）
---| "smoke" 煙（既定で α ブレンド＝遮蔽）
---| "spark" 火花（速度ストレッチ向き）
---| "magic" 魔法
---| "electric" 放電
---| "lightning" 放電（別名）
---| "ring" 衝撃波リング
---| "shockwave" 衝撃波リング（別名）
---| "star" 閃光
---| "flare" 閃光（別名）
---| integer

---`fx:burst{}` / `fx:ring{}` のパラメータ（全て省略可）
---@class FxBurstParams
---@field x? number 発生位置 X（既定 0）
---@field y? number 発生位置 Y（既定 0.6）
---@field z? number 発生位置 Z（既定 0）
---@field count? integer 粒子数（既定 16）
---@field dx? number 放出方向 X（既定 0）
---@field dy? number 放出方向 Y（既定 1）
---@field dz? number 放出方向 Z（既定 0）
---@field spread? number 拡散 0..1（既定 1）
---@field speed? number 初速（既定 6）
---@field speedVar? number 速度ばらつき 0..1（既定 0.5）
---@field size? number 開始サイズ（既定 0.4）
---@field sizeEnd? number 終了サイズ（既定 0）
---@field sizeMid? number 中間サイズ（>=0 で 3 キー: start→mid→end）
---@field life? number 寿命秒（既定 0.6）
---@field lifeVar? number 寿命ばらつき 0..1（既定 0.3）
---@field r? number 開始色 R 0..1（既定 1）
---@field g? number 開始色 G 0..1（既定 1）
---@field b? number 開始色 B 0..1（既定 1）
---@field rMid? number 中間色 R（指定で 3 キー色）
---@field gMid? number 中間色 G
---@field bMid? number 中間色 B
---@field rEnd? number 終了色 R
---@field gEnd? number 終了色 G
---@field bEnd? number 終了色 B
---@field intensity? number HDR 強度（>1 で白熱・ブルーム発光。既定 3）
---@field gravity? number 重力（負で落下・正で上昇。既定 0）
---@field drag? number 空気抵抗（既定 1）
---@field up? number 上向きバイアス（既定 0）
---@field stretch? number 速度方向ストレッチ（火花の筋。既定 0）
---@field turbStrength? number カールノイズ乱流の強さ（煙/炎の揺らぎ。既定 0）
---@field turbFreq? number 乱流の周波数（既定 1）
---@field kind? FxKind 質感プリセット（既定 "glow"）
---@field blend? integer 0=加算 1=α（既定: smoke のみ 1）
---@field orient? "billboard"|"horizontal"|"vertical"|integer 粒子の向き（既定 "billboard"=カメラ正対。"horizontal"=水平/地面向き、"vertical"=垂直+Z正対。数値 0/1/2 も可。stretch>0 と gpu=true では無効）
---@field flicker? number 明滅の強さ 0..1（既定 0）
---@field flickerFreq? number 明滅の周波数（既定 18）
---@field distort? number >0 で歪みパーティクル（熱ゆらぎ/衝撃波）
---@field light? boolean true で明るい粒子上位をポイントライト化
---@field lightRange? number パーティクルライトの範囲（既定 3）
---@field onDeath? FxBurstParams 粒子の死亡位置に子バースト（サブエミッタ・1段のみ）
---@field ring? boolean onDeath 内で使用: 子をリング放出に
---@field gpu? boolean true で GPU パーティクル（compute・最大131072粒・加算専用）

---`fx:beam{}` のパラメータ
---@class FxBeamParams
---@field x0? number 始点 X
---@field y0? number 始点 Y
---@field z0? number 始点 Z
---@field x1? number 終点 X
---@field y1? number 終点 Y
---@field z1? number 終点 Z
---@field width? number 太さ（既定 0.3）
---@field r? number 0..1（既定 1）
---@field g? number 0..1（既定 1）
---@field b? number 0..1（既定 1）
---@field intensity? number HDR 強度（既定 6）
---@field life? number 寿命秒（既定 0.06。毎フレーム呼べば連続ビーム）
---@field kind? "energy"|"electric"|"lightning"|"fire"|integer ビーム種別（既定 "energy"）

---fx:spawn の当たり（.uvfx の events）
---@class FxHit
---@field name string 当たりの名前（例 "hit"）
---@field x number ワールド座標
---@field y number
---@field z number
---@field radius number 当たりの半径 m（scale を掛けた後）
---@field entity? Entity 出したエフェクトのエンティティ

---@class FxSpawnParams
---@field asset string プリセット名（例 "p_slash_arcane"）か assets 相対の .uvfx
---@field x? number
---@field y? number
---@field z? number
---@field yaw? number 度。エフェクトの前は +Z
---@field pitch? number 度
---@field roll? number 度
---@field scale? number 既定 1
---@field timeScale? number 再生速度（既定 1。当たりの時刻も一緒に変わる）
---@field life? number 消すまでの秒（省略 = エフェクトの長さ + 粒子が消えるまで。ループするものは消えない）
---@field lights? boolean 周りを照らすか（既定 true）
---@field screen? boolean 画面の揺れ・閃光などを効かせるか（既定 true）
---@field seed? integer 形の種（省略 = 出すたびに変わる）
---@field name? string エンティティ名
---@field onEvent? fun(hit: FxHit) 当たりの時刻に 1 回ずつ呼ばれる

---@class Fx
local Fx = {}

---.uvfx のエフェクト（斬撃・魔法陣・爆発など）を 1 回再生して、終わったら消す。Play 中だけ
---```lua
---fx:spawn{ asset="p_slash_arcane", x=p.x, y=p.y, z=p.z, yaw=90,
---          onEvent=function(hit) log(hit.name, hit.radius) end }
---```
---@param params FxSpawnParams
---@return Entity? 出したエンティティ（名前違いなどは nil と警告ログ）
function Fx:spawn(params) end

---使う前に、エフェクトを裏で用意しておく（止まらない）。終わったかは fx:isReady() で見る
---```lua
---fx:preload{ "p_slash_arcane", "fx/boss.uvfx" }
---```
---@param names string[] プリセット名か assets 相対の .uvfx
---@return integer 受け付けた数
function Fx:preload(names) end

---頼んだ用意が全部終わっていれば true
---@return boolean
function Fx:isReady() end

---再生中の .uvfx の速さを変える（1 = ふつう、0 = 止める）
---@param entity Entity
---@param speed number
---@return boolean Vfx を持たなければ false
function Fx:setTimeScale(entity, speed) end

---.uvfx の画面の反応（揺れ・閃光・暗転・放射ぼけ・色ずれ）の全体の強さ。Play の開始で 1 に戻る
---@param amount number 0..1
function Fx:setScreenAmount(amount) end

---画面の反応の全体の強さ（0..1）
---@return number
function Fx:getScreenAmount() end

---パーティクルを飛散放出
---```lua
---fx:burst{ x=px, y=1, z=pz, count=20, kind="fire", speed=6,
---          r=1, g=0.5, b=0.1, intensity=5, gravity=-3 }
---```
---@param params FxBurstParams
function Fx:burst(params) end

---リング状（水平円周）に放出（衝撃波）
---@param params FxBurstParams
function Fx:ring(params) end

---画面パルス（被弾演出・クロマ+放射ブラー）
---@param amt? number 強さ（既定 0.5）
function Fx:pulse(amt) end

---全パーティクルを消去
function Fx:clear() end

---ビーム（レーザー/稲妻/火柱）。寿命が短いので**毎フレーム呼ぶ**と連続した一本線になる
---```lua
---fx:beam{ x0=ax, y0=ay, z0=az, x1=bx, y1=by, z1=bz, kind="electric" }
---```
---@param params FxBeamParams
function Fx:beam(params) end

---シーンに【置いてある】ParticleEmitter を鳴らす（Inspector で組んだ多層エフェクトを好きな瞬間に出す）。
---Trigger の PlayEffect と同じ操作。見つからない / ParticleEmitter が無い / レイヤー名が違う場合は
---false を返して警告ログを出す
---```lua
---fx:play("Explosion")          -- 全レイヤー
---fx:play(enemy, "Sparks")      -- レイヤー名を指定
---```
---@param target string|Entity エンティティ名か Entity
---@param layerName? string 省略 = 全レイヤー
---@return boolean
function Fx:play(target, layerName) end

---置いてある ParticleEmitter の放出を止める（出ている粒は寿命で消える）
---@param target string|Entity
---@param layerName? string 省略 = 全レイヤー
---@return boolean
function Fx:stop(target, layerName) end

---ParticleEmitter のレイヤー名の一覧（名前が空なら "Layer 1" 等）。見つからなければ空
---@param target string|Entity
---@return string[]
function Fx:layers(target) end

---即時パーティクル放出（低レベル。プリセットは FX.* / vfx.play）
---@type Fx
fx = nil

-- ============================================================
-- グローバル関数: ログ / 永続ストア / シーン遷移
-- ============================================================

---ログ出力（情報）。任意個・任意型の引数を tostring でタブ区切り連結して
---エディタの**コンソールパネル**に出す（`[Lua]` 接頭辞）。Unity の Debug.Log 相当
---```lua
---log("hp:", hp, "pos:", tf.position.x)
---```
---@param ... any
function log(...) end

---プロジェクトの中のモジュールを読み込む。探す場所は `assets/modules/` → `assets/lib/` →
---`assets/scripting.json` の `modulePaths`。`.` も `/` も区切り（`require("math.vec")` = `modules/math/vec.lua`、
---無ければ `modules/math/vec/init.lua`）。1 度だけ実行して戻り値を覚える（return が無ければ true）。
---グローバルは全コンポーネントと共有。循環 require・`..`・絶対パス・`\`・ドライブ指定はエラー。
---モジュールを書き換えて保存すると、それを require しているコンポーネントがホットリロードされる（読み直しに失敗したら旧モジュールのまま）。
---空のファイルはエラー（キャッシュしない）。`Util` と `util` のように大文字小文字だけ違う名前は同じモジュール。
---@param name string
---@return any module
function require(name) end

---警告ログ（コンソールで黄色）
---@param ... any
function logWarn(...) end

---エラーログ（コンソールで赤・コンソールタブが自動で前面に出る）
---@param ... any
function logError(...) end

---log と同じ（引数を連結してエンジンのログへ出す）
---@param ... any
function print(...) end

---プロジェクトの既定トランジション（エディタのトランジション窓で選んだもの）でシーンを切り替える
---@param rel string assets/ からの相対パス
---@param dur? number 秒（省略で既定）
---@param opts? LoadScreenOptions ロード画面の上書き（この 1 回だけ有効）
function sceneTransition(rel, dur, opts) end

---フォーカスナビ（矢印 / D-pad + Enter/Space/A）へ初期フォーカスを与える。
---メニュー表示時に既定ボタンへ当てて、パッドですぐ操作できるようにする用。
---@param target Entity|integer エンティティまたは数値 id
function setUiFocus(target) end

-- ※ print(...) も log と同じ経路（コンソールパネル）に出るよう差し替え済み

---シーンをまたいで残る数値ストアに保存（スコア・タイムの受け渡し等）
---@param key string
---@param v number
function saveNum(key, v) end

---数値ストアから取得
---@param key string
---@param def? number 無いときの既定値（省略時 0）
---@return number
function loadNum(key, def) end

---ディスク永続の数値ストアに保存（settings.json。再起動しても残る。音量・設定の保存用）
---@param key string
---@param v number
function savePersist(key, v) end

---ディスク永続の数値ストアから取得
---@param key string
---@param def? number 無いときの既定値（省略時 0）
---@return number
function loadPersist(key, def) end

---シーンを即切替（フェード無し）
---@param rel string assets/ からの相対パス（例: "scenes/level1.json"）
---@param opts? LoadScreenOptions ロード画面の上書き（この 1 回だけ有効）
function loadScene(rel, opts) end

---@class LoadScreenOptions
---@field loading? string 様式: "gauge" | "keyart" | "minimal" | "custom"（image だけ指定すると keyart）
---@field image? string 背景の絵 1 枚（assets 相対。.. ・絶対パスは拒否）
---@field transition? integer|string 閉じる遷移（0..27 または "FadeBlack" など名前）
---@field openTransition? integer|string 開く遷移（現状は読むだけで、閉じると同じ種類を使う）
---@field tips? string|string[] ヒントの文章
---@field caption? string 文言
---@field minShow? number 最短表示（ミリ秒）

---シーンが参照するテクスチャ/モデルをキャッシュへ先読み（シーン切替はしない）
---タイトル等で次シーンを先読みしておくと遷移時のカクつきが消える
---★同期。読み終わるまで戻らないので、ロード画面からは preloadSceneAsync を使うこと
---@param rel string assets/ からの相対パス（例: "scenes/stage_select.json"）
function preloadScene(rel) end

---preloadScene の非同期版。1 フレーム 10ms ずつしか読まないので、
---読んでいる間も OnUpdate と描画が回り続ける＝ロード画面を動かしたままにできる。
---毎フレーム呼んでも安全（同じシーンの二重要求は無視される）
---@param rel string assets/ からの相対パス（例: "scenes/stage1.json"）
function preloadSceneAsync(rel) end

---preloadSceneAsync の進み具合。未要求／読み終わったときは 1
---@return number 0..1
function scenePreloadProgress() end

---preloadSceneAsync がいま読んでいるアセットの assets 相対パス（読んでいなければ ""）
---@return string
function scenePreloadCurrent() end

---preloadSceneAsync が最後まで済んだシーンか
---@param rel string assets 相対のシーンパス
---@return boolean
function isScenePreloaded(rel) end

---読んでいる先読みを取り消す（読み込み済みのアセットは残る）
function cancelScenePreload() end

---SceneFlow（sceneflow.json）の「次のシーン」へ
function nextScene() end

---ゲーム終了
function quit() end

-- --- time: 時間 API（'.' で呼ぶ。C++ 側コア。after/every 等の純Lua拡張はプレリュード参照）---

---@class TimeApi
time = {}

---スケール済み経過秒（setScale の影響を受ける。ポーズ中は止まる）
---@return number
function time.now() end

---実時間の経過秒（setScale の影響を受けない）
---@return number
function time.realtime() end

---スケール済みの今フレーム dt（秒）
---@return number
function time.dt() end

---実時間の今フレーム dt（秒）
---@return number
function time.realDt() end

---フレーム番号
---@return integer
function time.frame() end

---現在のタイムスケール
---@return number
function time.getScale() end

---タイムスケールを設定する。0=ポーズ、0.5=スローモ、2=早送り。
---OnUpdate に渡る dt 自体に掛かるので、既存スクリプトは無改修で追従する。
---UI アニメ(tweenUi/UIAnimator)は実時間で動く＝ポーズ中もポーズメニューは動く。
---@param s number 0 以上
function time.setScale(s) end

---エディタの「時間倍率」（ツールバーの 0.1〜4x。読み取り専用・1 フレームに 1 回更新）。
---Lua の dt・物理・アニメ・パーティクルにはエンジン側で掛け済み。time.setScale とは別で、最終的な dt は両方の積になる。
---配布ゲームでは常に 1。
---@type number
time.scale = 1

---デバッグ描画（Play 中のエディタだけ。配布ゲーム・ツールバーの「デバッグ描画」OFF・Editor では何もしないので、呼んだままで安全）。
---Lua 標準の debug ライブラリではない（getinfo などは無い）。
---色は {r,g,b}（0..1）。sec は表示秒（省略・0 = 1 フレーム。ゲーム時間で数える＝一時停止中は消えない）。depth=true で壁の裏に隠れる。
---本数の上限は線 20000 本・文字 256 個（超えた分は捨てる）。
---@class DebugDrawApi
debug = {}

---線分
---@param a Vec3|table
---@param b Vec3|table
---@param color? table {r,g,b}
---@param sec? number
---@param depth? boolean
function debug.line(a, b, color, sec, depth) end

---球（3 つの大円）
---@param center Vec3|table
---@param radius number
---@param color? table
---@param sec? number
---@param depth? boolean
function debug.sphere(center, radius, color, sec, depth) end

---箱（辺）。rot はオイラー角（度。Transform と同じ）、half は各軸の半分の大きさ。
---@param center Vec3|table
---@param half Vec3|table
---@param rot? Vec3|table
---@param color? table
---@param sec? number
---@param depth? boolean
function debug.box(center, half, rot, color, sec, depth) end

---矢印（from から to へ。鏃つき）
---@param from Vec3|table
---@param to Vec3|table
---@param color? table
---@param sec? number
---@param depth? boolean
function debug.arrow(from, to, color, sec, depth) end

---ワールド位置に文字（カメラの後ろでは出ない）
---@param pos Vec3|table
---@param msg string|number
---@param color? table
---@param sec? number
function debug.text(pos, msg, color, sec) end

---画面上に文字（ゲーム画面の左上からの px）
---@param x number
---@param y number
---@param msg string|number
---@param color? table
---@param sec? number
function debug.text2d(x, y, msg, color, sec) end

---フェード付きシーン切替
---@param rel string assets/ からの相対パス
---@param dur? number フェード秒（既定 0.6）
---@param opts? LoadScreenOptions ロード画面の上書き（この 1 回だけ有効。dur を省くときは nil を置く）
function fadeToScene(rel, dur, opts) end

---トランジション付きシーン切替
---@param rel string assets/ からの相対パス
---@param type integer 0=フェード 1=ワイプ 2=サークル 3=縦ワイプ
---@param dur? number 秒（既定 0.6）
---@param opts? LoadScreenOptions ロード画面の上書き（この 1 回だけ有効）
function transitionToScene(rel, type, dur, opts) end

-- ============================================================
-- グローバル定数
-- ============================================================

-- （ASSETS は廃止: 絶対パスを Lua へ見せない。ファイルは fs.read("assets 相対パス")）

---画面幅（ピクセル。リサイズで更新される）
---@type integer
SCREEN_W = nil

---画面高さ（ピクセル。リサイズで更新される）
---@type integer
SCREEN_H = nil

-- キーコード定数（input:isKeyDown / isKeyPressed に渡す。Win32 VK 値）
KEY_A = 65
KEY_B = 66
KEY_C = 67
KEY_D = 68
KEY_E = 69
KEY_F = 70
KEY_G = 71
KEY_H = 72
KEY_I = 73
KEY_J = 74
KEY_K = 75
KEY_L = 76
KEY_M = 77
KEY_N = 78
KEY_O = 79
KEY_P = 80
KEY_Q = 81
KEY_R = 82
KEY_S = 83
KEY_T = 84
KEY_U = 85
KEY_V = 86
KEY_W = 87
KEY_X = 88
KEY_Y = 89
KEY_Z = 90
KEY_0 = 48
KEY_1 = 49
KEY_2 = 50
KEY_3 = 51
KEY_4 = 52
KEY_5 = 53
KEY_6 = 54
KEY_7 = 55
KEY_8 = 56
KEY_9 = 57
KEY_SPACE = 32
KEY_SHIFT = 16
KEY_TAB = 9
KEY_ESCAPE = 27
KEY_ENTER = 13
KEY_UP = 38
KEY_DOWN = 40
KEY_LEFT = 37
KEY_RIGHT = 39
KEY_F1 = 112
KEY_F2 = 113
KEY_F3 = 114
KEY_RBUTTON = 2

-- ゲームパッドボタン定数（isPadButtonDown/Pressed/Released に渡す。値は XINPUT_GAMEPAD_* と同一）
PAD_DPAD_UP    = 0x0001
PAD_DPAD_DOWN  = 0x0002
PAD_DPAD_LEFT  = 0x0004
PAD_DPAD_RIGHT = 0x0008
PAD_START      = 0x0010
PAD_BACK       = 0x0020
PAD_LSTICK     = 0x0040
PAD_RSTICK     = 0x0080
PAD_LB         = 0x0100
PAD_RB         = 0x0200
PAD_A          = 0x1000
PAD_B          = 0x2000
PAD_X          = 0x4000
PAD_Y          = 0x8000

-- actions 用の定数（actions.bind / bindAxis に渡す）
MOUSE_LEFT   = 1
MOUSE_RIGHT  = 2
MOUSE_MIDDLE = 4
-- パッドの軸の番号（bindAxis の axis=）
PAD_LX = 0
PAD_LY = 1
PAD_RX = 2
PAD_RY = 3
PAD_LT = 4
PAD_RT = 5
-- パッドの軸の方向（bind の割り当て。"PAD_LX+" の文字列でも同じ。LT / RT は *_POS だけ）
PAD_LX_POS = 0x3001
PAD_LX_NEG = 0x3000
PAD_LY_POS = 0x3003
PAD_LY_NEG = 0x3002
PAD_RX_POS = 0x3005
PAD_RX_NEG = 0x3004
PAD_RY_POS = 0x3007
PAD_RY_NEG = 0x3006
PAD_LT_POS = 0x3009
PAD_RT_POS = 0x300B

-- デバイスが切り替わると OnInputDeviceChanged(dev) が呼ばれる（game.lua のグローバル関数。各スクリプトは OnInputDeviceChanged(self, dev)。dev は "keyboard" か "gamepad"）

-- ============================================================
-- アタッチスクリプトの規約（properties / OnStart / OnUpdate / self）
-- ============================================================

---`properties = { ... }` の各要素（Inspector に編集欄が出て / シーンに保存され /
---Play 時に `self.<name>` として注入される）
---@class ScriptProperty
---@field name string プロパティ名（self.<name> になる）
---@field type "float"|"int"|"bool"|"string"|"vec3"|"color"|"entity" 型（entity は他エンティティ名で参照、Play 時に Entity 解決）
---@field default any 既定値
---@field min? number スライダー下限
---@field max? number スライダー上限
---@field label? string Inspector 表示名

---スクリプト先頭で宣言する公開プロパティ（任意）
---```lua
---properties = {
---  { name="speed", type="float", default=6, min=0, max=20, label="移動速度" },
---}
---```
---@type ScriptProperty[]
properties = nil

---`OnStart(self)` / `OnUpdate(self, dt)` に渡される self。
---この .lua を貼ったエンティティ自身を指す。
---関数の上に `---@param self ScriptSelf` と書くと self. の補完が効く
---@class ScriptSelf
---@field entity integer エンティティ ID（u32）
---@field name string エンティティ名
---@field transform Transform 自分の Transform
---@field enabled boolean この LuaScript が有効か
---@field [string] any properties で宣言した値・自分で持たせた状態

---コンポーネントの任意コールバック `function OnDestroy(self) ... end`（定義すれば呼ばれる。グローバル関数の宣言ではない）。
---コンポーネントが外れる直前に 1 回: エンティティの削除・リロード・.lua の差し替え・Play 停止。
---self は旧インスタンス。UDP を閉じる・外部へ登録したものを外す用途。`events:on` / `time.after` / `time.every` /
---`task.spawn` の解除は自動なので書かなくてよい。**アプリ（ゲーム）の終了では呼ばれない**。game.lua には無い。
---@alias OnDestroyCallback fun(self: ScriptSelf)

---コンポーネントの任意コールバック `function OnReload(self) ... end`。**状態を保つホットリロード**
---（`assets/scripting.json` の `"hotReload": "preserve"`。新規プロジェクトの既定）で、保存した新しい版の .lua に定義があれば
---1 回呼ばれる（OnStart は呼ばれない）。self は引き継がれた同じテーブル。
---OnReload がある版へ差し替わるときは、`events:on` / `time.every` / `task.spawn` を**すべて解除**してから呼ぶ。
---OnStart で張っていたものは OnReload で張り直す（古い版の関数を握ったまま残らない）。
---OnReload が無い版のときは、既存の購読・タイマーはそのまま残る（古い版のコードで動き続ける。OnUpdate など毎回引く関数だけ新しくなる）。
---新しい版の構文エラー・実行時エラーのときは古い版が動き続け、エラーだけ記録される（そのリロードで新しく張ったタイマー・タスク・購読は取り消す）。
---OnReload の中のエラーでは新しい版の OnUpdate などが動き続け（エラー状態にはならず、次の保存も preserve）、エラーは get_script_errors の reloadFailed と Inspector に出る。
---OnStart で `self.util = require("util")` のように self に入れたモジュールは preserve では旧モジュールのまま。OnReload で取り直す。
---@alias OnReloadCallback fun(self: ScriptSelf)

-- ============================================================
-- fs: プロジェクトの中だけのファイル API（io / os / dofile / loadfile / require は使えない）
-- ============================================================

---プロジェクトの中だけのファイル読み書き。rel は '/' 区切りの相対パス
---（絶対パス・'..'・ドライブ指定・'\'・制御文字は拒否）。書き込みは "saves/" の中だけ。
---@class FsApi
fs = {}

---assets 相対（配布ゲームでは game.unopak の中）または "saves/..."（セーブ置き場）から読む。
---@param rel string
---@return string|nil text 読めなければ nil
---@return string|nil err
function fs.read(rel) end

---"saves/..." の中にだけ書ける（assets へは書けない。1 回 16MB まで）。
---@param rel string
---@param text string
---@return boolean ok
---@return string|nil err
function fs.write(rel, text) end

---@param rel string
---@return boolean
function fs.exists(rel) end

---名前の一覧（フォルダは末尾 '/'）。assets の一覧は開発中のみ（配布ゲームでは空）。
---@param rel string|nil
---@return string[]
function fs.list(rel) end

-- ============================================================
-- 共通の別名（nav / ai / Sequence などの引数で使う）
-- ============================================================

---Vec3 として読める値。Vec3 / `{x=,y=,z=}` / `{1,2,3}` のどれでも受ける（nav / ai の位置引数）
---@alias Vec3Like Vec3|{x:number,y:number,z:number}|number[]

---エンティティの指定。Entity / 数値 id / 名前 / self（self.entity）のどれでも受ける（nav.agent* / ai.brain）
---@alias EntityRef Entity|integer|string|ScriptSelf

-- ============================================================
-- nav: ナビメッシュ経路探索 / 群衆（正: src/scripting/ScriptEngineAi.cpp）
--   `nav.f(...)` でも `nav:f(...)` でも呼べる（先頭が nav テーブル自身なら読み飛ばす）。
--   ここでは docs の流儀に合わせて ':' で宣言している。焼く前（nav:ready() が false）は全 API が空 / false を返す。
--   ★毎フレーム findPath を全員ぶん呼ばないこと。追いかけるなら通路（nav:corridor）か群衆（nav:agent*）を使う。
-- ============================================================

---nav:raycastEx の戻り値
---@class NavRaycastResult
---@field status "clear"|"hit"|"startOffMesh"|"truncated" 判定不能（startOffMesh / truncated）を区別する
---@field hit boolean status == "hit"（壁に当たった）
---@field t number 当たった位置の線分上の割合（0..1）
---@field point Vec3 当たった位置（当たらなければ終点側）
---@field normal Vec3 当たった壁の法線
---@field ref integer 最後に通ったポリゴンの polyRef（焼き直すと無効）

---nav:findPathEx の戻り値
---@class NavPathResult
---@field status "complete"|"partial"|"failed" 経路の種類（partial は目標に一番近い所まで）
---@field points Vec3[] 折れ線（failed なら空）
---@field length number 水平方向の長さ（m）
---@field reached boolean status == "complete"

---nav:agentAdd / nav:agentSet に渡す群衆エージェントの設定（書いたキーだけ上書き）
---@class NavAgentParams
---@field radius? number 半径
---@field height? number 高さ
---@field maxSpeed? number 最高速度（m/s）
---@field maxAccel? number 最大加速度
---@field separation? number|boolean 数値なら分離の重み、boolean なら分離の ON/OFF
---@field queryRange? number 衝突を調べる範囲
---@field optimizeRange? number 経路の近道（見通し最適化）の範囲
---@field wallMargin? number 壁から離す距離
---@field slowDownRadius? number 目標の手前で減速を始める半径
---@field avoidance? boolean|integer 障害物回避。false で OFF、数値（0..3）で品質（数値を書くと ON）
---@field anticipateTurns? boolean 曲がり角を先読みして滑らかに曲がる
---@field optimize? boolean 見通し最適化の ON/OFF
---@field faceMovement? boolean 進行方向へ向きを合わせる
---@field turnRate? number 向きを変える速さ
---@field yOffset? number 足元から Transform へ足す高さ

---nav:agentState の戻り値
---@class NavAgentState
---@field pos Vec3 現在位置
---@field vel Vec3 速度
---@field desiredVel Vec3 望んでいる速度
---@field speed number 実際に進んだ水平の速さ（アニメの足に使う）
---@field state "none"|"pending"|"valid"|"failed"|"velocity" 移動の状態
---@field partial boolean 目標に届かない（一番近い所まで）経路か
---@field distance number 目標までの距離
---@field arrived boolean 到着したか
---@field target Vec3 目標位置
---@field neighbors integer 近くのエージェント数
---@field corners Vec3[] 通路の角（現在地から先）

---通路（パス・コリドー）。`nav:corridor(pos)` で作り、`setTarget` で A* を 1 回引いたあとは
---`corners` / `advance` / `move` を毎フレーム呼ぶ（A* をやり直さない）。
---@class NavCorridor
local NavCorridor = {}

---目標までの通路を A* で張る
---@param target Vec3Like
---@param radius? number 目標を探す水平半径
---@return "complete"|"partial"|"failed" status partial は一番近い所まで
function NavCorridor:setTarget(target, radius) end

---目標を少しだけ動かす（A* をやり直さず通路の末尾を伸ばす）。壁で止まったら false
---@param target Vec3Like
---@return boolean
function NavCorridor:moveTarget(target) end

---現在地を pos へ滑らせて動かす（通路の中で。壁は抜けない）
---@param pos Vec3Like
---@return Vec3 pos 実際の位置
function NavCorridor:move(pos) end

---通路に沿って dist メートル進める（角を順にたどる）
---@param dist number
---@param margin? number 壁の角から離す距離（既定 0）
---@return Vec3 pos 新しい位置
function NavCorridor:advance(dist, margin) end

---現在地から先の角（最後は目標）
---@param n? integer 最大個数（既定 4）
---@param margin? number 壁の角から離す距離（既定 0）
---@return Vec3[]
function NavCorridor:corners(n, margin) end

---見通せる所まで通路を近道する（障害物の多い広場で遠回りを直す）
---@param range? number 既定 8
function NavCorridor:optimize(range) end

---現在地をそのポリゴンへ置き直す（通路は空になる）
---@param pos Vec3Like
---@return boolean ok ナビ上に落とせたか
function NavCorridor:reset(pos) end

---@return Vec3
function NavCorridor:position() end

---@return Vec3
function NavCorridor:target() end

---現在地のポリゴンの polyRef
---@return integer
function NavCorridor:ref() end

---@return "none"|"complete"|"partial"|"failed" status none は目標未設定
function NavCorridor:status() end

---ナビメッシュを焼き直した後などで通路が無効になっていないか
---@return boolean
function NavCorridor:isValid() end

---通路の残りの長さ（m）
---@return number
function NavCorridor:length() end

---通路が通るポリゴン数
---@return integer
function NavCorridor:polyCount() end

---@class Nav
local Nav = {}

---ナビメッシュが焼けているか
---@return boolean
function Nav:ready() end

---位置を一番近い歩行面へ落とす
---@param pos Vec3Like
---@param radius? number 探す水平半径（既定は焼いた設定から自動）
---@return Vec3|nil pos 歩行面が無ければ nil
function Nav:sample(pos, radius) end

---A* + ファネルの折れ線。空テーブルなら経路なし。最後の点が to から離れていれば「そこまでしか行けない」
---@param from Vec3Like
---@param to Vec3Like
---@param radius? number
---@return Vec3[]
function Nav:findPath(from, to, radius) end

---壁に当たるまで直進（旧 API。false は「通れた」とは限らない＝始点が外でも false。新規は raycastEx）
---@param from Vec3Like
---@param to Vec3Like
---@return boolean blocked 壁に当たったか
---@return Vec3|nil point
function Nav:raycast(from, to) end

---壁で滑らせた移動先（壁の辺から少し内側に着地）。ナビが無ければ from のまま
---@param from Vec3Like
---@param to Vec3Like
---@return Vec3
function Nav:moveAlong(from, to) end

---点を含むポリゴンの参照（polyRef）。焼き直すと古い ref は無効
---@param pos Vec3Like
---@param radius? number
---@return integer|nil ref
---@return Vec3|nil pos
function Nav:locate(pos, radius) end

---@param ref integer
---@return boolean
function Nav:isValidRef(ref) end

---4 状態のレイ
---@param from Vec3Like
---@param to Vec3Like
---@param ref? integer 始点のポリゴン（渡すと位置を探し直さない）
---@return NavRaycastResult
function Nav:raycastEx(from, to, ref) end

---ref を持ち回る滑り移動
---@param from Vec3Like
---@param to Vec3Like
---@param ref? integer
---@return Vec3 pos
---@return integer ref
function Nav:moveAlongEx(from, to, ref) end

---経路の種類つき A*
---@param from Vec3Like
---@param to Vec3Like
---@param radius? number
---@return NavPathResult
function Nav:findPathEx(from, to, radius) end

---通路を作る（現在地は pos の下のポリゴン）。歩行面が無ければ nil
---@param pos Vec3Like
---@param radius? number
---@return NavCorridor|nil
function Nav:corridor(pos, radius) end

---エンティティを群衆に入れる。エンジンが 1/60 秒の固定ステップで動かし Transform へ書く。
---群衆のエンティティは親を持たないこと・CharacterController / 動的 RigidBody と併用しないこと。
---@param entity EntityRef
---@param params? NavAgentParams
---@return boolean ok ナビ未焼成・AI 無効なら false
function Nav:agentAdd(entity, params) end

---群衆から外す
---@param entity EntityRef
function Nav:agentRemove(entity) end

---目標へ動かす
---@param entity EntityRef
---@param pos Vec3Like
---@param speed? number 最高速度を上書き
---@return boolean
function Nav:agentMoveTo(entity, pos, speed) end

---速度で動かす（通路を使わない。プレイヤー操作の NPC 等）。y は無視される
---@param entity EntityRef
---@param vel Vec3Like
---@return boolean
function Nav:agentVelocity(entity, vel) end

---@param entity EntityRef
---@return boolean
function Nav:agentStop(entity) end

---設定を変える（書いたキーだけ）
---@param entity EntityRef
---@param params NavAgentParams
---@return boolean
function Nav:agentSet(entity, params) end

---@param entity EntityRef
---@return NavAgentState|nil state 群衆に入っていなければ nil
function Nav:agentState(entity) end

---ナビメッシュ（焼いた歩行面の上の経路探索 / 通路 / 群衆）
---@type Nav
nav = nil

-- ============================================================
-- ai: ゲーム AI（Brain）（正: src/scripting/ScriptEngineAi.cpp。docs/API_REFERENCE.md「ai」）
--   Brain コンポーネントは Play 中だけ動く。1/60 秒の固定ステップ・シード付き乱数で決定論
--   （math.random は Play ごとに種が変わるので使わない。b:random* を使う）。
-- ============================================================

---ai.brain の config / b:config{} のキー（書いたキーだけ上書き。未知のキーは警告ログ）
---@class AiBrainConfig
---@field enabled? boolean
---@field targets? string 狙う相手の指定（エンティティ名 / タグ）
---@field seed? integer 乱数のシード
---@field thinkInterval? number 行動を選び直す間隔（秒）
---@field hysteresis? number 今の行動を続けやすくする上乗せ
---@field minCommitTime? number 行動を変えずに続ける最低時間（秒）
---@field sightRange? number 視界の距離
---@field sightFov? number 視野角
---@field nearSense? number 視界外でも気づく近距離
---@field eyeHeight? number 目の高さ
---@field targetHeight? number 狙う相手の見る高さ
---@field confirmTime? number 見続けて「確認」になるまでの秒
---@field sightInterval? number 視覚判定の間隔（秒）
---@field hearingScale? number 聴覚の距離倍率
---@field occlusion? number 壁越しの音の減衰
---@field memoryTime? number 見失ったあと覚えている秒
---@field useCrowd? boolean 群衆で移動する
---@field agentRadius? number
---@field maxSpeed? number
---@field maxAccel? number
---@field separation? number
---@field wallMargin? number
---@field turnRate? number
---@field debugDraw? boolean シーンビューへ視界などを描く

---考慮事項（行動の点数の 1 項目）
---@class AiConsideration
---@field input string 黒板のキー（必須。例 "target.distance"）
---@field name? string 表示名
---@field min? number 入力の下限（既定 0）
---@field max? number 入力の上限（既定 1）
---@field default? number 黒板に無いときの値（既定 0）
---@field curve? "linear"|"quadratic"|"logistic"|"step"|"inverse"|"smooth" 既定 "linear"
---@field m? number カーブの係数
---@field k? number カーブの係数
---@field b? number カーブの係数
---@field c? number カーブの係数
---@field invert? boolean 点数を反転

---b:action の定義
---@class AiActionDef
---@field weight? number 重み（既定 1）
---@field cooldown? number 完了後に選ばない秒（update が "done" か true を返したとき）
---@field minDuration? number 最低継続秒
---@field considerations? AiConsideration[]
---@field enter? fun(b: AiBrain) 開始時
---@field update? fun(b: AiBrain, dt: number): (boolean|"done"|nil) 毎ステップ。"done" か true で行動の完了
---@field exit? fun(b: AiBrain) 終了時

---b:scores() の戻り値（最後の評価の内訳）
---@class AiScores
---@field chosen? string 選ばれた行動
---@field reason "none"|"best"|"hysteresis"|"commit"|"forced"|"noActions" なぜその行動か
---@field time number
---@field actions {name:string, score:number, final:number, bonus:number, weight:number, cooldown:number, considerations:{name:string, input:string, value:number, x:number, score:number, missing:boolean}[]}[]

---b:heard() の戻り値
---@class AiHeard
---@field pos Vec3
---@field loudness number
---@field age number 聞いてからの秒
---@field tag string
---@field occluded boolean

---Brain のハンドル（ai.brain で取る。状態は AiSystem が持つ）
---@class AiBrain
local AiBrain = {}

---行動を定義する（同じ名前なら置き換え）
---@param name string
---@param def AiActionDef
---@return integer index 行動の番号（1 始まり）
function AiBrain:action(name, def) end

---定義した行動をすべて消す
function AiBrain:clearActions() end

---黒板に書く
---@param key string
---@param value number|boolean|string|Vec3Like|Entity
function AiBrain:set(key, value) end

---黒板から読む
---@param key string
---@param def? any 無いときの値
---@return any
function AiBrain:get(key, def) end

---@param key string
---@return boolean
function AiBrain:has(key) end

---@param key string
function AiBrain:unset(key) end

---今の行動名
---@return string|nil
function AiBrain:current() end

---今の行動に入ってからの秒
---@return number
function AiBrain:timeInAction() end

---行動を強制する
---@param name string
---@return boolean
function AiBrain:force(name) end

---次のステップで行動を選び直す
function AiBrain:think() end

---なぜその行動か（reason と行動ごと・考慮事項ごとの内訳）
---@return AiScores
function AiBrain:scores() end

---群衆で目標へ動く
---@param pos Vec3Like
---@param speed? number 正なら最高速度も変える
---@return boolean
function AiBrain:moveTo(pos, speed) end

---@return boolean
function AiBrain:stop() end

---最高速度を変える
---@param speed number
function AiBrain:setSpeed(speed) end

---@param tol? number 許容距離（既定 0.5）
---@return boolean
function AiBrain:arrived(tol) end

---@return "none"|"pending"|"valid"|"failed"|"velocity"|"partial" state
function AiBrain:moveState() end

---@return number
function AiBrain:distanceToGoal() end

---実際に進んでいる水平の速さ
---@return number
function AiBrain:speed() end

---@return Vec3
function AiBrain:position() end

---シード付き乱数 0..1（Brain ごと・決定論）
---@return number
function AiBrain:random() end

---@param lo number
---@param hi number
---@return number
function AiBrain:randomRange(lo, hi) end

---@param lo integer
---@param hi integer
---@return integer
function AiBrain:randomInt(lo, hi) end

---center のまわり radius 以内のナビ上の点
---@param center Vec3Like
---@param radius number
---@return Vec3|nil pos 見つからなければ nil
function AiBrain:randomPoint(center, radius) end

---狙う相手を確認しているか（target.seen）
---@return boolean
function AiBrain:canSee() end

---@return Entity|nil
function AiBrain:target() end

---気づき度 0..1（1 で確認）
---@return number
function AiBrain:awareness() end

---最後に知っている相手の位置
---@return Vec3|nil
function AiBrain:lastKnown() end

---最後に見てからの秒（見ていなければ非常に大きい値）
---@return number
function AiBrain:lastSeenAge() end

---直近に聞いた音
---@return AiHeard|nil
function AiBrain:heard() end

---位置を「最後に知っている場所」として覚える
---@param pos Vec3Like
---@return boolean
function AiBrain:remember(pos) end

---記憶を消す
function AiBrain:forget() end

---自分の位置で音を出す（自分には聞こえない）
---@param radius number
---@param tag? string
function AiBrain:sound(radius, tag) end

---Brain コンポーネントの設定を書く
---@param t AiBrainConfig
function AiBrain:config(t) end

---@param key string AiBrainConfig のキー
---@return any
function AiBrain:getConfig(key) end

---@return Entity
function AiBrain:entity() end

---@return integer
function AiBrain:id() end

---@class AiApi
local AiApi = {}

---Brain のハンドルを取る（Brain が無ければ付ける）。Play 中だけ。
---@param target EntityRef
---@param config? AiBrainConfig
---@return AiBrain|nil
function AiApi.brain(target, config) end

---Brain を持つエンティティ（id 昇順）
---@return Entity[]
function AiApi.brains() end

---音を出す（EventBus の "ai.sound" を発火）
---@param pos Vec3Like
---@param radius number
---@param opts? {tag?: string, loudness?: number, source?: EntityRef}
function AiApi.emitSound(pos, radius, opts) end

---イベントを音に変える（.animfsm の clipEvents の足音など）
---@param eventName string
---@param radius number
---@param opts? {tag?: string, loudness?: number}
---@return boolean
function AiApi.soundOnEvent(eventName, radius, opts) end

---カーブの形を試す
---@param type "linear"|"quadratic"|"logistic"|"step"|"inverse"|"smooth"
---@param x number
---@param params? {m?: number, k?: number, b?: number, c?: number, invert?: boolean}
---@return number
function AiApi.curve(type, x, params) end

---ゲーム AI（Brain）
---@type AiApi
ai = nil

-- ============================================================
-- hw: 物理ハードウェア（Arduino / ESP32。正: ScriptEngine.cpp RegisterHardwareBindings / docs/HARDWARE.md）
--   設定は assets/hardware.json（無くても動く）。★`.` で呼ぶのは hw.device / hw.list の 2 つだけ。
-- ============================================================

---hw.device(name) が返すハンドル。名前だけ持ち、値は呼ぶたびに聞く。
---★connected / name は**プロパティ**なので `h.connected`（`h:connected()` ではない）
---@class HwDevice
---@field name string デバイス名
---@field connected boolean Ready（`@ready` を受けて使える）のとき true
local HwDevice = {}

---正規化値 0..1（校正・平滑済み）。宣言に min/max が無ければ生値。無い / 未接続なら 0
---@param ch string チャンネル名
---@return number
function HwDevice:get(ch) end

---生値（ダイヤルなら 0..4095 など）
---@param ch string
---@return number
function HwDevice:raw(ch) end

---押されているか（bool チャンネルは raw≠0（invert で反転）、数値は value≥0.5）
---@param ch string
---@return boolean
function HwDevice:down(ch) end

---このフレームで 0→1 になったか
---@param ch string
---@return boolean
function HwDevice:pressed(ch) end

---このフレームで 1→0 になったか
---@param ch string
---@return boolean
function HwDevice:released(ch) end

---出力チャンネルへ 0..1 の正規化値を書く。dangerous は maxValue で切られる。
---未接続・未宣言の ch は false。Play を止めると安全値へ戻る
---@param ch string
---@param v number
---@return boolean
function HwDevice:set(ch, v) end

---@class HwApi
local HwApi = {}

---デバイスのハンドル。hardware.json の name（または MCP hw_simulate で作った仮想デバイス）。
---無い名前でも返る（connected が false・値は 0）
---@param name string
---@return HwDevice
function HwApi.device(name) end

---全デバイス
---@return {name: string, connected: boolean, port: string}[]
function HwApi.list() end

---物理ハードウェア（Arduino / ESP32）
---@type HwApi
hw = nil

-- ============================================================
-- actions: キー割り当て（リマップ可能な入力。`.` で呼ぶ）
--   bind に渡せるのは キー(KEY_*) / マウス(MOUSE_*) / パッドのボタン(PAD_A など) / 軸の方向(PAD_LX_POS か "PAD_LX+")。
--   数値でも文字列でもよく、複数はリスト {KEY_SPACE, PAD_A} で渡す。軸アクションは bindAxis / axis / vector。
--   同じ (name, key) を何度 bind しても積み増さない（寄与は上書き）。
--   hardware.json の "actions" で割り当てた物理チャンネルも同じ名前で効く。
-- ============================================================

---@class ActionsApi
local ActionsApi = {}

---name に割り当てを足す（キー / マウス / パッドのボタン / パッドの軸の方向。複数はリスト）
---@param name string アクション名
---@param binding integer|string|table KEY_* / MOUSE_* / PAD_*（ボタン）/ PAD_LX_POS など、または "KEY_SPACE" "PAD_A" "PAD_LX+"、{"PAD_LX+", threshold=0.3}、{KEY_SPACE, PAD_A}
---@param x? number 寄与ベクトル（移動なら方向。省略時 (1,0,0)＝ボタン用。末尾の数値として渡す）
---@param y? number 省略時 0
---@param z? number 省略時 0
function ActionsApi.bind(name, binding, x, y, z) end

---軸アクションを定義する。actions.axis(name) が -1..1 を返す
---@param name string
---@param def {neg?: integer|string|table, pos?: integer|string|table, axis?: integer|string, deadzone?: number}
function ActionsApi.bindAxis(name, def) end

---軸アクションの値（-1..1。キーとスティックのうち絶対値が大きい方）
---@param name string
---@return number
function ActionsApi.axis(name) end

---2D の入力。bind の寄与 (x, y) と軸アクション "<name>.x" / "<name>.y" の合成。長さは最大 1（斜めを丸める）
---@param name string
---@return number x
---@return number y
function ActionsApi.vector(name) end

---今のデバイスに合ったボタン名（"Space" / "A" / "LS Right" / "Left Click"）。なければ空文字
---@param name string
---@return string
function ActionsApi.glyph(name) end

---割り当ての名前のリスト（{"KEY_SPACE", "PAD_A"}）。順番は rebind の番号
---@param name string
---@return string[]
function ActionsApi.bindings(name) end

---index（1 始まり）番目の割り当てを差し替える
---@param name string
---@param index integer
---@param binding integer|string|table
---@return boolean
function ActionsApi.rebind(name, index, binding) end

---いまの割り当てを %APPDATA% 側（ユーザーの上書き）へ保存する。配布ゲームでは save() と同じ
function ActionsApi.saveUserBindings() end

---押されているキーの寄与を合算して返す（移動ベクトル）
---@param name string
---@return number x
---@return number y
---@return number z
function ActionsApi.get(name) end

---いずれかのキーが押されているか
---@param name string
---@return boolean
function ActionsApi.down(name) end

---このフレームで押されたか
---@param name string
---@return boolean
function ActionsApi.pressed(name) end

---その名前の割り当てを消す
---@param name string
function ActionsApi.clear(name) end

---割り当てを全部消す
function ActionsApi.clearAll() end

---その名前に割り当たっているキー数
---@param name string
---@return integer
function ActionsApi.count(name) end

---現在の割り当てを input_bindings.json へ保存する（プレイヤーのリマップ結果を残す。ゲームのビルドにも同梱される）
function ActionsApi.save() end

---@type ActionsApi
actions = nil

-- ============================================================
-- save: セーブスロット（正: src/scripting/ScriptSaveBindings.cpp。`.` で呼ぶ）
--   保存先は配布 = %LOCALAPPDATA%/<ゲーム名>/saves、エディタ = <プロジェクト>/.dx12/saves。
--   スロットは 0 以上の整数か英数字と _ - だけの文字列（64 文字まで）。
-- ============================================================

---save.list / info / read が返すスロットの要約
---@class SaveInfo
---@field slot string
---@field ok boolean status == "ok"
---@field status "ok"|"missing"|"bad_json"
---@field savedAt? string UTC の ISO 8601
---@field savedAtLocal? string ローカル時刻（"YYYY-MM-DD HH:MM"）
---@field savedAtUnix? integer
---@field playTime? number 保存時のプレイ秒
---@field scene? string 保存時のシーン
---@field entities? integer 一緒に保存したエンティティ数
---@field meta? any write の opts.meta（一覧に出す章・場所・レベルなど）
---@field entitiesApplied? integer （read の戻りだけ）今のシーンへ戻したエンティティ数
---@field entitiesMissing? string[] （read の戻りだけ）見つからず戻せなかったエンティティ（guid か名前）

---save.write のオプション
---@class SaveWriteOptions
---@field entities? (Entity|string|integer)[] 状態を一緒に保存するエンティティ（Entity / 名前 / 数値 id）
---@field meta? table 一覧に出す任意の情報

---save.read のオプション
---@class SaveReadOptions
---@field applyEntities? boolean false でエンティティの状態を今のシーンへ戻さない（既定 true）
---@field adoptPlayTime? boolean false でプレイ時間をセーブの値へ合わせない（既定 true）

---@class SaveApi
local SaveApi = {}

---スロットへ保存する。data は Lua の値（テーブル可。関数などは飛ばされて警告ログ）
---```lua
---local ok, err = save.write(1, { hp = hp, pos = {x, y, z} }, { entities = { player }, meta = { chapter = 2 } })
---```
---@param slot integer|string
---@param data any
---@param opts? SaveWriteOptions
---@return boolean ok
---@return string|nil err 失敗の理由
function SaveApi.write(slot, data, opts) end

---スロットを読む。成功は `data, info`、失敗は `nil, err, info`（info.status で missing / bad_json を区別）
---```lua
---local data, info = save.read(1)
---if not data then log("読めない:", info) end   -- 失敗時は 2 番目が err 文字列
---```
---@param slot integer|string
---@param opts? SaveReadOptions
---@return any data 失敗は nil
---@return SaveInfo|string infoOrErr 成功は info、失敗は err 文字列
---@return SaveInfo|nil failInfo 失敗のときだけ
function SaveApi.read(slot, opts) end

---全スロットの要約
---@return SaveInfo[]
function SaveApi.list() end

---1 スロットの要約。無ければ nil
---@param slot integer|string
---@return SaveInfo|nil
function SaveApi.info(slot) end

---@param slot integer|string
---@return boolean
function SaveApi.exists(slot) end

---スロットを消す
---@param slot integer|string
---@return boolean
function SaveApi.delete(slot) end

---プレイ時間（秒）
---@return number
function SaveApi.playTime() end

---プレイ時間を base 秒から数え直す
---@param base? number 既定 0
function SaveApi.resetPlayTime(base) end

---セーブ置き場のフォルダ（UTF-8）
---@return string
function SaveApi.dir() end

---@type SaveApi
save = nil

-- ============================================================
-- Sequence: シーケンサー（.dxseq）の再生（Play 中のゲームから。`.` で呼ぶ）
--   assets/sequences/<name>.dxseq。既定の時計は実時間（time.setScale の影響を受けない）。
--   終わると events に "<name>:done" が飛ぶ。
-- ============================================================

---Sequence.play のオプション
---@class SequencePlayOptions
---@field rate? number 速度（負 = 逆再生。既定 1）
---@field loop? boolean|"loop"|"pingpong" 省略 = シーケンスの meta.loop（無ければ 1 回）
---@field from? number 開始位置（秒）
---@field clock? "real"|"game" 既定 "real"
---@field restoreOnEnd? boolean 終了時にタイムスケールとカットの選択を戻す（既定 true）
---@field delay? number 開始までの待ち（秒）

---@class SequenceApi
local SequenceApi = {}

---再生開始。同じシーケンスが再生中なら頭から入れ替える
---@param name string
---@param opts? SequencePlayOptions
---@return integer|nil id 失敗は nil
---@return string|nil err
function SequenceApi.play(name, opts) end

---止める。書いた timeScale は元へ戻すが、エンティティの値は戻さない
---@param name? string 省略か "*" で全部
---@return boolean
function SequenceApi.stop(name) end

---@param name string
---@return boolean
function SequenceApi.pause(name) end

---@param name string
---@return boolean
function SequenceApi.resume(name) end

---再生位置を秒で移す（イベントは発火しない）
---@param name string
---@param sec number
---@return boolean
function SequenceApi.seek(name, sec) end

---@param name string
---@return boolean
function SequenceApi.isPlaying(name) end

---長さ（秒）
---@param name string
---@return number|nil duration 無ければ nil
function SequenceApi.duration(name) end

---再生位置（秒）
---@param name string
---@return number|nil time 再生中でなければ nil
function SequenceApi.time(name) end

---@type SequenceApi
Sequence = nil

-- ============================================================
-- shader: カスタムシェーダーの自由枠を読み書きする（`.` で呼ぶ。ルート定数なので毎フレーム呼んでも安い）
--   割り当てただけでは effect も p1..p4 も全部 0。各値の意味はシェーダー自身のヘッダコメントにある。
-- ============================================================

---shader.get の戻り値
---@class ShaderParams
---@field path string 割り当て済みの .hlsl（無ければ ""）
---@field effect number
---@field p1 number shaderParams.x
---@field p2 number
---@field p3 number
---@field p4 number
---@field b1 number shaderParamsB.x
---@field b2 number
---@field b3 number

---shader.set に渡す項目（渡したものだけ書く）
---@class ShaderParamsPatch
---@field effect? number
---@field p1? number
---@field p2? number
---@field p3? number
---@field p4? number
---@field b1? number
---@field b2? number
---@field b3? number
---@field params? number[] {p1,p2,p3,p4} をまとめて
---@field paramsB? number[] {b1,b2,b3} をまとめて

---@class ShaderApi
local ShaderApi = {}

---@param target string|Entity エンティティ名か Entity（MeshRenderer を持つもの）
---@return ShaderParams|nil params 対象に MeshRenderer が無ければ nil
function ShaderApi.get(target) end

---渡した項目だけ書く。カスタムシェーダー未割り当てだと値は保存されるが誰も読まない（1 度だけ警告）
---```lua
---shader.set("Sea", { effect = 0.4 })
---```
---@param target string|Entity
---@param t ShaderParamsPatch
---@return boolean ok 対象に MeshRenderer が無ければ false
function ShaderApi.set(target, t) end

---@type ShaderApi
shader = nil

-- ============================================================
-- post / ssao / taa.v2: 設定を文字列キーで読み書きする（`.` で呼ぶ）
--   項目名は MCP の get_post_process / set_post_process 等と同一。名前の一覧は names() が返す。
--   Play 中に変えた値は Stop でシーンごと巻き戻る。Post.bloom = 0.8 のような糖衣は dx12e-prelude.lua 側。
-- ============================================================

---@class PostApi
local PostApi = {}

---1 項目を読む
---@param name string
---@return any value 不明名は nil
function PostApi.get(name) end

---1 項目を書く
---@param name string
---@param value any
---@return boolean ok 不明名・型違いは false（警告ログ）
function PostApi.set(name, value) end

---まとめて設定する
---```lua
---post.setMany{ bloomOn = true, bloom = 0.8, vignetteOn = true }
---```
---@param t table<string, any>
---@return integer applied 適用できた個数
function PostApi.setMany(t) end

---使える項目名の一覧（分からなくなったらこれを見る）
---@return string[]
function PostApi.names() end

---ポストプロセス
---@type PostApi
post = nil

---@class SsaoApi
local SsaoApi = {}

---@param name string enabled / radius / bias / intensity / power / sampleCount / blur など
---@return any value 不明名は nil
function SsaoApi.get(name) end

---@param name string
---@param value any
---@return boolean ok
function SsaoApi.set(name, value) end

---@param t table<string, any>
---@return integer applied
function SsaoApi.setMany(t) end

---@return string[]
function SsaoApi.names() end

---SSAO
---@type SsaoApi
ssao = nil

---TAA v2（quality = 1 で compute の TAA v2 になる。値は範囲に丸められる）
---@class TaaV2Api
local TaaV2Api = {}

---@param name string quality / disocclusionMode / reactiveEnabled / reactiveScale / reactiveThreshold / reactiveMax / disoccRelDepth / velFeedbackPx / stableGammaMin / stableFrames / mipBiasOffset / taauScale / rcasEnabled / rcasSharpness
---@return any value 不明名は nil
function TaaV2Api.get(name) end

---@param name string
---@param value number|boolean
---@return boolean ok
function TaaV2Api.set(name, value) end

---@param t table<string, number|boolean>
---@return integer applied
function TaaV2Api.setMany(t) end

---@return string[]
function TaaV2Api.names() end

---taa.v2 だけを持つ（TAA 本体の設定は MCP の get_taa / set_taa とエディタ）
---@class TaaApi
---@field v2 TaaV2Api
---@type TaaApi
taa = nil

-- physicalCamera: 物理カメラ（PhysicalCameraComponent）をエンティティ名と文字列キーで読み書きする（`.` で呼ぶ。W3-B6）
---@class PhysicalCameraApi
local PhysicalCameraApi = {}

---値を返す。エンティティが無い / コンポーネントが無い / キーが不明なら nil
---@param entityName string
---@param key string enabled / driveExposure / driveDof / driveMotionBlur / blades / sensorW / sensorH / focalMm / fStop / shutterS / iso / focusDist
---@return number|boolean|nil
function PhysicalCameraApi.get(entityName, key) end

---値を書く（コンポーネントが無ければ付ける）。範囲外は範囲へ丸める。成功で true
---@param entityName string
---@param key string
---@param value number|boolean
---@return boolean
function PhysicalCameraApi.set(entityName, key, value) end

---fStop / shutterS / iso から出した EV100（コンポーネントが無ければ 0）
---@param entityName string
---@return number
function PhysicalCameraApi.ev100(entityName) end

---@return string[]
function PhysicalCameraApi.names() end

---@type PhysicalCameraApi
physicalCamera = nil
