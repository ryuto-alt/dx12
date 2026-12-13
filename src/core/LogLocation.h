#pragma once

// ===========================================================================
// ログと crash の出力先（ヘッダオンリー）。単体テスト: tests/log_location_test.cpp
//
// エディタ: これまでどおり CWD（dx12_engine.log / dx12_crash.log / dx12_crash.dmp）。変えない。
// 配布ゲーム（GameRuntime）: CWD は起動の仕方で決まり（ショートカットの作業フォルダ・Program Files・読み取り専用の場所など）、
//   書けないことがある。そこで %LOCALAPPDATA%\<ゲーム名>\logs\ という書き込める固定の場所へ出す。
// ===========================================================================

#include <filesystem>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace dx12e::loglocation
{

// フォルダ名に使える形にする: Windows が許さない文字 < > : " / \ | ? * と制御文字を '_' に、前後の空白と末尾の '.' を削る。
// 予約名（CON, NUL, COM1 …）は先頭に '_' を付ける。空になったら "Game"。UTF-8 のままの文字（日本語・韓国語）は保つ。長すぎれば切る。
inline std::string SanitizeFolderName(const std::string& title)
{
    std::string s;
    for (unsigned char c : title)
    {
        if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') s += '_';
        else s += static_cast<char>(c);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    size_t b = 0;
    while (b < s.size() && s[b] == ' ') ++b;
    s.erase(0, b);
    if (s.size() > 64)
    {
        size_t cut = 64;
        while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;   // UTF-8 の途中で切らない
        s.erase(cut);
        while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    }
    if (s.empty()) return "Game";
    // 予約名（拡張子付きも不可）
    std::string stem = s.substr(0, s.find('.'));
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    static const char* kReserved[] = { "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
                                       "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9" };
    for (const char* r : kReserved) if (stem == r) return "_" + s;
    return s;
}

// <localAppData>\<ゲーム名>\logs
inline std::filesystem::path GameLogDir(const std::filesystem::path& localAppData, const std::string& title)
{
    const std::string name = SanitizeFolderName(title);
    return localAppData / std::filesystem::path(std::u8string(name.begin(), name.end())) / L"logs";
}

// %LOCALAPPDATA%（取れなければ空）
inline std::filesystem::path LocalAppData()
{
    wchar_t buf[MAX_PATH * 2] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return {};
    return std::filesystem::path(std::wstring(buf, n));
}

// 現在の出力先。空 = CWD（エディタ）。Logger::Init と CrashHandler が見る。
inline std::filesystem::path& CurrentDirRef()
{
    static std::filesystem::path dir;
    return dir;
}
inline const std::filesystem::path& CurrentDir() { return CurrentDirRef(); }

// dir/name（dir が空なら CWD 基準の相対 name のまま）
inline std::filesystem::path Resolve(const char* name)
{
    const std::filesystem::path& d = CurrentDir();
    return d.empty() ? std::filesystem::path(name) : d / name;
}

} // namespace dx12e::loglocation
