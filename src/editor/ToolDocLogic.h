#pragma once
// ツール窓（パーティクル / UI アニメ / スプライトシート）の「保存・読み込み・削除」の共通の純ロジック。
// 標準ライブラリだけに依存する（単体テスト: tests/tool_doc_test.cpp）。
//
// 守りたいこと:
//   ・ファイル名は 1 つの名前だけを受け取る。'/' '\' '..' ドライブ指定 禁止文字 予約名 は断る
//     （assets/vfx/ の外へ書く・既存のファイルを壊す名前を作らせない）
//   ・既存のファイルへ書くとき（現在開いているファイル自身を除く）は確認する
//   ・中身が最後に保存 / 読み込みした状態と違うときだけ「未保存」と見なす
#include <cctype>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace dx12e::tooldoc
{

enum class NameError
{
    None,
    Empty,          // 空（空白とドットだけを含む）
    Separator,      // '/' '\' を含む（別のフォルダを指せてしまう）
    DotDot,         // ".." を含む
    DriveSpec,      // ドライブ指定（"C:" など）
    IllegalChar,    // < > : " | ? * と制御文字
    Reserved,       // CON / PRN / AUX / NUL / COM1-9 / LPT1-9
    TooLong,
};

namespace detail
{
inline bool IsSpace(char c) { return c == ' ' || c == '\t'; }

inline bool EndsWithNoCase(const std::string& s, std::string_view ext)
{
    if (s.size() < ext.size()) return false;
    const size_t off = s.size() - ext.size();
    for (size_t i = 0; i < ext.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[off + i])) != std::tolower(static_cast<unsigned char>(ext[i])))
            return false;
    return true;
}

inline bool IsReservedStem(std::string_view stem)
{
    const size_t dot = stem.find('.');
    if (dot != std::string_view::npos) stem = stem.substr(0, dot);
    while (!stem.empty() && IsSpace(stem.back())) stem.remove_suffix(1);
    std::string up;
    for (char c : stem) up.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    if (up == "CON" || up == "PRN" || up == "AUX" || up == "NUL") return true;
    return up.size() == 4 && (up.compare(0, 3, "COM") == 0 || up.compare(0, 3, "LPT") == 0) && up[3] >= '1' && up[3] <= '9';
}
} // namespace detail

struct NameResult
{
    NameError   error = NameError::None;
    std::string stem;   // error == None のときだけ有効（拡張子なし・前後の空白と末尾のドットを除いたもの）
    bool Ok() const { return error == NameError::None; }
};

// 入力欄の文字列から、保存するファイルの「拡張子を除いた名前」を作る。ext は ".json" のように '.' 付きで渡す。
// 入力が既に ext で終わっていれば（大文字小文字を問わず）重ねない。
inline NameResult StemFromInput(std::string_view input, std::string_view ext)
{
    using namespace detail;
    NameResult r;
    std::string s(input);
    auto trim = [&s]() {
        while (!s.empty() && (IsSpace(s.back()) || s.back() == '.')) s.pop_back();
        size_t b = 0;
        while (b < s.size() && IsSpace(s[b])) ++b;
        s.erase(0, b);
    };
    trim();
    while (!ext.empty() && EndsWithNoCase(s, ext)) { s.resize(s.size() - ext.size()); trim(); }
    if (s.empty()) { r.error = NameError::Empty; return r; }
    if (s.find('/') != std::string::npos || s.find('\\') != std::string::npos) { r.error = NameError::Separator; return r; }
    if (s.find("..") != std::string::npos) { r.error = NameError::DotDot; return r; }
    if (s.size() >= 2 && s[1] == ':' && std::isalpha(static_cast<unsigned char>(s[0]))) { r.error = NameError::DriveSpec; return r; }
    for (char c : s)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) { r.error = NameError::IllegalChar; return r; }
        switch (c)
        {
        case '<': case '>': case ':': case '"': case '|': case '?': case '*': r.error = NameError::IllegalChar; return r;
        default: break;
        }
    }
    if (IsReservedStem(s)) { r.error = NameError::Reserved; return r; }
    if (s.size() > 120) { r.error = NameError::TooLong; return r; }
    r.stem = std::move(s);
    return r;
}

// 画面に出す標準語の説明。None は空文字。
inline const char* NameErrorMessage(NameError e)
{
    switch (e)
    {
    case NameError::Empty:       return "名前を入力してください";
    case NameError::Separator:   return "名前に / や \\ は使えません";
    case NameError::DotDot:      return "名前に .. は使えません";
    case NameError::DriveSpec:   return "ドライブ名は使えません";
    case NameError::IllegalChar: return "名前に使えない文字があります（< > : \" | ? * など）";
    case NameError::Reserved:    return "この名前は Windows の予約名のため使えません";
    case NameError::TooLong:     return "名前が長すぎます";
    case NameError::None:        break;
    }
    return "";
}

// 保存先 target に書くとき、上書きの確認が要るか。
//   targetExists  … target に既にファイルがある
//   currentPath   … いま開いているファイル（空 = 未保存の新規）
// 既にある、かつ「いま開いているファイルそのもの」ではないときだけ確認する
// （開いているファイルへの上書き保存は普通の保存）。Windows は大文字小文字を区別しない。
inline bool NeedsOverwriteConfirm(bool targetExists, const std::string& target, const std::string& currentPath)
{
    if (!targetExists) return false;
    if (currentPath.empty()) return true;
    std::error_code ec;
    const std::filesystem::path a(target), b(currentPath);
    if (std::filesystem::equivalent(a, b, ec) && !ec) return false;
    std::string x = a.lexically_normal().generic_string(), y = b.lexically_normal().generic_string();
    for (char& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : y) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return x != y;
}

// 未保存の変更があるか。baseline は最後に保存 / 読み込みしたときの中身、now は今の中身（どちらも直列化した文字列）。
inline bool IsDirty(const std::string& baseline, const std::string& now) { return baseline != now; }

// 「未保存か」の判定結果を、同じフレームの間は使い回す入れ物。
// 判定は中身の直列化（JSON 組み立て + 文字列比較）で重いので、窓が毎フレーム何度も呼んでも 1 フレームに 1 回だけ計算する。
// frame は呼び出し側が持つ単調なフレーム番号（ImGui::GetFrameCount()）。保存・読み込みで基準が変わったら Invalidate する。
struct DirtyCache
{
    int  frame = -1000000;
    bool value = false;
    int  computeCount = 0;   // 計算した回数（テスト用）

    template <class Compute>
    bool Get(int currentFrame, Compute&& compute)
    {
        if (frame != currentFrame)
        {
            value = compute();
            frame = currentFrame;
            ++computeCount;
        }
        return value;
    }
    void Invalidate() { frame = -1000000; }
};

} // namespace dx12e::tooldoc
