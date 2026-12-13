// GitHistoryGraph（git log の解析とレーン割り当て）の単体テスト。外部フレームワーク不要（終了コードで合否）。

#include "project/GitHistoryGraph.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e::githistory;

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

// git log -z の 1 件ぶん（7 フィールドをすべて NUL で終える）
static std::string Rec(const std::string& hash, const std::string& parents, const std::string& an, const std::string& ae,
                       const std::string& at, const std::string& refs, const std::string& subject)
{
    std::string s;
    for (const std::string* f : {&hash, &parents, &an, &ae, &at, &refs, &subject})
    {
        s += *f;
        s.push_back('\0');
    }
    return s;
}

static GitCommit C(const std::string& h, std::vector<std::string> parents)
{
    GitCommit c;
    c.hash = h;
    c.parents = std::move(parents);
    return c;
}

static void Test_Parse()
{
    const std::string h1(40, 'a'), h2(40, 'b'), h3(40, 'c');
    std::string out = Rec(h1, h2 + " " + h3, "山田 太郎", "taro@example.com", "1700000000",
                          "HEAD -> main, tag: v1.0, origin/main, origin/HEAD, feature/x", "マージ: 機能 \"x\" を入れる");
    out += Rec(h2, h3, "Bob", "bob@example.com", "1699999000", "", "second");
    out += Rec(h3, "", "Eve", "eve@example.com", "1699990000", "", "root commit");
    const ParseResult r = ParseGitLogEx(out);
    CHECK(!r.incomplete);
    CHECK(r.commits.size() == 3);
    if (r.commits.size() != 3) return;
    const GitCommit& c = r.commits[0];
    CHECK(c.hash == h1 && c.shortHash == std::string(7, 'a'));
    CHECK(c.parents.size() == 2 && c.parents[0] == h2 && c.parents[1] == h3);
    CHECK(c.authorName == "山田 太郎" && c.authorEmail == "taro@example.com" && c.time == 1700000000);
    CHECK(c.subject == "マージ: 機能 \"x\" を入れる");
    CHECK(c.refs.size() == 5);
    if (c.refs.size() == 5)
    {
        CHECK(c.refs[0].name == "main" && c.refs[0].kind == RefKind::Branch && c.refs[0].isHead);
        CHECK(c.refs[1].name == "v1.0" && c.refs[1].kind == RefKind::Tag);
        CHECK(c.refs[2].name == "origin/main" && c.refs[2].kind == RefKind::RemoteBranch);
        CHECK(c.refs[3].name == "origin/HEAD" && c.refs[3].kind == RefKind::RemoteBranch);
        CHECK(c.refs[4].name == "feature/x" && c.refs[4].kind == RefKind::Branch && !c.refs[4].isHead);
    }
    CHECK(r.commits[1].refs.empty() && r.commits[1].parents.size() == 1);
    CHECK(r.commits[2].parents.empty());

    // 切り離された HEAD
    const auto d = ParseRefNames("HEAD, main");
    CHECK(d.size() == 2 && d[0].kind == RefKind::Head && d[0].isHead && d[1].name == "main" && !d[1].isHead);

    // 空・端数・壊れた入力
    CHECK(ParseGitLog("").empty());
    const ParseResult cut = ParseGitLogEx(out + std::string("abc\0def", 7));
    CHECK(cut.incomplete && cut.commits.size() == 3);
    const ParseResult junk = ParseGitLogEx(std::string("x\0y\0", 4));
    CHECK(junk.incomplete && junk.commits.empty());
}

static void Test_Linear()
{
    // C → B → A（新しい順）
    const std::vector<GitCommit> cs = {C("c", {"b"}), C("b", {"a"}), C("a", {})};
    const auto rows = LayoutGraph(cs);
    CHECK(rows.size() == 3);
    for (const auto& r : rows) CHECK(r.column == 0 && r.columnCount == 1 && r.through.empty());
    CHECK(rows[0].up.empty() && rows[0].down.size() == 1 && rows[0].down[0].fromCol == 0 && rows[0].down[0].toCol == 0);
    CHECK(rows[1].up.size() == 1 && rows[1].down.size() == 1);
    CHECK(rows[2].up.size() == 1 && rows[2].down.empty());
    // 色は同じ枝で引き継ぐ
    CHECK(rows[0].color == rows[1].color && rows[1].color == rows[2].color);
}

static void Test_BranchMerge()
{
    //   M (a, b)      マージ。親 a（main 側）、親 b（feature 側）
    //   |\
    //   A B           A の親は R、B の親は R
    //   |/
    //   R
    const std::vector<GitCommit> cs = {C("m", {"a", "b"}), C("a", {"r"}), C("b", {"r"}), C("r", {})};
    const auto rows = LayoutGraph(cs);
    CHECK(rows.size() == 4);
    if (rows.size() != 4) return;
    // M: 列 0。下へ 2 本（列 0 = a、列 1 = b）
    CHECK(rows[0].column == 0 && rows[0].isMerge);
    CHECK(rows[0].down.size() == 2);
    CHECK(rows[0].down[0].toCol == 0 && rows[0].down[1].toCol == 1 && rows[0].down[1].fromCol == 0);
    CHECK(rows[0].down[0].color != rows[0].down[1].color);
    CHECK(rows[0].columnCount == 2);
    // A: 列 0。列 1（b を待つ線）が素通し
    CHECK(rows[1].column == 0 && rows[1].up.size() == 1);
    CHECK(rows[1].through.size() == 1 && rows[1].through[0].col == 1);
    CHECK(rows[1].down.size() == 1 && rows[1].down[0].toCol == 0);
    // B: 列 1。親 r はすでに列 0 が待っているので、列 1 → 列 0 へ合流する斜め
    CHECK(rows[2].column == 1);
    CHECK(rows[2].through.size() == 1 && rows[2].through[0].col == 0);
    CHECK(rows[2].down.size() == 1 && rows[2].down[0].fromCol == 1 && rows[2].down[0].toCol == 0);
    // R: 列 0
    CHECK(rows[3].column == 0 && rows[3].up.size() == 1 && rows[3].down.empty());
}

static void Test_TwoHeadsConverge()
{
    // 2 本の枝先（x, y）が同じ親 r へ。x は列 0、y は新しい列 1。
    //  X Y
    //  |/
    //  R
    const std::vector<GitCommit> cs = {C("x", {"r"}), C("y", {"r"}), C("r", {})};
    const auto rows = LayoutGraph(cs);
    CHECK(rows[0].column == 0 && rows[1].column == 1);
    CHECK(rows[1].through.size() == 1 && rows[1].through[0].col == 0);
    CHECK(rows[1].down[0].fromCol == 1 && rows[1].down[0].toCol == 0);
    CHECK(rows[2].column == 0 && rows[2].up.size() == 1);
}

static void Test_LaneReuseAndWidth()
{
    // 3 つの枝先 a b c が同じ根 r へ。b が列 1 で r のレーン（列 0）へ合流して列 1 が空くので、c も列 1 を再利用する。
    const std::vector<GitCommit> cs = {C("a", {"r"}), C("b", {"r"}), C("c", {"r"}), C("r", {})};
    const auto rows = LayoutGraph(cs);
    CHECK(rows[1].column == 1 && rows[2].column == 1 && rows[2].columnCount == 2);
    CHECK(rows[3].column == 0 && rows[3].up.size() == 1);

    // 空いたレーンは次の枝先が再利用する: a は親 r、b は親 r（列 1 で合流して列 1 は空く）。次の枝先 d は列 1 を使う
    GraphBuilder gb;
    std::vector<GraphRow> out;
    gb.Append({C("a", {"r"}), C("b", {"r"}), C("d", {"q"})}, out);
    CHECK(out[2].column == 1);
    CHECK(gb.ActiveLanes() == 2);   // r（列 0）と q（列 1）
}

static void Test_AppendContinues()
{
    // 「さらに読む」: 続きを同じ GraphBuilder へ Append すると、線が途切れずにつながる
    const std::vector<GitCommit> all = {C("m", {"a", "b"}), C("a", {"r"}), C("b", {"r"}), C("r", {})};
    const auto whole = LayoutGraph(all);

    GraphBuilder gb;
    std::vector<GraphRow> rows;
    gb.Append({all[0], all[1]}, rows);
    CHECK(gb.ActiveLanes() == 2);   // r と b を待っている
    gb.Append({all[2], all[3]}, rows);
    CHECK(rows.size() == whole.size());
    for (size_t i = 0; i < rows.size() && i < whole.size(); ++i)
    {
        CHECK(rows[i].column == whole[i].column && rows[i].color == whole[i].color);
        CHECK(rows[i].up.size() == whole[i].up.size() && rows[i].down.size() == whole[i].down.size() && rows[i].through.size() == whole[i].through.size());
    }
    gb.Reset();
    CHECK(gb.ActiveLanes() == 0);
}

static void Test_RootWithoutParentAndLongLine()
{
    // 親が一覧の外（-n で切れた）でも、線は下へ伸びたまま
    const std::vector<GitCommit> cs = {C("c", {"b"}), C("b", {"outside"})};
    GraphBuilder gb;
    std::vector<GraphRow> rows;
    gb.Append(cs, rows);
    CHECK(rows[1].down.size() == 1);
    CHECK(gb.ActiveLanes() == 1);
}

int main()
{
    Test_Parse();
    Test_Linear();
    Test_BranchMerge();
    Test_TwoHeadsConverge();
    Test_LaneReuseAndWidth();
    Test_AppendContinues();
    Test_RootWithoutParentAndLongLine();

    std::printf("GitHistoryGraph: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
