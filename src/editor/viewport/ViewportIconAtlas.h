#pragma once
// ビューポートのアイコンの SDF アトラス（assets/editor/icons/viewport_sdf.dds）の読み込み（W2-A6）。
// tools/theme/gen_viewport_icons.py が書く、DX10 ヘッダ付きの R8_UNORM の DDS だけを読む（ミップ無し）。ヘッダだけで完結。
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace dx12e::vpicons
{

struct AtlasImage
{
    unsigned w = 0, h = 0;
    std::vector<uint8_t> r8;
};

inline bool ParseAtlasDds(const std::vector<uint8_t>& file, AtlasImage& out)
{
    constexpr size_t kHdr = 4 + 124 + 20;
    if (file.size() < kHdr || std::memcmp(file.data(), "DDS ", 4) != 0) return false;
    auto rd = [&](size_t off) { uint32_t v; std::memcpy(&v, file.data() + off, 4); return v; };
    if (rd(4) != 124 || std::memcmp(file.data() + 4 + 80, "DX10", 4) != 0) return false;   // DDS_PIXELFORMAT.dwFourCC
    if (rd(4 + 124) != 61 /*DXGI_FORMAT_R8_UNORM*/) return false;
    const unsigned h = rd(12), w = rd(16);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) return false;
    if (file.size() < kHdr + static_cast<size_t>(w) * h) return false;
    out.w = w; out.h = h;
    out.r8.assign(file.begin() + kHdr, file.begin() + kHdr + static_cast<size_t>(w) * h);
    return true;
}

inline bool LoadAtlasFile(const std::wstring& path, AtlasImage& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return ParseAtlasDds(data, out);
}

} // namespace dx12e::vpicons
