-- 見本の中を歩く（Play 中だけ）。WASD とマウス、Shift で速く、1 夜 / 2 昼。
function OnStart(self)
  local r = self.transform.rotation
  self.yaw, self.pitch = r.y, r.x
  input:setMouseCapture(true)
end

function OnUpdate(self, dt)
  if input:isKeyPressed(KEY_1) then loadScene("scenes/night.json") return end
  if input:isKeyPressed(KEY_2) then loadScene("scenes/day.json") return end

  self.yaw = self.yaw + input:getMouseDeltaX() * 0.12
  self.pitch = math.max(-85, math.min(85, self.pitch + input:getMouseDeltaY() * 0.12))
  self.transform.rotation = Vec3.new(self.pitch, self.yaw, 0)

  local fx, fz = 0, 0
  if input:isKeyDown(KEY_W) then fz = fz + 1 end
  if input:isKeyDown(KEY_S) then fz = fz - 1 end
  if input:isKeyDown(KEY_D) then fx = fx + 1 end
  if input:isKeyDown(KEY_A) then fx = fx - 1 end
  local len = math.sqrt(fx * fx + fz * fz)
  if len > 0 then
    local v = (input:isKeyDown(KEY_SHIFT) and 11 or 5) * dt / len
    local y = math.rad(self.yaw)
    local p = self.transform.position
    local x = p.x + (math.cos(y) * fx + math.sin(y) * fz) * v
    local z = p.z + (math.cos(y) * fz - math.sin(y) * fx) * v
    -- 歩き始めたら、見渡す高さから目の高さへ降りる
    self.transform.position = Vec3.new(x, p.y + (1.7 - p.y) * math.min(1, dt * 1.6), z)
  end
  ui:text(28, 24, "WASD 歩く   マウス 見る   1 夜   2 昼", 28, 1, 1, 1, 1)
end
