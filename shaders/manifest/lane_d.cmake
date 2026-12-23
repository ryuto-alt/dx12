# レーン D のシェーダ登録（ルート CMakeLists.txt の DXC 区画から include される。W05-16 で配線）。
# 自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
# ==== lane-D:shaders begin ====
# 物理大気の地面の新しい式（空の光・床と同じ BRDF・地表の霞）。groundSkyLight / groundHaze を使うシーンだけが選ぶ。
uno_shader(NAME AtmosphereSvV2_CS FILE atmosphere/AtmosphereLuts.hlsl ENTRY SkyViewCS PROFILE cs_6_0 DEFINES AT_GROUND_V2=1 NEW)
uno_shader(NAME AtmosphereApV2_PS FILE atmosphere/AtmosphereSky.hlsl ENTRY PSAp PROFILE ps_6_0 DEFINES AT_GROUND_V2=1 NEW)
# ==== lane-D:shaders end ====
