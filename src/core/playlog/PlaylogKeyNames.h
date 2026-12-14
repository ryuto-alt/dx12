#pragma once
// キー / パッドのボタン名。PlaySession.cpp の VkName / kPadBits と同じ語彙（記録された名前をそのまま dx12_key_press へ投げ返せる）。
// PlaySession は InputSystem に依存するので、プレイ記録の純ロジック側はこちらを使う（単体テストが Input をリンクせずに済む）。
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace dx12e::playlog
{

inline std::string KeyName(int vk)
{
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    switch (vk)
    {
        case 0x20: return "SPACE";
        case 0x10: return "SHIFT";
        case 0x11: return "CTRL";
        case 0x12: return "ALT";
        case 0x09: return "TAB";
        case 0x1B: return "ESC";
        case 0x0D: return "ENTER";
        case 0x26: return "UP";
        case 0x28: return "DOWN";
        case 0x25: return "LEFT";
        case 0x27: return "RIGHT";
        case 0x01: return "MOUSE_L";
        case 0x02: return "MOUSE_R";
        case 0x04: return "MOUSE_M";
        default: break;
    }
    if (vk >= 0x70 && vk <= 0x7B)   // VK_F1..VK_F12
    {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "F%d", vk - 0x70 + 1);
        return buf;
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "vk_%d", vk);
    return buf;
}

// XInput のボタンビット（XINPUT_GAMEPAD_* と同値）。i = 0.. で呼び、終わりで nullptr。
inline const char* PadBitName(size_t i, uint32_t& bit)
{
    struct E { uint32_t bit; const char* name; };
    static const E kBits[] = {
        { 0x0001, "DPAD_UP"   }, { 0x0002, "DPAD_DOWN" }, { 0x0004, "DPAD_LEFT" }, { 0x0008, "DPAD_RIGHT" },
        { 0x0010, "START"     }, { 0x0020, "BACK"      }, { 0x0040, "LSTICK"    }, { 0x0080, "RSTICK"     },
        { 0x0100, "LB"        }, { 0x0200, "RB"        }, { 0x1000, "A"         }, { 0x2000, "B"          },
        { 0x4000, "X"         }, { 0x8000, "Y"         },
    };
    if (i >= sizeof(kBits) / sizeof(kBits[0])) return nullptr;
    bit = kBits[i].bit;
    return kBits[i].name;
}

} // namespace dx12e::playlog
