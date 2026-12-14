#pragma once

// ===== フォルダの色（EditorFolder::color）=====
// color: -1 = なし / 0..7 = パレット番号 / (0x1000000 | 0xRRGGBB) = 任意色。ImGui に依存しない（テスト・MCP からも使う）。

#include <cstdint>
#include <cstdlib>
#include <string>

#include "ecs/components/EditorMarkers.h"

namespace dx12e::folderstyle
{

struct Swatch { const char* name; float r, g, b; };

// Graphite Gauge の暗い面で沈まない、彩度を抑えた 8 色（名前は MCP の color にも使える）。
inline constexpr Swatch kPalette[kFolderPaletteSize] = {
    {"red",    0.86f, 0.40f, 0.38f},
    {"orange", 0.89f, 0.64f, 0.32f},
    {"yellow", 0.87f, 0.80f, 0.36f},
    {"green",  0.47f, 0.77f, 0.50f},
    {"cyan",   0.40f, 0.76f, 0.80f},
    {"blue",   0.44f, 0.60f, 0.89f},
    {"purple", 0.67f, 0.54f, 0.87f},
    {"pink",   0.87f, 0.52f, 0.71f},
};

// color → 0..1 の RGB。色なし（-1 や範囲外）は false。
inline bool ColorRgb(int color, float out[3])
{
    if (color >= kFolderColorCustomFlag)
    {
        out[0] = static_cast<float>((color >> 16) & 0xFF) / 255.0f;
        out[1] = static_cast<float>((color >> 8) & 0xFF) / 255.0f;
        out[2] = static_cast<float>(color & 0xFF) / 255.0f;
        return true;
    }
    if (color >= 0 && color < kFolderPaletteSize)
    {
        out[0] = kPalette[color].r; out[1] = kPalette[color].g; out[2] = kPalette[color].b;
        return true;
    }
    return false;
}

// MCP などの入力 → color。パレット番号 / パレット名 / "#RRGGBB"。解釈できなければ -2（呼び出し側がエラーにする）。
inline int ParseColor(const std::string& s)
{
    if (s.empty()) return -1;
    if (s == "none") return -1;
    for (int i = 0; i < kFolderPaletteSize; ++i)
        if (s == kPalette[i].name) return i;
    // 日本語名（パレットの並びと同じ: 赤 橙 黄 緑 水 青 紫 桃）と、数字の文字列 "0".."7"
    static const char* const kJa[kFolderPaletteSize] = {"赤", "橙", "黄", "緑", "水", "青", "紫", "桃"};
    for (int i = 0; i < kFolderPaletteSize; ++i)
        if (s == kJa[i]) return i;
    if (s.size() == 1 && s[0] >= '0' && s[0] < '0' + kFolderPaletteSize) return s[0] - '0';
    if (s[0] == '#' && s.size() == 7)
    {
        char* end = nullptr;
        const unsigned long v = std::strtoul(s.c_str() + 1, &end, 16);
        if (end && *end == '\0') return kFolderColorCustomFlag | static_cast<int>(v & 0xFFFFFF);
    }
    return -2;
}

} // namespace dx12e::folderstyle
