#pragma once

// 旧 ecs/Components.h の 1022-1036 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UIトグル(チェックボックス): 自分の UIRect 全体が箱＝クリック域。isOn で内側に塗りが入る。
// クリック確定(release-inside)で isOn が反転し onChangeEvent を emit(data.value = 1/0)。
// ラベルは子の UIText で添える(ボタンのラベルと同じ流儀)。Lua: scene:getUiToggle / setUiToggle。
struct UIToggle
{
    bool isOn = false;
    std::string onChangeEvent;
    DirectX::XMFLOAT4 boxColor{0.22f, 0.22f, 0.27f, 1.0f};
    DirectX::XMFLOAT4 checkColor{0.30f, 0.55f, 1.0f, 1.0f};
    bool interactable = true;

    // ランタイム専有（非シリアライズ）
    bool _hovered = false;
    bool _pressed = false;
};

} // namespace dx12e
