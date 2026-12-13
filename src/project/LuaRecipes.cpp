// Lua のレシピ集（docs/LUA_COOKBOOK.md）の実体。新規プロジェクトの assets/components/ と tests/ へ書き出す（既にあれば上書きしない）。
// ★この 2 つ（このファイルと docs/LUA_COOKBOOK.md）は同じ中身でなければならない。tests/lua_recipes_test.cpp が
//   「全部 --lua-test で通る」「ドキュメントに同じコードが載っている」を検査する。
// 各レシピは components/<名前>.lua（properties つき）と tests/<名前>.test.lua（--lua-test で検証。docs/SCRIPTING.md「Lua のテスト」）の組。

#include "project/LuaRecipes.h"

namespace dx12e::templates
{
namespace
{
constexpr const char* kRotatorLua = R"LUA(-- 回転: 指定した軸でくるくる回す。startEvent を決めると、そのイベントが来てから回り始める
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
)LUA";
constexpr const char* kRotatorTest = R"LUA(describe("Rotator", function()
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
)LUA";

constexpr const char* kFollowerLua = R"LUA(-- 追従: 名前で指定した相手に向かって水平に近づき、stopDistance で止まる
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
)LUA";
constexpr const char* kFollowerTest = R"LUA(describe("Follower", function()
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
)LUA";

constexpr const char* kHealthLua = R"LUA(-- 体力: "damage:<自分の名前>" イベント（amount = ダメージ）で減り、0 になると died を飛ばす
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
)LUA";
constexpr const char* kHealthTest = R"LUA(describe("Health", function()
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
)LUA";

constexpr const char* kDoorLua = R"LUA(-- ドア: openEvent が来ると上へ開き、closeEvent が来ると元の高さへ戻る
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
)LUA";
constexpr const char* kDoorTest = R"LUA(describe("Door", function()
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
)LUA";

constexpr const char* kTriggerZoneLua = R"LUA(-- 範囲トリガー: 相手が radius の中に入ったら enterEvent、出たら exitEvent を 1 回ずつ飛ばす（イベントの {who} に相手の名前）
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
)LUA";
constexpr const char* kTriggerZoneTest = R"LUA(describe("TriggerZone", function()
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
)LUA";

} // namespace

const std::vector<TemplateFile>& GetLuaRecipeFiles()
{
    static const std::vector<TemplateFile> kFiles = {
        { "assets/components/Rotator.lua", kRotatorLua },
        { "tests/Rotator.test.lua", kRotatorTest },
        { "assets/components/Follower.lua", kFollowerLua },
        { "tests/Follower.test.lua", kFollowerTest },
        { "assets/components/Health.lua", kHealthLua },
        { "tests/Health.test.lua", kHealthTest },
        { "assets/components/Door.lua", kDoorLua },
        { "tests/Door.test.lua", kDoorTest },
        { "assets/components/TriggerZone.lua", kTriggerZoneLua },
        { "tests/TriggerZone.test.lua", kTriggerZoneTest },
    };
    return kFiles;
}

} // namespace dx12e::templates
