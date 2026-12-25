-- 映像の進行（film.py が時刻表を埋めて assets/components/Director.lua に書き出す）。
-- 始める前に、使うエフェクトを全部カメラの前へ小さく出して温める（画面は真っ黒）。その後シーケンス film を繰り返し流し、その時刻に合わせてエフェクトを出す。
local CUES = --[[CUES]]
local WARM = --[[WARM]]
local CAM = --[[CAM]]
local STAGE = --[[STAGE]]
local NAME = --[[NAME]]
local NEXT = --[[NEXT]]
local WARM_SEC = --[[WARM_SEC]]
local PRELOAD = --[[PRELOAD]]
local shown = {}

local live, warm, nextCue, last, clock = {}, {}, 1, -1, 0
local steady, waited = 0, 0

local function clear(list)
  for _, c in ipairs(list) do if c.e and c.e:isValid() then c.e:destroy() end end
end

-- 決めた時間だけ置く物（光線の標的）。外では床の下に隠す
local function stage(t)
  for _, s in ipairs(STAGE) do
    local on = t >= s[2] and t < s[3]
    if on ~= shown[s[1]] then
      shown[s[1]] = on
      local e = scene:findEntity(s[1])
      if e:isValid() then local p = e.transform.position; e.transform.position = Vec3.new(p.x, on and 0 or -30, p.z) end
    end
  end
end

function OnStart(self)
  input:setMouseCapture(true)
  -- シーケンスの読み込みは 0.5〜0.75 秒止まるので、流す前の黒い間に全部済ませる（読んだ物は、場面を切り替えても残る）
  for _, n in ipairs(PRELOAD) do Sequence.play(n); Sequence.stop(n) end
  if fx.preload then fx:preload(WARM) end      -- PSO と焼いた立体を裏で用意する（v3.9 までのエンジンには無い）
end

function OnUpdate(self, dt)
  -- 裏の用意が終わるまで、暗いまま待つ（初めての PC で数秒。2 回目からはすぐ）
  waited = waited + dt
  if not self.started and fx.isReady and not fx:isReady() and waited < 30 then return end
  -- 1 コマに 1 つずつ出して、残りの準備（粒子の置き場など）も済ませる
  if #warm < #WARM then
    local i = #warm + 1
    warm[i] = { e = fx:spawn{ asset = WARM[i], x = CAM[1] - 0.8 + (i % 5) * 0.12, y = CAM[2], z = CAM[3] + 2.0, scale = 0.02, life = 1000 } }
    return
  end
  -- 頭のコマ（真っ黒）で止めておき、カメラとポストの準備も黒い間に済ませる。場面を切り替えた直後は、開いた物をエンジンが閉じるので、OnStart ではなくここで開く
  if not self.started and not Sequence.time(NAME) then Sequence.play(NAME, { loop = true }); Sequence.pause(NAME) end
  clock = clock + dt
  -- 開いた直後は、読み込みとシェーダーの準備でコマが乱れる。暗いまま、なめらかなコマが 20 続くまで待って（長くても 4 秒）始める
  steady = dt < 0.021 and steady + 1 or 0
  if not self.started and (clock < WARM_SEC or (steady < 20 and clock < WARM_SEC + 4)) then return end      -- 始まった後は通さない（遅いコマが 1 つあると、合図が 20 コマ遅れる）
  if not self.started then
    self.started = true
    clear(warm)
    Sequence.seek(NAME, 0)
    Sequence.resume(NAME)
    return
  end
  local t = Sequence.time(NAME)
  if not t then return end
  if t < last and NEXT ~= "" then clear(live); live = {}; last = 1e9; loadScene(NEXT); return end
  if t < last then clear(live); live = {}; nextCue = 1; last = -1 end
  stage(t)
  last = t
  while CUES[nextCue] and CUES[nextCue].t <= t do
    local c = CUES[nextCue]
    nextCue = nextCue + 1
    local o = { asset = c.asset, x = c.x, y = c.y, z = c.z, yaw = c.yaw, pitch = c.pitch, roll = c.roll, scale = c.scale, seed = nextCue * 7919, lights = true, screen = true }
    if c.stop > 0 then o.life = 1000 end
    if c.show and t < c.show then o.y = c.y - 40 end      -- show まで床の下で進めておく（煙が昇り切った所から見せる）
    if t < c.t + 0.5 or c.stop > t then live[#live + 1] = { e = fx:spawn(o), c = c, s = -1 } end
  end
  for i = #live, 1, -1 do
    local l = live[i]
    local c = l.c
    if not (l.e and l.e:isValid()) then table.remove(live, i)
    elseif c.stop > 0 and t >= c.stop then l.e:destroy(); table.remove(live, i)
    elseif #c.speed > 0 then
      -- 速さは区切りで切り替える（film.py が events から逆算しているので、間をなめらかにすると当たりの時刻がずれる）
      local v = c.speed[1][2]
      for k = 1, #c.speed do if t >= c.speed[k][1] then v = c.speed[k][2] end end
      if v ~= l.s then fx:setTimeScale(l.e, v); l.s = v end
    end
    if c.show and not l.up and t >= c.show and l.e and l.e:isValid() then l.up = true; l.e.transform.position = Vec3.new(c.x, c.y, c.z) end
    -- 門を閉じる: close から stop までに、幅だけを細い筋まで縮める
    if c.close and t >= c.close and l.e and l.e:isValid() then
      local u = math.min((t - c.close) / (c.stop - c.close), 1)
      l.e.transform.scale = Vec3.new(c.scale * math.max(1 - u * u * (3 - 2 * u), 0.02), c.scale, c.scale)
    end
  end
end
