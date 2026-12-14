#pragma once
// ===========================================================================
// プレイ記録のエラー署名（docs/DEBUG_TOOLS_DESIGN.md §2.2）。純関数・標準ライブラリだけ。
//
// 同じ原因のエラーを「同じもの」と数えるための 64bit ハッシュ。MCP（TypeScript）側も同じ式を実装し、
// tests/data/playlog/sig_vectors.json を両方が読んで同じ値になることを確かめる。式を変えたら
// vectors を作り直し、version を上げること（台帳の署名が全部変わるので、通常は変えない）。
//
// 仕様（TS で実装するときの正）:
//   1. メッセージの正規化 NormalizeMessage(msg)
//        走査は先頭から 1 バイトずつ。UTF-8 の多バイト文字は ASCII の語の一部にならないのでそのまま写す。
//        a. ' または " に出会ったら、同じ引用符が次に現れる位置を探す。見つかれば「引用符 + '#' + 引用符」を出し、
//           閉じ引用符の次から続ける（中身は捨てる。エスケープは見ない）。見つからなければその 1 文字をそのまま写す。
//        b. [A-Za-z0-9_] の連なりを 1 語とみなし、次のどれかなら語全体を '#' 1 文字にする:
//             - 先頭が "0x" / "0X" で、残りが 16 進数字だけ（1 文字以上）
//             - 全部が 10 進数字
//             - 長さ 8 以上で、全部が 16 進数字（アドレス・ハッシュ）
//           どれでもなければ語をそのまま写す（"player1" や "OnUpdate" は変えない）。
//        c. 上以外の 1 バイトはそのまま写す。
//        d. 最後に、空白（スペース・タブ・改行・復帰）の連なりを 1 つのスペースにし、前後のスペースを削る。
//   2. 署名 = FNV-1a 64bit（初期値 0xcbf29ce484222325、素数 0x100000001b3）を、次の UTF-8 文字列に掛けた値を
//      小文字 16 桁の 16 進で。
//        k + "|" + script + "|" + line + "|" + NormalizeMessage(msg)
//      script はプロジェクト内の相対パス（'\' は '/' にして渡す。無ければ空）、line は 10 進（無ければ 0）。
// ===========================================================================
#include <cstdint>
#include <string>

namespace dx12e::playlog
{

inline bool SigIsWordChar(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
inline bool SigIsHexDigit(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
inline bool SigIsDecDigit(unsigned char c) { return c >= '0' && c <= '9'; }

inline std::string NormalizeMessage(const std::string& msg)
{
    std::string out;
    out.reserve(msg.size());
    size_t i = 0;
    const size_t n = msg.size();
    while (i < n)
    {
        const unsigned char c = static_cast<unsigned char>(msg[i]);
        if (c == '\'' || c == '"')
        {
            const size_t close = msg.find(static_cast<char>(c), i + 1);
            if (close != std::string::npos)
            {
                out += static_cast<char>(c);
                out += '#';
                out += static_cast<char>(c);
                i = close + 1;
                continue;
            }
            out += static_cast<char>(c);
            ++i;
            continue;
        }
        if (SigIsWordChar(c))
        {
            size_t j = i;
            while (j < n && SigIsWordChar(static_cast<unsigned char>(msg[j]))) ++j;
            const size_t len = j - i;
            bool numeric = false;
            if (len >= 3 && msg[i] == '0' && (msg[i + 1] == 'x' || msg[i + 1] == 'X'))
            {
                numeric = true;
                for (size_t k = i + 2; k < j; ++k)
                    if (!SigIsHexDigit(static_cast<unsigned char>(msg[k]))) { numeric = false; break; }
            }
            if (!numeric)
            {
                bool allDec = true, allHex = true;
                for (size_t k = i; k < j; ++k)
                {
                    const unsigned char d = static_cast<unsigned char>(msg[k]);
                    if (!SigIsDecDigit(d)) allDec = false;
                    if (!SigIsHexDigit(d)) allHex = false;
                }
                numeric = allDec || (len >= 8 && allHex);
            }
            if (numeric) out += '#';
            else out.append(msg, i, len);
            i = j;
            continue;
        }
        out += static_cast<char>(c);
        ++i;
    }
    // 空白の畳み込み
    std::string res;
    res.reserve(out.size());
    bool pendingSpace = false;
    for (char ch : out)
    {
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') { pendingSpace = true; continue; }
        if (pendingSpace && !res.empty()) res += ' ';
        pendingSpace = false;
        res += ch;
    }
    return res;
}

inline uint64_t Fnv1a64(const std::string& s)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : s)
    {
        h ^= c;
        h *= 0x100000001b3ull;
    }
    return h;
}

inline std::string Hex16(uint64_t v)
{
    static const char* kDigits = "0123456789abcdef";
    std::string s(16, '0');
    for (int i = 15; i >= 0; --i) { s[static_cast<size_t>(i)] = kDigits[v & 0xF]; v >>= 4; }
    return s;
}

// 署名の入力文字列（テストが中間値を見る用）。
inline std::string SigInput(const std::string& k, const std::string& script, int line, const std::string& msg)
{
    std::string sc = script;
    for (char& c : sc) if (c == '\\') c = '/';
    return k + "|" + sc + "|" + std::to_string(line) + "|" + NormalizeMessage(msg);
}

inline std::string MakeSig(const std::string& k, const std::string& script, int line, const std::string& msg)
{
    return Hex16(Fnv1a64(SigInput(k, script, line, msg)));
}

} // namespace dx12e::playlog
