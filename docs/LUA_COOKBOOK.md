# Lua クックブック（貼れば動くレシピ）

プロパティ（`properties`）つきのコンポーネントと、その自動テストの組。**どれも新規プロジェクトを作ると `assets/components/` と `tests/` に入る**
（既にあるファイルは上書きしない）。エンティティに貼って、Inspector の値を変えるだけで使える。
テストは `DX12Engine.exe --lua-test <プロジェクト>`（または MCP `dx12_lua_test`）で走る。書き方は [SCRIPTING.md「Lua のテスト」](SCRIPTING.md)。

- 使い方: エンティティの Inspector で「スクリプトを付ける」→ `components/<名前>.lua`（または .lua を AssetBrowser からドラッグ）。値は Inspector の欄で変える。
- 部品どうしは**イベント**でつなぐ（`events:emit` / `events:on`）。たとえば TriggerZone の `zone_enter` を Door の `openEvent` にすれば、近づくと扉が開く。
- このページのコードは `src/project/LuaRecipes.cpp` と同じ中身で、`LuaRecipesTests` が「全部の `.test.lua` が通ること」と「このページに同じコードが載っていること」を毎回確かめる。

## 回転（Rotator）

指定した軸でくるくる回す。`startEvent` を決めると、そのイベントが来てから回り始める。
使いどころ: ゆっくり回る看板・コイン・風車。ボタンを押したら回り出す仕掛け。

`components/Rotator.lua`

```lua
-- 回転: 指定した軸でくるくる回す。startEvent を決めると、そのイベントが来てから回り始める
properties = {
  { name = "speed",      type = "float",  default = 90.0, min = -720.0, max = 720.0, label = "回転速度(度/秒)" },
  { name = "axis",       type = "vec3",   default = {0.0, 1.0, 0.0}, label = "回転軸" },
  { name = "startEvent", type = "string", default = "", label = "開始イベント(空なら最初から回る)" },
}

function OnStart(self)
  self.running = (self.startEvent == "")
  if not self.running then
    events:on(self.startEvent, function() self.running = true end)
  end
end

function OnUpdate(self, dt)
  if not self.running then return end
  local t = self.transform
  t.rotation = Vec3.new(t.rotation.x + self.axis.x * self.speed * dt,
                        t.rotation.y + self.axis.y * self.speed * dt,
                        t.rotation.z + self.axis.z * self.speed * dt)
end
```

`tests/Rotator.test.lua`

```lua
describe("Rotator", function()
  test("速度 × 時間だけ回る", function()
    local e = spawn("R", "components/Rotator.lua", { speed = 90, axis = { 0, 1, 0 } })
    seconds(1)
    expect(e.transform.rotation.y):toBeNear(90, 0.5)
    expect(e.transform.rotation.x):toBeNear(0)
  end)

  test("startEvent が来るまで回らない", function()
    local e = spawn("R", "components/Rotator.lua", { speed = 90, startEvent = "go" })
    seconds(1)
    expect(e.transform.rotation.y):toBeNear(0)
    emit("go")
    seconds(1)         -- 届いた次のフレームから回る（1 フレームぶんの誤差を許す）
    expect(e.transform.rotation.y):toBeNear(90, 2)
  end)
end)
```

## 追従（Follower）

名前で指定した相手に水平に近づき、`stopDistance` で止まる。
使いどころ: 付いてくる仲間・追いかけてくる敵（経路探索はしない。壁は避けない）。

`components/Follower.lua`

```lua
-- 追従: 名前で指定した相手に向かって水平に近づき、stopDistance で止まる
properties = {
  { name = "targetName",   type = "string", default = "Player", label = "追う相手の名前" },
  { name = "speed",        type = "float",  default = 3.0, min = 0.0, max = 50.0, label = "速さ(m/秒)" },
  { name = "stopDistance", type = "float",  default = 1.5, min = 0.0, max = 50.0, label = "止まる距離(m)" },
}

function OnUpdate(self, dt)
  local target = scene:findEntity(self.targetName)
  if not target or not target:isValid() then return end
  local p  = self.transform.position
  local tp = target.transform.position
  local dx, dz = tp.x - p.x, tp.z - p.z
  local dist = math.sqrt(dx * dx + dz * dz)
  if dist <= self.stopDistance or dist < 0.000001 then return end
  local move = math.min(self.speed * dt, dist - self.stopDistance)
  self.transform.position = Vec3.new(p.x + dx / dist * move, p.y, p.z + dz / dist * move)
end
```

`tests/Follower.test.lua`

```lua
describe("Follower", function()
  test("相手に近づき、stopDistance で止まる", function()
    local goal = spawn("Goal")
    goal.transform.position = Vec3.new(10, 0, 0)
    local f = spawn("F", "components/Follower.lua", { targetName = "Goal", speed = 5, stopDistance = 2 })
    seconds(1)
    expect(f.transform.position.x):toBeNear(5, 0.1)
    seconds(3)
    expect(f.transform.position.x):toBeNear(8, 0.01)   -- 10 - 2 で止まる
  end)

  test("相手がいなければ動かない", function()
    local f = spawn("F", "components/Follower.lua", { targetName = "Nobody" })
    seconds(1)
    expect(f.transform.position.x):toBeNear(0)
  end)
end)
```

## 体力（Health）

`damage:<自分の名前>` イベント（`amount` = ダメージ）で減り、0 になると `died` を 1 回だけ飛ばす。`hp_changed` で残りを知らせる。
使いどころ: プレイヤー・敵・壊せる箱。弾や罠の側は `events:emit("damage:Boss", { amount = 10 })` と飛ばすだけ。

`components/Health.lua`

```lua
-- 体力: "damage:<自分の名前>" イベント（amount = ダメージ）で減り、0 になると died を飛ばす
-- 飛ばすイベント: hp_changed {who, hp} / died {who}
properties = {
  { name = "maxHp",          type = "float", default = 100.0, min = 1.0, max = 10000.0, label = "最大体力" },
  { name = "destroyOnDeath", type = "bool",  default = false, label = "死んだら消す" },
}

function OnStart(self)
  self.hp = self.maxHp
  self.dead = false
  events:on("damage:" .. self.name, function(e)
    if self.dead then return end
    self.hp = self.hp - (e.amount or 0)
    events:emit("hp_changed", { who = self.name, hp = self.hp })
    if self.hp <= 0 then
      self.dead = true
      events:emit("died", { who = self.name })
      if self.destroyOnDeath then
        local me = scene:findEntity(self.name)
        if me and me:isValid() then scene:remove(me) end
      end
    end
  end)
end
```

`tests/Health.test.lua`

```lua
describe("Health", function()
  test("ダメージで減り、0 になると died が 1 回だけ飛ぶ", function()
    local hp, died = nil, 0
    events:on("hp_changed", function(e) hp = e.hp end)
    events:on("died", function() died = died + 1 end)
    spawn("Hero", "components/Health.lua", { maxHp = 30 })
    step(1)
    emit("damage:Hero", { amount = 10 })
    step(2)
    expect(hp):toBe(20)
    expect(died):toBe(0)
    emit("damage:Hero", { amount = 25 })
    step(2)
    expect(died):toBe(1)
    emit("damage:Hero", { amount = 5 })   -- 死んだ後は何も起きない
    step(2)
    expect(died):toBe(1)
  end)

  test("別の名前宛てのダメージは受けない", function()
    local hp
    events:on("hp_changed", function(e) hp = e.hp end)
    spawn("Hero", "components/Health.lua")
    step(1)
    emit("damage:Other", { amount = 50 })
    step(2)
    expect(hp):toBeNil()
  end)

  test("destroyOnDeath なら死んだら消える", function()
    spawn("Hero", "components/Health.lua", { maxHp = 5, destroyOnDeath = true })
    step(1)
    emit("damage:Hero", { amount = 5 })
    step(3)
    local h = entity("Hero")
    expect(h == nil or not h:isValid()):toBeTruthy()
  end)
end)
```

## ドア（Door）

`openEvent` で上へ開き、`closeEvent` で元の高さへ戻る。`openHeight` / `speed` / イベント名は Inspector で変えられる。
使いどころ: スイッチ・レバー・TriggerZone と組み合わせる扉。

`components/Door.lua`

```lua
-- ドア: openEvent が来ると上へ開き、closeEvent が来ると元の高さへ戻る
properties = {
  { name = "openHeight", type = "float",  default = 3.0, min = 0.0, max = 20.0, label = "開く高さ" },
  { name = "speed",      type = "float",  default = 6.0, min = 0.0, max = 50.0, label = "速さ(m/秒)" },
  { name = "openEvent",  type = "string", default = "door_open",  label = "開くイベント" },
  { name = "closeEvent", type = "string", default = "door_close", label = "閉じるイベント" },
}

function OnStart(self)
  self.baseY = self.transform.position.y
  self.goal = self.baseY
  events:on(self.openEvent,  function() self.goal = self.baseY + self.openHeight end)
  events:on(self.closeEvent, function() self.goal = self.baseY end)
end

function OnUpdate(self, dt)
  local p = self.transform.position
  if math.abs(p.y - self.goal) < 0.000001 then return end
  local y
  if p.y < self.goal then y = math.min(self.goal, p.y + self.speed * dt)
  else y = math.max(self.goal, p.y - self.speed * dt) end
  self.transform.position = Vec3.new(p.x, y, p.z)
end
```

`tests/Door.test.lua`

```lua
describe("Door", function()
  test("開くイベントが来るまで動かない", function()
    local d = spawn("D", "components/Door.lua")
    seconds(0.5)
    expect(d.transform.position.y):toBeNear(0)
  end)

  test("開いて openHeight で止まり、閉じるイベントで戻る", function()
    local d = spawn("D", "components/Door.lua", { openHeight = 2, speed = 4 })
    step(1)
    emit("door_open")
    seconds(2)
    expect(d.transform.position.y):toBeNear(2, 0.001)
    emit("door_close")
    seconds(2)
    expect(d.transform.position.y):toBeNear(0, 0.001)
  end)

  test("イベント名を変えられる", function()
    local d = spawn("D", "components/Door.lua", { openEvent = "lever", openHeight = 1 })
    step(1)
    emit("door_open")
    seconds(1)
    expect(d.transform.position.y):toBeNear(0)
    emit("lever")
    seconds(1)
    expect(d.transform.position.y):toBeNear(1, 0.001)
  end)
end)
```

## 範囲トリガー（TriggerZone）

相手が `radius` の中に入ったら `enterEvent`、出たら `exitEvent` を 1 回ずつ飛ばす（イベントの `who` に相手の名前）。
使いどころ: エリアに入ったら扉を開ける・BGM を変える・チェックポイント。

`components/TriggerZone.lua`

```lua
-- 範囲トリガー: 相手が radius の中に入ったら enterEvent、出たら exitEvent を 1 回ずつ飛ばす（イベントの {who} に相手の名前）
properties = {
  { name = "targetName", type = "string", default = "Player", label = "見張る相手の名前" },
  { name = "radius",     type = "float",  default = 3.0, min = 0.1, max = 100.0, label = "半径(m)" },
  { name = "enterEvent", type = "string", default = "zone_enter", label = "入ったときのイベント" },
  { name = "exitEvent",  type = "string", default = "zone_exit",  label = "出たときのイベント" },
}

function OnStart(self)
  self.inside = false
end

function OnUpdate(self, dt)
  local target = scene:findEntity(self.targetName)
  if not target or not target:isValid() then return end
  local p, tp = self.transform.position, target.transform.position
  local dx, dy, dz = tp.x - p.x, tp.y - p.y, tp.z - p.z
  local now = (dx * dx + dy * dy + dz * dz) <= self.radius * self.radius
  if now and not self.inside then
    self.inside = true
    events:emit(self.enterEvent, { who = self.targetName })
  elseif not now and self.inside then
    self.inside = false
    events:emit(self.exitEvent, { who = self.targetName })
  end
end
```

`tests/TriggerZone.test.lua`

```lua
describe("TriggerZone", function()
  test("入ったら enter、出たら exit が 1 回ずつ飛ぶ", function()
    local enter, exit = 0, 0
    events:on("zone_enter", function() enter = enter + 1 end)
    events:on("zone_exit", function() exit = exit + 1 end)
    local player = spawn("Player")
    player.transform.position = Vec3.new(10, 0, 0)
    spawn("Zone", "components/TriggerZone.lua", { radius = 2 })
    seconds(0.5)
    expect(enter):toBe(0)
    player.transform.position = Vec3.new(1, 0, 0)
    seconds(0.5)
    expect(enter):toBe(1)
    seconds(0.5)                       -- 中に居続けても増えない
    expect(enter):toBe(1)
    player.transform.position = Vec3.new(10, 0, 0)
    seconds(0.5)
    expect(exit):toBe(1)
    expect(enter):toBe(1)
  end)

  test("相手がいなければ何も起きない", function()
    local n = 0
    events:on("zone_enter", function() n = n + 1 end)
    spawn("Zone", "components/TriggerZone.lua", { targetName = "Nobody" })
    seconds(1)
    expect(n):toBe(0)
  end)
end)
```

## 自分で足すとき

1. `assets/components/<名前>.lua` に `properties = { ... }` と `OnStart(self)` / `OnUpdate(self, dt)` を書く（[SCRIPT_COMPONENTS.md](SCRIPT_COMPONENTS.md)）。
2. `tests/<名前>.test.lua` に、`spawn("名前", "components/<名前>.lua", { プロパティ = 値 })` → `step` / `seconds` → `expect` を書く。
3. `DX12Engine.exe --lua-test <プロジェクト>` が全部緑になってからシーンに貼る。直すたびに回せば、動かなくなった所が `tests/x.test.lua:行` つきで分かる。
