#pragma once
// assets 相対パスの検査（外から来たパスを信用しないための共通関数）。
//
// 使う場所:
//   - MCP のパス系ツール（ApplicationInternal.h の ValidateMcpAssetRelPath）
//   - ネットワークから届くパス（Welcome のシーン / Spawn のプレハブ）
//   - Lua の fs.*（プロジェクトの外へ出さない）
// ヘッダオンリー・純関数（tests/asset_rel_path_test.cpp で固定）。

#include <string>
#include <string_view>

namespace dx12e
{

enum class AssetRelPathError
{
    None,
    Empty,          // 空文字
    TooLong,        // 長すぎる
    ControlChar,    // 制御文字（NUL・改行など）
    Absolute,       // 先頭が / または \（絶対パス・UNC）
    DriveOrStream,  // ':'（ドライブ指定・代替データストリーム）
    ParentDir,      // ".."
    Backslash,      // '\'（strict のとき）
    ReservedName,   // CON / NUL / COM1 / CONIN$ / CONOUT$ などのデバイス名
    TrailingDotOrSpace,   // 要素の末尾が '.' か空白
};

inline const char* AssetRelPathErrorText(AssetRelPathError e)
{
    switch (e)
    {
    case AssetRelPathError::None:          return "ok";
    case AssetRelPathError::Empty:         return "空のパス";
    case AssetRelPathError::TooLong:       return "パスが長すぎる";
    case AssetRelPathError::ControlChar:   return "制御文字を含む";
    case AssetRelPathError::Absolute:      return "絶対パス（先頭が / か \\）";
    case AssetRelPathError::DriveOrStream: return "':' を含む（ドライブ指定）";
    case AssetRelPathError::ParentDir:     return "'..' を含む";
    case AssetRelPathError::Backslash:     return "'\\' を含む";
    case AssetRelPathError::ReservedName:  return "予約されたデバイス名";
    case AssetRelPathError::TrailingDotOrSpace: return "要素の末尾が '.' か空白";
    }
    return "不正なパス";
}

namespace assetrel_detail
{
inline bool IsReservedDeviceName(std::string_view seg)
{
    // 拡張子を落とした本体（"con.txt" も Windows ではデバイス扱い）
    const size_t dot = seg.find('.');
    std::string stem(seg.substr(0, dot));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL"
        || stem == "CONIN$" || stem == "CONOUT$") return true;
    if (stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0)
        && stem[3] >= '1' && stem[3] <= '9')
        return true;
    return false;
}
} // namespace assetrel_detail

// assets 相対パスを検査し、"/" 区切りに正規化して out へ返す。
//   strict = true : '\' を 1 文字でも含めば拒否（MCP と同じ。入力はそのまま返る）。
//   strict = false: '\' を '/' に読み替える（ネットワーク用。先頭が '\' なら絶対パスとして拒否）。
// 拒否するもの: 空 / 制御文字 / 先頭の / や \ / ':' / ".." を含むもの / デバイス名の要素。
// 正規化: 連続する '/' を 1 つに、"./" の要素を落とす。末尾が '/' のものは許す（フォルダ指定）。
inline AssetRelPathError ValidateAssetRelPath(std::string_view in, std::string* out, bool strict = true)
{
    constexpr size_t kMaxLen = 260;
    if (in.empty()) return AssetRelPathError::Empty;
    if (in.size() > kMaxLen) return AssetRelPathError::TooLong;
    for (char ch : in)
    {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F) return AssetRelPathError::ControlChar;
    }
    if (in.front() == '/' || in.front() == '\\') return AssetRelPathError::Absolute;
    if (in.find(':') != std::string_view::npos) return AssetRelPathError::DriveOrStream;
    if (strict && in.find('\\') != std::string_view::npos) return AssetRelPathError::Backslash;
    if (in.find("..") != std::string_view::npos) return AssetRelPathError::ParentDir;

    std::string s(in);
    for (char& c : s) if (c == '\\') c = '/';

    std::string norm;
    size_t i = 0;
    while (i <= s.size())
    {
        size_t j = s.find('/', i);
        const bool last = (j == std::string::npos);
        const std::string_view seg(s.data() + i, (last ? s.size() : j) - i);
        if (!seg.empty() && seg != ".")
        {
            // Windows は要素の末尾の '.' と空白を黙って削る（"saves./x" が "saves/x" と同じになり、検査をすり抜ける）
            if (seg.back() == '.' || seg.back() == ' ') return AssetRelPathError::TrailingDotOrSpace;
            if (assetrel_detail::IsReservedDeviceName(seg)) return AssetRelPathError::ReservedName;
            if (!norm.empty()) norm.push_back('/');
            norm.append(seg);
        }
        if (last) break;
        i = j + 1;
    }
    if (norm.empty()) return AssetRelPathError::Empty;
    if (in.back() == '/' || in.back() == '\\') norm.push_back('/');
    if (out) *out = norm;   // strict でも正規化後のパスを返す（"./saves/x" や "saves//x" を呼び出し側が正しく分類できる）
    return AssetRelPathError::None;
}

} // namespace dx12e
