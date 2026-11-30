// ツール窓のタブ番号（GG の tabIds）のテスト。
//   ・editor/GgTabIds.gen.h … tokens.tabIds の番号表（tools/theme/gen_gg_tokens.py が生成。手で直さない）
//   ・editor/ToolWindows.h  … Desc::tabNo（窓の種類に固定の番号。数値を直書きせず TabNoOf で引く）
//
// W2-A4（Undo 履歴 = 43）の 1 ケースで始める。A9b が全窓の番号（Alt+数字・タブ帯の描画）と一緒にこのテストを広げる。
// 実行: ctest --output-on-failure -R ToolWindowsTabNo

#include "editor/GgTabIds.gen.h"
#include "editor/ToolWindows.h"

#include <cstdio>
#include <map>
#include <string>

using namespace dx12e;
namespace gg = dx12e::theme::gg;

namespace
{
int g_checks = 0, g_failures = 0;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond);        \
            std::printf(__VA_ARGS__);                                          \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

// 生成ヘッダの番号表そのものの検査（欠番を再利用しない・番号は 1〜99・同じ id は同じ番号）
void TestGeneratedTable()
{
    std::map<int, std::string> byNo;
    std::map<std::string, int> byId;
    for (const gg::GgTabId& t : gg::kTabIds)
    {
        CHECK(t.no >= 1 && t.no <= 99, "%s: 番号が 1〜99 でない: %d", t.id, static_cast<int>(t.no));
        CHECK(t.id && t.id[0] && t.title && t.title[0], "id / 表題が空");
        const auto it = byId.find(t.id);
        if (it != byId.end()) CHECK(it->second == t.no, "%s: 同じ id が別の番号（%d と %d）", t.id, it->second, static_cast<int>(t.no));
        byId[t.id] = t.no;
        const auto jt = byNo.find(t.no);
        if (jt != byNo.end()) CHECK(jt->second == t.id, "番号 %d が 2 つの id で使われている: %s / %s", static_cast<int>(t.no), jt->second.c_str(), t.id);
        byNo[t.no] = t.id;
    }
    CHECK(gg::TabNoOf("hierarchy") == 1 && gg::TabNoOf("outputLog") == 12 && gg::TabNoOf("diagnostics") == 42, "core 01〜12 と補助窓 13〜42 は動かない");
    CHECK(gg::TabNoOf("noSuchPanel") == 0, "表に無い id は 0");
}

// W2-A4: Undo 履歴の番号は tabIds の undoHistory（43）と一致する。
void TestUndoHistoryTabNo()
{
    const tools::Desc* d = tools::Find("undoHistory");
    CHECK(d != nullptr, "ツール窓の表に undoHistory が無い");
    if (!d) return;
    CHECK(gg::TabNoOf("undoHistory") == 43, "tabIds の undoHistory は 43");
    CHECK(d->tabNo == 43, "Undo 履歴の tabNo = %d（43 のはず）", static_cast<int>(d->tabNo));
    CHECK(d->tabNo == gg::TabNoOf(d->id), "tabNo は GG の表から引いた値");
    CHECK(d->slot == tools::DockSlot::RightTab && d->flag == &EditorContext::showUndoHistory, "右カラムのタブ / 開閉は showUndoHistory");
    CHECK(d->imguiName && std::string(d->imguiName).find("###UndoHistory") != std::string::npos, "窓名は ### で固定の ID を持つ");
    // 表題は GG の表題と同じ
    for (const gg::GgTabId& t : gg::kTabIds)
        if (std::string(t.id) == "undoHistory") CHECK(std::string(d->title) == t.title, "窓の表題 %s と GG の表題 %s が違う", d->title, t.title);
}

// 番号を持つ窓（tabNo != 0）はすべて GG の表と一致し、番号が重ならない。
void TestAllTabNosMatchGg()
{
    std::map<int, std::string> used;
    for (const tools::Desc& d : tools::kAll)
    {
        if (d.tabNo == 0) continue;
        CHECK(d.tabNo == gg::TabNoOf(d.id), "%s: tabNo %d が GG の表（%d）と違う", d.id, static_cast<int>(d.tabNo), static_cast<int>(gg::TabNoOf(d.id)));
        const auto it = used.find(d.tabNo);
        CHECK(it == used.end(), "tabNo %d が重複: %s / %s", static_cast<int>(d.tabNo), it == used.end() ? "" : it->second.c_str(), d.id);
        used[d.tabNo] = d.id;
    }
}
} // namespace

int main()
{
    std::printf("== ToolWindowsTabNoTests ==\n");
    TestGeneratedTable();
    TestUndoHistoryTabNo();
    TestAllTabNosMatchGg();
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
