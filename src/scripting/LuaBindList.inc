// Lua バインドの登録表。各レーンは自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
//   include する側（LuaBindingRegistry.cpp、W05-15）が X マクロを定義する。
// ==== lane-A begin ====
// ==== lane-A end ====
// ==== lane-B begin ====
UNO_LUA_BIND(BindPost)   // post.* / ssao.*（bind/Post.cpp）
UNO_LUA_BIND(BindTaaV2)  // taa.v2.*（bind/TaaV2.cpp。W2-BD-B2）
UNO_LUA_BIND(BindPhysicalCamera)   // physicalCamera.*（bind/PhysicalCamera.cpp。W3-B6）
// ==== lane-B end ====
// ==== lane-C begin ====
// ==== lane-C end ====
// ==== lane-D begin ====
// ==== lane-D end ====
