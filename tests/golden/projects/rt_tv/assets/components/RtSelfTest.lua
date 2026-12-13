-- 配布ビルド（GameRuntime）でも rt:<name> が描かれることの自己検査。
-- 120 フレーム目に TVCam の getRenderTarget() をログへ出して終了する（render_target_game.mjs が dx12_engine.log を読む）。
-- Play 中のエディタでは使わない（quit() でアプリごと終わる）。専用シーン rt_tv_selftest.json だけが付ける。
function OnStart(self)
  self.n = 0
end

function OnUpdate(self, dt)
  self.n = self.n + 1
  if self.n == 120 then
    local t = scene:findEntity("TVCam"):getRenderTarget()
    local t4 = scene:findEntity("TVCam4"):getRenderTarget()
    log("RTSELFTEST tv ready=" .. tostring(t and t.ready) .. " rendered=" .. tostring(t and t.rendered)
        .. " tv4 ready=" .. tostring(t4 and t4.ready) .. " rendered=" .. tostring(t4 and t4.rendered))
    quit()
  end
end
