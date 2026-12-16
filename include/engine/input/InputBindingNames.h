#pragma once
//
// 入力の割り当て（キー / マウス / パッドのボタン / パッドの軸の方向）を 1 つの int に符号化する純関数群と、
// 名前との相互変換、ボタン表示名（glyph）、最後に使ったデバイスの判定。
// InputSystem にも Lua にも依存しない（ActionMap と同じく述語で状態を受ける）ので、ヘッドレスにテストできる。
//
// 符号化（ActionMap::Binding::key）:
//   0..255            Win32 の VK（キー。1/2/4 = マウスの左/右/中ボタン）… 従来どおり
//   0x10000 以上      ハードウェアの擬似キー（ActionMap.h の kHwKeyBase。ここでは触らない）
//   0x2000 + bit      パッドのボタン（bit は XINPUT_GAMEPAD_* のビット番号 0..15）
//   0x3000 + a*2 + s  パッドの軸の方向（a = 軸番号 0..5、s = 1 で正方向 / 0 で負方向）
//
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

namespace dx12e::inputbind
{

inline constexpr int kPadButtonBase = 0x2000;   // + ビット番号（0..15）。ハードウェアの擬似キー(0x10000〜)とぶつからない
inline constexpr int kPadAxisBase   = 0x3000;
inline constexpr int kPadAxisEnd    = 0x3000 + 12;   // 6 軸 × 正負

enum PadAxis { kAxisLX = 0, kAxisLY, kAxisRX, kAxisRY, kAxisLT, kAxisRT, kAxisCount };

constexpr int PadButtonKey(int mask)
{
    int bit = 0;
    while (bit < 16 && ((mask >> bit) & 1) == 0) ++bit;
    return kPadButtonBase + bit;
}
constexpr int PadAxisKey(int axis, bool positive) { return kPadAxisBase + axis * 2 + (positive ? 1 : 0); }
constexpr bool IsPadButtonKey(int key) { return key >= kPadButtonBase && key < kPadButtonBase + 16; }
constexpr bool IsPadAxisKey(int key) { return key >= kPadAxisBase && key < kPadAxisEnd; }
constexpr int  PadButtonMask(int key) { return 1 << (key - kPadButtonBase); }
constexpr int  PadAxisOf(int key) { return (key - kPadAxisBase) / 2; }
constexpr bool PadAxisPositive(int key) { return ((key - kPadAxisBase) & 1) != 0; }
constexpr bool IsKeyboardKey(int key) { return key >= 0 && key < 256; }
constexpr bool IsMouseButtonKey(int key) { return key == 1 || key == 2 || key == 4; }

// 値の検査（保存・読み込み・Lua からの入力で使う）。符号化済みの値として正しいか。
constexpr bool IsValidEncodedKey(int key)
{
    return IsKeyboardKey(key)
        || (IsPadButtonKey(key) && PadButtonMask(key) != 0)
        || IsPadAxisKey(key);
}

// ---- 名前 ----
struct PadButtonName { int mask; const char* id; const char* label; };
inline constexpr std::array<PadButtonName, 14> kPadButtons = {{
    {0x0001, "PAD_DPAD_UP",    "D-Pad Up"},   {0x0002, "PAD_DPAD_DOWN",  "D-Pad Down"},
    {0x0004, "PAD_DPAD_LEFT",  "D-Pad Left"}, {0x0008, "PAD_DPAD_RIGHT", "D-Pad Right"},
    {0x0010, "PAD_START",      "Start"},      {0x0020, "PAD_BACK",       "Back"},
    {0x0040, "PAD_LSTICK",     "L3"},         {0x0080, "PAD_RSTICK",     "R3"},
    {0x0100, "PAD_LB",         "LB"},         {0x0200, "PAD_RB",         "RB"},
    {0x1000, "PAD_A",          "A"},          {0x2000, "PAD_B",          "B"},
    {0x4000, "PAD_X",          "X"},          {0x8000, "PAD_Y",          "Y"},
}};

inline constexpr std::array<const char*, kAxisCount> kAxisIds    = {"PAD_LX", "PAD_LY", "PAD_RX", "PAD_RY", "PAD_LT", "PAD_RT"};
inline constexpr std::array<const char*, kAxisCount> kAxisLabels = {"LS", "LS", "RS", "RS", "LT", "RT"};

struct NamedKey { int vk; const char* id; const char* label; };
inline constexpr std::array<NamedKey, 26> kNamedKeys = {{
    {0x20, "KEY_SPACE", "Space"}, {0x10, "KEY_SHIFT", "Shift"}, {0x11, "KEY_CTRL", "Ctrl"}, {0x12, "KEY_ALT", "Alt"},
    {0x09, "KEY_TAB", "Tab"},     {0x1B, "KEY_ESCAPE", "Esc"},  {0x0D, "KEY_ENTER", "Enter"}, {0x08, "KEY_BACKSPACE", "Backspace"},
    {0x26, "KEY_UP", "Up"},       {0x28, "KEY_DOWN", "Down"},   {0x25, "KEY_LEFT", "Left"},   {0x27, "KEY_RIGHT", "Right"},
    {0x70, "KEY_F1", "F1"},  {0x71, "KEY_F2", "F2"},  {0x72, "KEY_F3", "F3"},  {0x73, "KEY_F4", "F4"},
    {0x74, "KEY_F5", "F5"},  {0x75, "KEY_F6", "F6"},  {0x76, "KEY_F7", "F7"},  {0x77, "KEY_F8", "F8"},
    {0x78, "KEY_F9", "F9"},  {0x79, "KEY_F10", "F10"}, {0x7A, "KEY_F11", "F11"}, {0x7B, "KEY_F12", "F12"},
    {0x01, "MOUSE_LEFT", "Left Click"}, {0x04, "MOUSE_MIDDLE", "Middle Click"},
}};

inline const char* DirName(bool positive, int axis)
{
    switch (axis)
    {
    case kAxisLX: case kAxisRX: return positive ? "Right" : "Left";
    case kAxisLY: case kAxisRY: return positive ? "Up" : "Down";
    default: return "";
    }
}

// 名前 → 符号化済みの値。"KEY_W" / "W" / "MOUSE_LEFT" / "PAD_A" / "PAD_LX+" / "PAD_LX-" / "PAD_RT" を受ける（大文字小文字は区別しない）。
inline std::optional<int> ParseBinding(const std::string& raw)
{
    std::string s;
    for (char c : raw) s.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    if (s.empty()) return std::nullopt;
    if (s == "MOUSE_RIGHT" || s == "KEY_RBUTTON") return 2;
    for (const NamedKey& k : kNamedKeys) if (s == k.id) return k.vk;
    if (s.rfind("KEY_", 0) == 0 && s.size() == 5 && std::isalnum(static_cast<unsigned char>(s[4]))) return static_cast<int>(s[4]);
    if (s.size() == 1 && std::isalnum(static_cast<unsigned char>(s[0]))) return static_cast<int>(s[0]);
    for (const PadButtonName& b : kPadButtons) if (s == b.id) return PadButtonKey(b.mask);
    for (int a = 0; a < kAxisCount; ++a)
    {
        const std::string id = kAxisIds[a];
        if (s == id + "+" || s == id) return PadAxisKey(a, true);   // LT / RT は符号なしで正方向
        if (s == id + "-") return PadAxisKey(a, false);
    }
    return std::nullopt;
}

// 符号化済みの値 → 保存・MCP 用の名前（ParseBinding で戻せる）。範囲外は空。
inline std::string FormatBinding(int key)
{
    if (IsKeyboardKey(key))
    {
        if (key == 2) return "MOUSE_RIGHT";
        for (const NamedKey& k : kNamedKeys) if (key == k.vk) return k.id;
        if (std::isalnum(key)) return std::string("KEY_") + static_cast<char>(key);
        char buf[16]; std::snprintf(buf, sizeof(buf), "VK_%d", key); return buf;
    }
    if (IsPadButtonKey(key))
        for (const PadButtonName& b : kPadButtons) if (PadButtonMask(key) == b.mask) return b.id;
    if (IsPadAxisKey(key))
    {
        const int a = PadAxisOf(key);
        std::string id = kAxisIds[a];
        if (a < kAxisLT) id += PadAxisPositive(key) ? "+" : "-";
        return id;
    }
    return {};
}

// 画面に出すボタン名（アイコン画像ではなく名前だけ）。
inline std::string GlyphLabel(int key)
{
    if (IsKeyboardKey(key))
    {
        if (key == 2) return "Right Click";
        for (const NamedKey& k : kNamedKeys) if (key == k.vk) return k.label;
        if (std::isalnum(key)) return std::string(1, static_cast<char>(key));
        return FormatBinding(key);
    }
    if (IsPadButtonKey(key))
        for (const PadButtonName& b : kPadButtons) if (PadButtonMask(key) == b.mask) return b.label;
    if (IsPadAxisKey(key))
    {
        const int a = PadAxisOf(key);
        if (a >= kAxisLT) return kAxisLabels[a];
        return std::string(kAxisLabels[a]) + " " + DirName(PadAxisPositive(key), a);
    }
    return {};
}

enum class Device { Keyboard, Gamepad };
inline const char* DeviceName(Device d) { return d == Device::Gamepad ? "gamepad" : "keyboard"; }
// 割り当てがどのデバイスのものか。ハードウェアの擬似キーなどは nullopt。
inline std::optional<Device> DeviceOfKey(int key)
{
    if (IsKeyboardKey(key)) return Device::Keyboard;
    if (IsPadButtonKey(key) || IsPadAxisKey(key)) return Device::Gamepad;
    return std::nullopt;
}

// 最後に使ったデバイスの判定。毎フレーム、そのフレームに入力があったかを渡す。
// 同じフレームに両方あれば今のデバイスを保つ（ちらつかない）。切り替わったフレームだけ true を返す。
class LastDeviceTracker
{
public:
    bool Update(bool keyboardActive, bool gamepadActive)
    {
        Device next = m_dev;
        if (keyboardActive && !gamepadActive) next = Device::Keyboard;
        else if (gamepadActive && !keyboardActive) next = Device::Gamepad;
        if (next == m_dev) return false;
        m_dev = next;
        return true;
    }
    Device Current() const { return m_dev; }
    void Reset(Device d = Device::Keyboard) { m_dev = d; }
private:
    Device m_dev = Device::Keyboard;
};

// スティック / トリガーの値からデッドゾーンを引いて 0..1 に引き伸ばす（符号は保つ）。
inline float ApplyDeadzone(float v, float dz)
{
    if (dz < 0.0f) dz = 0.0f;
    if (dz > 0.99f) dz = 0.99f;
    const float a = std::fabs(v);
    if (a <= dz) return 0.0f;
    const float r = (a - dz) / (1.0f - dz);
    return v < 0.0f ? -r : r;
}

} // namespace dx12e::inputbind
