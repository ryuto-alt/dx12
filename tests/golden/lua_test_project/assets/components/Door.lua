-- イベントを受けると上に開いて、openHeight で止まるドア（Lua テストの見本。docs/LUA_COOKBOOK.md の「ドア」と同じ）
properties = {
  { name = "openHeight", type = "float",  default = 3.0, min = 0, max = 20, label = "開く高さ" },
  { name = "speed",      type = "float",  default = 6.0, min = 0, max = 50, label = "速さ" },
  { name = "eventName",  type = "string", default = "door_open",            label = "開くイベント" },
}

function OnStart(self)
  self.baseY = self.transform.position.y
  self.opening = false
  events:on(self.eventName, function() self.opening = true end)
end

function OnUpdate(self, dt)
  if not self.opening then return end
  local p = self.transform.position
  local y = math.min(self.baseY + self.openHeight, p.y + self.speed * dt)
  self.transform.position = Vec3.new(p.x, y, p.z)
end
