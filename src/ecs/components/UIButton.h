#pragma once

// 旧 ecs/Components.h の 984-1000 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UIボタン(同一エンティティの UIImage を状態色でティントする)
struct UIButton
{
    std::string onClickEvent;                     // クリック時に events へ emit するイベント名。空=無効
    DirectX::XMFLOAT4 normalColor{1.0f, 1.0f, 1.0f, 1.0f};
    DirectX::XMFLOAT4 hoverColor{0.85f, 0.85f, 0.85f, 1.0f};
    DirectX::XMFLOAT4 pressedColor{0.65f, 0.65f, 0.65f, 1.0f};
    bool interactable = true;
    // 効果音(AudioSource::clipPath と同じ assets 相対 wav。空=鳴らさない)。
    // hover はカーソル/フォーカスが乗った瞬間、click はクリック確定(release-inside)時に 1 回再生。
    std::string hoverSound;
    std::string clickSound;

    // ランタイム専有（非シリアライズ）
    bool _hovered = false;
    bool _pressed = false;
};

} // namespace dx12e
