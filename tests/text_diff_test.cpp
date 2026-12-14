// TextDiff（Myers の行差分 + 行内の文字差分）の単体テスト。外部フレームワーク不要（終了コードで合否）。

#include "project/TextDiff.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace dx12e::textdiff;

namespace
{
int g_failures = 0;
int g_checks   = 0;
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

// 行の列から旧・新のテキストを組み直して、元と一致するか（差分の健全性）
static bool Reconstructs(const DiffResult& r, const std::string& oldT, const std::string& newT)
{
    std::vector<std::string> o, n;
    for (const auto& row : r.rows)
    {
        if (row.op != RowOp::Insert) o.push_back(row.text);
        if (row.op != RowOp::Delete) n.push_back(row.text);
    }
    return o == SplitLines(oldT) && n == SplitLines(newT);
}

static void Test_Identical()
{
    const DiffResult r = Diff("a\nb\nc\n", "a\nb\nc\n");
    CHECK(r.identical);
    CHECK(r.added == 0 && r.removed == 0 && r.unchanged == 3);
    CHECK(r.changes.empty() && r.hunks.empty());
    CHECK(ToUnifiedDiff(r, "a", "b").empty());
    const DiffResult e = Diff("", "");
    CHECK(e.identical && e.rows.empty());
}

static void Test_InsertDelete()
{
    const DiffResult r = Diff("a\nb\nc\n", "a\nX\nb\nc\nY\n");
    CHECK(r.added == 2 && r.removed == 0 && r.unchanged == 3);
    CHECK(r.changes.size() == 2);
    CHECK(r.rows[1].op == RowOp::Insert && r.rows[1].text == "X" && r.rows[1].newLine == 2 && r.rows[1].oldLine == 0);
    CHECK(Reconstructs(r, "a\nb\nc\n", "a\nX\nb\nc\nY\n"));

    const DiffResult d = Diff("a\nb\nc\n", "a\nc\n");
    CHECK(d.removed == 1 && d.added == 0);
    CHECK(d.rows[1].op == RowOp::Delete && d.rows[1].oldLine == 2);

    const DiffResult fromEmpty = Diff("", "x\ny\n");
    CHECK(fromEmpty.added == 2 && fromEmpty.removed == 0);
    const DiffResult toEmpty = Diff("x\ny\n", "");
    CHECK(toEmpty.removed == 2 && toEmpty.added == 0);
}

static void Test_CharSpans()
{
    const DiffResult r = Diff("hello world\n", "hello brave world\n");
    CHECK(r.removed == 1 && r.added == 1);
    // 組になった行: 削除行は変わった範囲なし（「brave 」が増えただけ）、追加行に "brave " の範囲
    const DiffRow* ins = nullptr;
    const DiffRow* del = nullptr;
    for (const auto& row : r.rows)
    {
        if (row.op == RowOp::Insert) ins = &row;
        if (row.op == RowOp::Delete) del = &row;
    }
    CHECK(ins && del);
    if (ins && del)
    {
        CHECK(del->spans.empty());
        CHECK(ins->spans.size() == 1);
        if (ins->spans.size() == 1)
            CHECK(ins->text.substr(ins->spans[0].first, ins->spans[0].second - ins->spans[0].first).find("brave") != std::string::npos);
    }

    // 1 文字の置換
    const DiffResult s = Diff("int x = 1;\n", "int x = 2;\n");
    const DiffRow* ds = nullptr;
    for (const auto& row : s.rows) if (row.op == RowOp::Delete) ds = &row;
    CHECK(ds && ds->spans.size() == 1 && ds->spans[0].second - ds->spans[0].first == 1 && ds->text[ds->spans[0].first] == '1');

    // charLevel = false
    DiffOptions o;
    o.charLevel = false;
    const DiffResult n = Diff("int x = 1;\n", "int x = 2;\n", o);
    for (const auto& row : n.rows) CHECK(row.spans.empty());
}

static void Test_Utf8Spans()
{
    // 日本語: 範囲は文字の途中で切れない
    const std::string a = "プレイヤーの速度\n";
    const std::string b = "プレイヤーの体力\n";
    const DiffResult r = Diff(a, b);
    for (const auto& row : r.rows)
    {
        if (row.op == RowOp::Equal) continue;
        CHECK(row.spans.size() == 1);
        for (const auto& sp : row.spans)
        {
            CHECK(sp.first % 3 == 0 && sp.second % 3 == 0);   // 3 バイト文字の境界
            CHECK(sp.second - sp.first == 6);                 // 「速度」「体力」の 2 文字
        }
    }
}

static void Test_Eol()
{
    // CRLF と LF の違いは行の差分にしない
    const DiffResult r = Diff("a\r\nb\r\n", "a\nb\n");
    CHECK(r.identical && r.unchanged == 2);
    CHECK(r.oldEol == EolStyle::CrLf && r.newEol == EolStyle::Lf && r.eolChanged);

    // ignoreEol = false なら違いになる
    DiffOptions o;
    o.ignoreEol = false;
    const DiffResult s = Diff("a\r\nb\r\n", "a\nb\n", o);
    CHECK(!s.identical && s.removed == 2 && s.added == 2);

    // 最終改行の有無
    const DiffResult f = Diff("a\nb", "a\nb\n");
    CHECK(f.identical && f.finalNewlineChanged && !f.oldFinalNewline && f.newFinalNewline);
    CHECK(f.rows.size() == 2);

    // 混在
    const DiffResult m = Diff("a\r\nb\n", "a\r\nb\n");
    CHECK(m.oldEol == EolStyle::Mixed && !m.eolChanged);

    // 改行なしの 1 行
    const DiffResult one = Diff("abc", "abd");
    CHECK(one.oldEol == EolStyle::None && !one.eolChanged && one.removed == 1 && one.added == 1);
}

static void Test_Hunks()
{
    std::string a, b;
    for (int i = 1; i <= 30; ++i) a += "line" + std::to_string(i) + "\n";
    b = a;
    // 5 行目と 25 行目を変える
    b.replace(b.find("line5\n"), 6, "LINE5\n");
    b.replace(b.find("line25\n"), 7, "LINE25\n");
    const DiffResult r = Diff(a, b);
    CHECK(r.changes.size() == 2);
    CHECK(r.hunks.size() == 2);
    if (r.hunks.size() == 2)
    {
        CHECK(r.hunks[0].oldStart == 2 && r.hunks[0].oldCount == 7 && r.hunks[0].newCount == 7);
        CHECK(r.hunks[1].oldStart == 22);
    }
    const std::string u = ToUnifiedDiff(r, "a/f", "b/f");
    CHECK(u.find("--- a/f\n+++ b/f\n@@ -2,7 +2,7 @@\n") == 0);
    CHECK(u.find("-line5\n+LINE5\n") != std::string::npos);

    // 近い変更は 1 つの hunk にまとまる
    std::string c = a;
    c.replace(c.find("line5\n"), 6, "LINE5\n");
    c.replace(c.find("line8\n"), 6, "LINE8\n");
    const DiffResult nearDiff = Diff(a, c);   // (near は windows.h のマクロ。テスト PCH が windows.h を先に入れるので別名にする)
    CHECK(nearDiff.changes.size() == 2 && nearDiff.hunks.size() == 1);
}

static void Test_Limits()
{
    // 巨大入力は要約のみ
    DiffOptions o;
    o.maxBytes = 100;
    const std::string big(500, 'x');
    const DiffResult r = Diff(big + "\n", big + "y\n", o);
    CHECK(r.truncated && r.rows.empty());
    CHECK(r.oldLines == 1 && r.newLines == 1 && r.oldBytes == 501 && r.newBytes == 502);

    // バイナリ
    const std::string bin("ab\0cd", 5);
    const DiffResult b = Diff(bin, "ab\n");
    CHECK(b.binary && b.rows.empty());

    // 編集距離の打ち切り
    std::string a, c;
    for (int i = 0; i < 50; ++i) { a += "a" + std::to_string(i) + "\n"; c += "b" + std::to_string(i) + "\n"; }
    DiffOptions lim;
    lim.maxEditDistance = 10;
    const DiffResult ap = Diff(a, c, lim);
    CHECK(ap.approximate);
    CHECK(ap.removed == 50 && ap.added == 50);
    CHECK(Reconstructs(ap, a, c));
    const DiffResult ex = Diff(a, c);
    CHECK(!ex.approximate && ex.removed == 50 && ex.added == 50);
}

// 小さいランダム列で、Myers の結果が LCS から求めた最小編集と一致するか
static int LcsLen(const std::vector<unsigned>& a, const std::vector<unsigned>& b)
{
    std::vector<std::vector<int>> dp(a.size() + 1, std::vector<int>(b.size() + 1, 0));
    for (size_t i = 1; i <= a.size(); ++i)
        for (size_t j = 1; j <= b.size(); ++j)
            dp[i][j] = a[i - 1] == b[j - 1] ? dp[i - 1][j - 1] + 1 : (std::max)(dp[i - 1][j], dp[i][j - 1]);
    return dp[a.size()][b.size()];
}

static void Test_MyersRandom()
{
    std::mt19937 rng(12345);
    for (int t = 0; t < 300; ++t)
    {
        const size_t n = rng() % 25, m = rng() % 25;
        std::vector<unsigned> a(n), b(m);
        for (auto& v : a) v = rng() % 5;
        for (auto& v : b) v = rng() % 5;
        std::vector<char> del, ins;
        const bool ok = MyersDiff(a, b, 1000, del, ins);
        CHECK(ok);
        // 残った要素が同じ列か
        std::vector<unsigned> ka, kb;
        size_t dc = 0, ic = 0;
        for (size_t i = 0; i < n; ++i) { if (!del[i]) ka.push_back(a[i]); else ++dc; }
        for (size_t j = 0; j < m; ++j) { if (!ins[j]) kb.push_back(b[j]); else ++ic; }
        CHECK(ka == kb);
        CHECK(static_cast<int>(dc + ic) == static_cast<int>(n + m) - 2 * LcsLen(a, b));
    }
}

int main()
{
    Test_Identical();
    Test_InsertDelete();
    Test_CharSpans();
    Test_Utf8Spans();
    Test_Eol();
    Test_Hunks();
    Test_Limits();
    Test_MyersRandom();

    std::printf("TextDiff: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
