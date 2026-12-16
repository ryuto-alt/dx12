#pragma once

// コンポーネントの任意コールバック（OnFixedUpdate / OnLateUpdate / OnContactEnter / Stay / Exit）の
// 「持っているか」のビット。スクリプトを読み込んだとき（OnStart のあと）に 1 回だけ調べて LuaScript::cbMask に入れ、
// 持っていないスクリプトには毎フレームの引き当てもしない。

#include <cstdint>

namespace dx12e::scriptcb
{

enum : std::uint8_t
{
    FixedUpdate  = 1u << 0,
    LateUpdate   = 1u << 1,
    ContactEnter = 1u << 2,
    ContactStay  = 1u << 3,
    ContactExit  = 1u << 4,
    AnyContact   = ContactEnter | ContactStay | ContactExit,
};

// sol::environment（void* で受ける。ScriptGameState.cpp が実体）の raw な関数定義を見てマスクを返す。
std::uint8_t ComputeMask(void* solEnvironment);

} // namespace dx12e::scriptcb
