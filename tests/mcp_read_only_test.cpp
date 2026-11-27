// DF-W1-R2B-02: 読み取り専用の MCP method が「未保存の編集」扱いにならないことの検査。
//
//   vfx_stats / get_quality_preset のような getter が表に無いと、呼ぶだけで MarkEdited と 2 秒の自動保存が走り、
//   開いただけのシーンが書き換わる（Grid が足され、太陽の色が丸め直される）。
//   ・既知の getter が表にあること
//   ・書き込み系が表に紛れていないこと
//   ・src/core/mcp 配下で登録された get_* / *_stats / *_status / list_* / describe_* が全部表にあること（新しい getter の漏れ止め）
//
// エンジン非リンク。実行: ctest --output-on-failure -R McpReadOnly

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

#include "core/mcp/McpReadOnly.h"

using namespace dx12e;
namespace fs = std::filesystem;

namespace
{
int g_failures = 0;
int g_checks   = 0;

void Check(bool cond, const std::string& label)
{
    ++g_checks;
    if (cond) return;
    ++g_failures;
    std::printf("  NG  %s\n", label.c_str());
}

bool LooksLikeGetter(const std::string& n)
{
    auto ends = [&](const char* suf) {
        const std::string s(suf);
        return n.size() >= s.size() && n.compare(n.size() - s.size(), s.size(), s) == 0;
    };
    return n.rfind("get_", 0) == 0 || n.rfind("list_", 0) == 0 || n.rfind("describe_", 0) == 0
        || ends("_stats") || ends("_status");
}
}

int main()
{
    for (const char* m : {"ping", "vfx_stats", "get_quality_preset", "foliage_stats", "get_wind", "navmesh_info", "git_status"})
        Check(IsMcpReadOnlyMethod(m), std::string("読み取り専用のはず: ") + m);
    for (const char* m : {"set_quality_preset", "set_transform", "create_entity", "delete_entity", "undo", "redo", "vfx_place", "sequence_autoplay"})
        Check(!IsMcpReadOnlyMethod(m), std::string("書き込み系のはず: ") + m);

#ifdef DX12E_MCP_SRC_DIR
    const std::regex def(R"re(McpDefine\(\s*"([A-Za-z0-9_|]+)")re");
    int scanned = 0;
    for (const auto& de : fs::directory_iterator(DX12E_MCP_SRC_DIR))
    {
        if (de.path().extension() != ".cpp") continue;
        std::ifstream f(de.path(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        for (std::sregex_iterator it(text.begin(), text.end(), def), end; it != end; ++it)
        {
            const std::string name = (*it)[1].str();
            if (name.find('|') != std::string::npos) continue;   // get/set 兼用ハンドラは書き込みうる
            ++scanned;
            if (LooksLikeGetter(name))
                Check(IsMcpReadOnlyMethod(name), "getter が読み取り専用の表に無い: " + name);
        }
    }
    Check(scanned > 100, "登録された method を走査できていない");
#endif
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
