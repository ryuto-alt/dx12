# レーン A のシェーダ登録（ルート CMakeLists.txt の DXC 区画から include される。W05-16 で配線）。
# 自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
# ==== lane-A:shaders begin ====
# ==== lane-A:shaders end ====

# ==== lane-A:av begin ====
# AV（W2 の副レーン）のシェーダ登録はここへ足す（lane-A:shaders の外・兄弟。入れ子にしない）。
# ==== lane-A:av end ====
