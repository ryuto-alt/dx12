#include "scripting/ScriptErrorInfo.h"

#include <cctype>
#include <cstdlib>

namespace dx12e::scripterr
{

namespace
{
// パスに使えない（= トークンの区切りになる）文字
bool IsDelim(char c)
{
    switch (c)
    {
    case ' ': case '\t': case '\r': case '\n': case '"': case '\'': case '(': case ')':
    case '<': case '>': case '[': case ']': case ',': case ';': case '`':
        return true;
    default:
        return false;
    }
}

// from 以降で最初の `.lua:<数字>` を探し、そのトークン全体（ファイル名）と行番号を返す。
// 戻り値: 見つかったトークンの終わり（行番号の直後）。無ければ npos。
std::size_t FindLuaLoc(const std::string& s, std::size_t from, std::string& file, int& line, std::size_t* beginOut = nullptr)
{
    std::size_t pos = from;
    while ((pos = s.find(".lua:", pos)) != std::string::npos)
    {
        const std::size_t numBeg = pos + 5;
        std::size_t numEnd = numBeg;
        while (numEnd < s.size() && std::isdigit(static_cast<unsigned char>(s[numEnd]))) ++numEnd;
        if (numEnd == numBeg) { pos += 5; continue; }   // ".lua:" の後ろが数字でない

        std::size_t b = pos;
        while (b > 0 && !IsDelim(s[b - 1])) --b;
        file = s.substr(b, pos + 4 - b);   // ".lua" まで
        line = std::atoi(s.substr(numBeg, numEnd - numBeg).c_str());
        if (beginOut) *beginOut = b;
        return numEnd;
    }
    return std::string::npos;
}

std::string Trim(const std::string& s)
{
    std::size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}
} // namespace

bool FindLocation(const std::string& text, std::string& file, int& line)
{
    return FindLuaLoc(text, 0, file, line) != std::string::npos;
}

Info Parse(const std::string& text)
{
    Info info;
    if (text.empty()) return info;

    // メッセージ本文が複数行のとき（error("a\nb")）に備え、"stack traceback:" の行が来るまでを本文とする
    std::string body;
    std::string tb;
    {
        const std::size_t tbPos = text.find("stack traceback:");
        if (tbPos != std::string::npos)
        {
            body = Trim(text.substr(0, tbPos));
            const std::size_t nl = text.find('\n', tbPos);
            tb = nl == std::string::npos ? std::string() : text.substr(nl + 1);
        }
        else
        {
            body = Trim(text);
        }
    }

    // 位置: 本文の最初の .lua:行。無ければスタックの最初の Lua フレーム
    std::string f; int ln = 0;
    std::size_t locBeg = 0;
    const std::size_t locEnd = FindLuaLoc(body, 0, f, ln, &locBeg);
    if (locEnd != std::string::npos)
    {
        info.file = f; info.line = ln;
        // 先頭が "file:line: " なら本文から外す
        const std::string firstLine = body.substr(0, body.find('\n'));
        if (locBeg == 0 && locEnd < firstLine.size() && firstLine[locEnd] == ':')
        {
            std::size_t m = locEnd + 1;
            while (m < body.size() && body[m] == ' ') ++m;
            info.message = body.substr(m);
        }
        else
        {
            info.message = body;
        }
    }
    else
    {
        info.message = body;
    }

    // traceback の各行
    std::size_t p = 0;
    while (p < tb.size())
    {
        std::size_t nl = tb.find('\n', p);
        if (nl == std::string::npos) nl = tb.size();
        const std::string line = Trim(tb.substr(p, nl - p));
        p = nl + 1;
        if (line.empty()) continue;
        Frame fr;
        fr.text = line;
        std::string ff; int fl = 0;
        if (FindLuaLoc(line, 0, ff, fl) != std::string::npos) { fr.file = ff; fr.line = fl; }
        info.stack.push_back(std::move(fr));
    }

    if (info.file.empty())
    {
        for (const Frame& fr : info.stack)
            if (!fr.file.empty()) { info.file = fr.file; info.line = fr.line; break; }
    }
    return info;
}

std::string Location(const Info& info)
{
    if (info.file.empty()) return {};
    return info.file + ":" + std::to_string(info.line);
}

} // namespace dx12e::scripterr
