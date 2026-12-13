-- Lua テストの見本プロジェクトの game.lua: コインを数える
score = 0

function OnStart()
  events:on("coin", function() score = score + 1 end)
end
