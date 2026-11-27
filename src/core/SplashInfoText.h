#pragma once

// 起動画面の版情報・表題欄の文言を作る純ロジック（ヘッダオンリー・標準ライブラリだけ。単体テスト: tests/splash_info_text_test.cpp）。
//   ・図番 "UN-<major>.<minor>.<patch>"（版の prerelease / build 部分と先頭の v は落とす）
//   ・GPU の版情報行 "<アダプタ名> · <VRAM> GB · Driver <版>"
//   ・DXGI の UMD バージョン（a.b.c.d）→ 表示用ドライバ版（NVIDIA は 5xx.xx、他は a.b.c.d）

#include <cstdint>
#include <cstdio>
#include <string>

namespace dx12e::splash
{

// "v3.0.0-pre" / "3.0.0+b1" / "3.0" → "UN-3.0.0" / "UN-3.0.0" / "UN-3.0.0"（足りない桁は 0）。数字が読めなければ "UN-0.0.0"。
inline std::wstring DrawingNumberFromVersion(const std::wstring& version)
{
    size_t i = 0;
    while (i < version.size() && (version[i] == L'v' || version[i] == L'V' || version[i] == L' ')) ++i;
    int n[3] = { 0, 0, 0 };
    int idx = 0;
    bool any = false;
    while (i < version.size() && idx < 3)
    {
        if (version[i] < L'0' || version[i] > L'9') break;
        int v = 0;
        while (i < version.size() && version[i] >= L'0' && version[i] <= L'9' && v < 100000) { v = v * 10 + (version[i] - L'0'); ++i; }
        n[idx++] = v; any = true;
        if (i < version.size() && version[i] == L'.') ++i; else break;
    }
    (void)any;
    wchar_t b[48];
    std::swprintf(b, 48, L"UN-%d.%d.%d", n[0], n[1], n[2]);
    return b;
}

// UMD バージョン a.b.c.d（IDXGIAdapter::CheckInterfaceSupport の LARGE_INTEGER を 16bit ずつ分けたもの）→ 表示用。
// NVIDIA（vendorId 0x10DE）は 5xx.xx 形式（c の下 1 桁 + d の 4 桁 → 末尾 2 桁の前に '.'。例 32.0.15.8142 → "581.42"）。
// それ以外は生の "a.b.c.d"。取れなかった（すべて 0）なら "unknown"。
inline std::wstring FormatDriverVersion(unsigned vendorId, unsigned a, unsigned b, unsigned c, unsigned d)
{
    if (a == 0 && b == 0 && c == 0 && d == 0) return L"unknown";
    wchar_t buf[48];
    if (vendorId == 0x10DE)
    {
        const unsigned digits = (c % 10u) * 10000u + (d % 10000u);   // 5 桁（例 58142）
        std::swprintf(buf, 48, L"%u.%02u", digits / 100u, digits % 100u);
    }
    else
        std::swprintf(buf, 48, L"%u.%u.%u.%u", a, b, c, d);
    return buf;
}

// "<name> · <VRAM> GB · Driver <driver>"。VRAM は専用ビデオメモリを GiB に丸める（0 なら VRAM の部分を省く）。
inline std::wstring FormatGpuLine(const std::wstring& name, std::uint64_t dedicatedVramBytes, const std::wstring& driver)
{
    std::wstring s = name.empty() ? std::wstring(L"GPU") : name;
    if (dedicatedVramBytes > 0)
    {
        const double gib = static_cast<double>(dedicatedVramBytes) / (1024.0 * 1024.0 * 1024.0);
        wchar_t b[32];
        std::swprintf(b, 32, L" · %.0f GB", gib < 1.0 ? 1.0 : gib);
        s += b;
    }
    s += L" · Driver " + (driver.empty() ? std::wstring(L"unknown") : driver);
    return s;
}

} // namespace dx12e::splash
