// VfxVelocity.hlsl - 粒子の速度を速度 RT（R16G16_FLOAT）へ書く組（W2-D3 / VFX-07 の velocity.write）。
//   ソート済みの描画（VfxSortedDraw.hlsl）の VFX_VELOCITY 版。同じ VS / PS で、不透明度が alphaMin を超える画素だけ、
//   画面の速度 = project(pos) - project_prev(pos - vel * dtPrev)（ジッタなしの行列。単位は velocity プリパスと同じ UV 差）を書く。
//   組は GroupCB.x = 3（全解像度で velocity.write の組だけ）。深度は読み取り専用の DSV でテストする（不透明の面の後ろには書かない）。
#define VFX_VELOCITY 1
#include "VfxSortedDraw.hlsl"
