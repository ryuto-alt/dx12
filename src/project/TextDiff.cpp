#include "project/TextDiff.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace dx12e::textdiff
{

namespace
{

struct RawLine
{
    std::string text;       // 改行なし・'\r' なし
    bool        cr = false; // "\r\n" で終わっていた
};

struct SplitInfo
{
    std::vector<RawLine> lines;
    size_t lfCount = 0;       // "\n" だけで終わる行の数
    size_t crlfCount = 0;     // "\r\n" で終わる行の数
    bool   finalNewline = false;
};

SplitInfo SplitRaw(std::string_view text)
{
    SplitInfo si;
    size_t pos = 0;
    while (pos < text.size())
    {
        const size_t nl = text.find('\n', pos);
        RawLine ln;
        if (nl == std::string_view::npos)
        {
            ln.text.assign(text.substr(pos));
            si.lines.push_back(std::move(ln));
            si.finalNewline = false;
            break;
        }
        size_t end = nl;
        if (end > pos && text[end - 1] == '\r') { ln.cr = true; --end; }
        ln.text.assign(text.substr(pos, end - pos));
        if (ln.cr) ++si.crlfCount; else ++si.lfCount;
        si.lines.push_back(std::move(ln));
        pos = nl + 1;
        si.finalNewline = true;
    }
    return si;
}

EolStyle StyleOf(const SplitInfo& s)
{
    if (s.lfCount && s.crlfCount) return EolStyle::Mixed;
    if (s.crlfCount) return EolStyle::CrLf;
    if (s.lfCount) return EolStyle::Lf;
    return EolStyle::None;
}

size_t CountLines(std::string_view t)
{
    if (t.empty()) return 0;
    size_t n = static_cast<size_t>(std::count(t.begin(), t.end(), '\n'));
    if (t.back() != '\n') ++n;
    return n;
}

// UTF-8 の先頭バイトから 1 文字の長さ（不正なら 1）
size_t Utf8Len(const std::string& s, size_t i)
{
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t n = 1;
    if (c >= 0xF0) n = 4; else if (c >= 0xE0) n = 3; else if (c >= 0xC0) n = 2;
    if (i + n > s.size()) return 1;
    for (size_t k = 1; k < n; ++k)
        if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return 1;
    return n;
}

// 文字列を「1 文字 = 1 つの整数」の列にする。offs[i] は i 文字目のバイト位置（最後に全長を足す）。
void ToCodes(const std::string& s, std::vector<unsigned>& codes, std::vector<size_t>& offs)
{
    codes.clear();
    offs.clear();
    for (size_t i = 0; i < s.size();)
    {
        const size_t n = Utf8Len(s, i);
        unsigned v = 0;
        for (size_t k = 0; k < n; ++k) v = (v << 8) | static_cast<unsigned char>(s[i + k]);
        // 1 バイトの文字は値そのまま。多バイトは衝突しにくいようにそのまま詰める（4 バイトで 32bit に収まる）
        codes.push_back(v);
        offs.push_back(i);
        i += n;
    }
    offs.push_back(s.size());
}

// 変わった文字範囲 → バイト範囲（隣接はまとめる）
void MarkSpans(const std::vector<char>& flags, const std::vector<size_t>& offs,
               std::vector<std::pair<size_t, size_t>>& out)
{
    out.clear();
    size_t i = 0;
    while (i < flags.size())
    {
        if (!flags[i]) { ++i; continue; }
        size_t j = i;
        while (j < flags.size() && flags[j]) ++j;
        out.emplace_back(offs[i], offs[j]);
        i = j;
    }
}

// Myers の本体（先頭・末尾の一致は呼び出し側で除いてある）。成功したら true。
bool MyersCore(const std::vector<unsigned>& a, size_t aBeg, size_t aEnd,
               const std::vector<unsigned>& b, size_t bBeg, size_t bEnd,
               int maxD, std::vector<char>& delA, std::vector<char>& insB)
{
    const int N = static_cast<int>(aEnd - aBeg);
    const int M = static_cast<int>(bEnd - bBeg);
    if (N == 0)
    {
        for (size_t j = bBeg; j < bEnd; ++j) insB[j] = 1;
        return true;
    }
    if (M == 0)
    {
        for (size_t i = aBeg; i < aEnd; ++i) delA[i] = 1;
        return true;
    }
    const int dMax = (std::min)(maxD, N + M);
    const int off = dMax + 1;
    std::vector<int> v(static_cast<size_t>(2 * dMax + 3), 0);
    std::vector<std::vector<int>> trace;   // trace[d] = d 手目の終わりの v の [-d, d]
    int found = -1;
    for (int d = 0; d <= dMax && found < 0; ++d)
    {
        for (int k = -d; k <= d; k += 2)
        {
            int x;
            if (k == -d || (k != d && v[static_cast<size_t>(off + k - 1)] < v[static_cast<size_t>(off + k + 1)]))
                x = v[static_cast<size_t>(off + k + 1)];
            else
                x = v[static_cast<size_t>(off + k - 1)] + 1;
            int y = x - k;
            while (x < N && y < M && a[aBeg + static_cast<size_t>(x)] == b[bBeg + static_cast<size_t>(y)]) { ++x; ++y; }
            v[static_cast<size_t>(off + k)] = x;
            if (x >= N && y >= M) { found = d; break; }
        }
        if (found < 0)
        {
            std::vector<int> slice(static_cast<size_t>(2 * d + 1));
            for (int k = -d; k <= d; ++k) slice[static_cast<size_t>(k + d)] = v[static_cast<size_t>(off + k)];
            trace.push_back(std::move(slice));
        }
    }
    if (found < 0) return false;

    int x = N, y = M;
    for (int d = found; d > 0; --d)
    {
        const std::vector<int>& prev = trace[static_cast<size_t>(d - 1)];
        auto pv = [&](int k) { return prev[static_cast<size_t>(k + (d - 1))]; };
        const int k = x - y;
        int prevK;
        if (k == -d || (k != d && pv(k - 1) < pv(k + 1))) prevK = k + 1; else prevK = k - 1;
        const int prevX = pv(prevK);
        const int prevY = prevX - prevK;
        while (x > prevX && y > prevY) { --x; --y; }   // 斜め（一致）
        if (x == prevX)
            insB[bBeg + static_cast<size_t>(y - 1)] = 1;   // 下へ = b の追加
        else
            delA[aBeg + static_cast<size_t>(x - 1)] = 1;   // 右へ = a の削除
        x = prevX;
        y = prevY;
    }
    return true;
}

} // namespace

bool MyersDiff(const std::vector<unsigned>& a, const std::vector<unsigned>& b, int maxD,
               std::vector<char>& delA, std::vector<char>& insB)
{
    delA.assign(a.size(), 0);
    insB.assign(b.size(), 0);
    size_t pre = 0;
    while (pre < a.size() && pre < b.size() && a[pre] == b[pre]) ++pre;
    size_t suf = 0;
    while (suf < a.size() - pre && suf < b.size() - pre && a[a.size() - 1 - suf] == b[b.size() - 1 - suf]) ++suf;
    const size_t aEnd = a.size() - suf, bEnd = b.size() - suf;
    if (MyersCore(a, pre, aEnd, b, pre, bEnd, maxD, delA, insB)) return true;
    // 打ち切り: 真ん中を全部変更にする
    for (size_t i = pre; i < aEnd; ++i) delA[i] = 1;
    for (size_t j = pre; j < bEnd; ++j) insB[j] = 1;
    return false;
}

std::vector<std::string> SplitLines(std::string_view text)
{
    SplitInfo si = SplitRaw(text);
    std::vector<std::string> out;
    out.reserve(si.lines.size());
    for (auto& l : si.lines) out.push_back(std::move(l.text));
    return out;
}

DiffResult Diff(std::string_view oldText, std::string_view newText, const DiffOptions& opt)
{
    DiffResult r;
    r.oldBytes = oldText.size();
    r.newBytes = newText.size();

    auto hasNul = [](std::string_view t) { return std::memchr(t.data(), 0, t.size()) != nullptr; };
    if (hasNul(oldText) || hasNul(newText))
    {
        r.binary = true;
        r.identical = (oldText == newText);
        return r;
    }
    if (oldText.size() > opt.maxBytes || newText.size() > opt.maxBytes)
    {
        r.truncated = true;
        r.oldLines = CountLines(oldText);
        r.newLines = CountLines(newText);
        r.identical = (oldText == newText);
        return r;
    }

    const SplitInfo so = SplitRaw(oldText);
    const SplitInfo sn = SplitRaw(newText);
    r.oldLines = so.lines.size();
    r.newLines = sn.lines.size();
    r.oldEol = StyleOf(so);
    r.newEol = StyleOf(sn);
    r.eolChanged = r.oldEol != EolStyle::None && r.newEol != EolStyle::None && r.oldEol != r.newEol;
    r.oldFinalNewline = so.finalNewline;
    r.newFinalNewline = sn.finalNewline;
    r.finalNewlineChanged = !so.lines.empty() && !sn.lines.empty() && so.finalNewline != sn.finalNewline;

    // 行 → 整数
    std::unordered_map<std::string, unsigned> ids;
    auto idOf = [&](const RawLine& l) {
        std::string key = l.text;
        if (!opt.ignoreEol && l.cr) key.push_back('\r');
        return ids.emplace(std::move(key), static_cast<unsigned>(ids.size())).first->second;
    };
    std::vector<unsigned> a, b;
    a.reserve(so.lines.size());
    b.reserve(sn.lines.size());
    for (const auto& l : so.lines) a.push_back(idOf(l));
    for (const auto& l : sn.lines) b.push_back(idOf(l));

    std::vector<char> delA, insB;
    const bool exact = MyersDiff(a, b, opt.maxEditDistance, delA, insB);
    r.approximate = !exact;

    // 行の列へ。変更ブロックは「削除の連続 → 追加の連続」の順に出す。
    size_t i = 0, j = 0;
    r.rows.reserve(a.size() + b.size());
    std::vector<unsigned> codesA, codesB;
    std::vector<size_t> offsA, offsB;
    std::vector<char> flagsA, flagsB;
    while (i < a.size() || j < b.size())
    {
        if ((i < a.size() && delA[i]) || (j < b.size() && insB[j]))
        {
            const size_t blockStart = r.rows.size();
            const size_t delBegin = r.rows.size();
            while (i < a.size() && delA[i])
            {
                DiffRow row;
                row.op = RowOp::Delete;
                row.oldLine = static_cast<int>(i + 1);
                row.text = so.lines[i].text;
                r.rows.push_back(std::move(row));
                ++i;
                ++r.removed;
            }
            const size_t insBegin = r.rows.size();
            while (j < b.size() && insB[j])
            {
                DiffRow row;
                row.op = RowOp::Insert;
                row.newLine = static_cast<int>(j + 1);
                row.text = sn.lines[j].text;
                r.rows.push_back(std::move(row));
                ++j;
                ++r.added;
            }
            if (opt.charLevel)
            {
                const size_t pairs = (std::min)(insBegin - delBegin, r.rows.size() - insBegin);
                for (size_t p = 0; p < pairs; ++p)
                {
                    DiffRow& d = r.rows[delBegin + p];
                    DiffRow& n = r.rows[insBegin + p];
                    ToCodes(d.text, codesA, offsA);
                    ToCodes(n.text, codesB, offsB);
                    if (codesA.size() > opt.maxCharLineLength || codesB.size() > opt.maxCharLineLength) continue;
                    MyersDiff(codesA, codesB, opt.maxCharEditDistance, flagsA, flagsB);
                    MarkSpans(flagsA, offsA, d.spans);
                    MarkSpans(flagsB, offsB, n.spans);
                }
            }
            r.changes.push_back({blockStart, r.rows.size() - blockStart});
        }
        else
        {
            DiffRow row;
            row.op = RowOp::Equal;
            row.oldLine = static_cast<int>(i + 1);
            row.newLine = static_cast<int>(j + 1);
            row.text = sn.lines[j].text;
            r.rows.push_back(std::move(row));
            ++i;
            ++j;
            ++r.unchanged;
        }
    }
    r.identical = r.added == 0 && r.removed == 0;

    // hunks（文脈つき）
    if (!r.changes.empty())
    {
        std::vector<int> oldBefore(r.rows.size() + 1, 0), newBefore(r.rows.size() + 1, 0);
        for (size_t k = 0; k < r.rows.size(); ++k)
        {
            oldBefore[k + 1] = oldBefore[k] + (r.rows[k].op != RowOp::Insert ? 1 : 0);
            newBefore[k + 1] = newBefore[k] + (r.rows[k].op != RowOp::Delete ? 1 : 0);
        }
        const size_t ctx = static_cast<size_t>((std::max)(0, opt.contextLines));
        size_t hs = 0, he = 0;
        bool open = false;
        auto flush = [&]() {
            if (!open) return;
            Hunk h;
            h.firstRow = hs;
            h.rowCount = he - hs;
            h.oldCount = oldBefore[he] - oldBefore[hs];
            h.newCount = newBefore[he] - newBefore[hs];
            h.oldStart = h.oldCount ? oldBefore[hs] + 1 : oldBefore[hs];
            h.newStart = h.newCount ? newBefore[hs] + 1 : newBefore[hs];
            r.hunks.push_back(h);
            open = false;
        };
        for (const ChangeBlock& cb : r.changes)
        {
            const size_t s = cb.firstRow > ctx ? cb.firstRow - ctx : 0;
            const size_t e = (std::min)(r.rows.size(), cb.firstRow + cb.rowCount + ctx);
            if (open && s <= he) { he = (std::max)(he, e); continue; }
            flush();
            hs = s; he = e; open = true;
        }
        flush();
    }
    return r;
}

std::string ToUnifiedDiff(const DiffResult& r, const std::string& oldName, const std::string& newName)
{
    if (r.hunks.empty()) return {};
    std::string out = "--- " + oldName + "\n+++ " + newName + "\n";
    for (const Hunk& h : r.hunks)
    {
        out += "@@ -" + std::to_string(h.oldStart) + "," + std::to_string(h.oldCount) +
               " +" + std::to_string(h.newStart) + "," + std::to_string(h.newCount) + " @@\n";
        for (size_t k = h.firstRow; k < h.firstRow + h.rowCount; ++k)
        {
            const DiffRow& row = r.rows[k];
            out += row.op == RowOp::Equal ? ' ' : (row.op == RowOp::Delete ? '-' : '+');
            out += row.text;
            out += '\n';
        }
    }
    return out;
}

} // namespace dx12e::textdiff
