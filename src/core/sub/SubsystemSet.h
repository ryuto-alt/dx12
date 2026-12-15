#pragma once
// ===========================================================================
// SubsystemSet（R4）: Subsystems.inc の各 State を値メンバで持つ入れ物。
//   ★include するのは core/sub/SubsystemSet.cpp だけ。使う TU は各 State のヘッダ（core/sub/XxxState.h）だけを
//   include して `Sub<XxxState>()` を呼ぶ。ここを include すると全 State の変更が連鎖して再コンパイルされる。
//   メンバの宣言順 = 構築順。破棄は逆順（GPU リソースを持つ State は Application::Shutdown で明示 reset する。
//   順序表は docs/REFACTOR_MAP.md の R4 節）。
// ===========================================================================

// 1 回目: 各 State のヘッダを include する（#include はマクロから出せないので、表の #ifdef 側に書いてある）
#define UNO_SUBSYSTEM_INCLUDES 1
#define SUBSYSTEM(Name, StateType, Header)
#include "core/sub/Subsystems.inc"
#undef SUBSYSTEM
#undef UNO_SUBSYSTEM_INCLUDES

namespace dx12e
{
struct SubsystemSet
{
#define SUBSYSTEM(Name, StateType, Header) StateType Name;
#include "core/sub/Subsystems.inc"
#undef SUBSYSTEM
};
}
