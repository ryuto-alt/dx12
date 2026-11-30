// 生の ImGui 部品の呼び出しを数える grep の検査（W2-A9 / GG-5 の (b)）。GPU 不要。
//   1. src/editor/panels/inspector/ の中で、素の ImGui::DragFloat3 / ImGui::CollapsingHeader / ImGui::BeginTable の呼び出しが 0 件
//      （数値は ui::DragFloat3＋deco::AxisTag、見出しは ui::SectionHeader / ui::CollapsingHeader、表は pg:: / ui::PushTableStyle で出す）。
//   2. ImGui::BeginPopupModal の直接の呼び出しが、許可を除いて src/editor と src/core で 0 件
//      （モーダルは ui::BeginModal / ui::ConfirmModal へ。許可 = その本体の UiWidgetsGg.cpp、
//        BS の所有で W3 へ回す ApplicationProject.cpp）。コメントと文字列の中は数えない。
// 使い方:  InspectorRawWidgetsTests   （ctest）
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef UI_LINT_ROOT
#error UI_LINT_ROOT must be defined
#endif

namespace
{
namespace fs = std::filesystem;

int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECKF(cond, ...) do { if (!(cond)) { std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// コメントと文字列・文字リテラルの中身を空白にする（行番号と長さは保つ）。
std::string Blank(const std::string& s)
{
    std::string o = s;
    const size_t n = s.size();
    size_t i = 0;
    auto blank = [&](size_t a, size_t b) { for (size_t k = a; k < b && k < n; ++k) if (o[k] != '\n') o[k] = ' '; };
    while (i < n)
    {
        const char c = s[i];
        if (c == '/' && i + 1 < n && s[i + 1] == '/')
        {
            size_t e = i;
            while (e < n && s[e] != '\n') ++e;
            blank(i, e);
            i = e;
        }
        else if (c == '/' && i + 1 < n && s[i + 1] == '*')
        {
            size_t e = s.find("*/", i + 2);
            e = (e == std::string::npos) ? n : e + 2;
            blank(i, e);
            i = e;
        }
        else if (c == '"' || c == '\'')
        {
            size_t e = i + 1;
            while (e < n && s[e] != c && s[e] != '\n') { if (s[e] == '\\') ++e; ++e; }
            blank(i + 1, e);
            i = (e < n) ? e + 1 : n;
        }
        else ++i;
    }
    return o;
}

int CountCalls(const std::string& blanked, const std::string& name)
{
    int n = 0;
    for (size_t p = blanked.find(name); p != std::string::npos; p = blanked.find(name, p + 1))
    {
        if (p > 0 && (std::isalnum(static_cast<unsigned char>(blanked[p - 1])) || blanked[p - 1] == '_')) continue;
        size_t e = p + name.size();
        while (e < blanked.size() && (blanked[e] == ' ' || blanked[e] == '\t')) ++e;
        if (e < blanked.size() && blanked[e] == '(') ++n;
    }
    return n;
}

bool IsSource(const fs::path& p)
{
    const std::string e = p.extension().string();
    return e == ".h" || e == ".hpp" || e == ".cpp" || e == ".inc" || e == ".inl";
}

std::string Rel(const fs::path& p, const fs::path& root)
{
    const auto u = fs::relative(p, root).generic_u8string();
    return std::string(u.begin(), u.end());
}

void SelfTest()
{
    const std::string src = "// ImGui::BeginPopupModal(\n/* ImGui::DragFloat3( */\nconst char* s = \"ImGui::BeginTable(\";\n"
                            "ImGui::BeginPopupModal(a, nullptr, 0);\nMyImGui::DragFloat3 (x);\nImGui::DragFloat3 (x);\nui::DragFloat3(x);\n";
    const std::string b = Blank(src);
    CHECKF(CountCalls(b, "ImGui::BeginPopupModal") == 1, "self: BeginPopupModal got %d", CountCalls(b, "ImGui::BeginPopupModal"));
    CHECKF(CountCalls(b, "ImGui::DragFloat3") == 1, "self: DragFloat3 got %d", CountCalls(b, "ImGui::DragFloat3"));
    CHECKF(CountCalls(b, "ImGui::BeginTable") == 0, "self: string not counted got %d", CountCalls(b, "ImGui::BeginTable"));
}
} // namespace

int main()
{
    const fs::path root = fs::path(std::u8string(reinterpret_cast<const char8_t*>(UI_LINT_ROOT)));
    SelfTest();

    // 1. panels/inspector/* の生の部品
    {
        const fs::path dir = root / "src" / "editor" / "panels" / "inspector";
        CHECKF(fs::exists(dir), "inspector dir missing");
        int files = 0, total = 0;
        for (const auto& e : fs::recursive_directory_iterator(dir))
        {
            if (!e.is_regular_file() || !IsSource(e.path())) continue;
            ++files;
            const std::string b = Blank(ReadAll(e.path()));
            for (const char* name : { "ImGui::DragFloat3", "ImGui::CollapsingHeader", "ImGui::BeginTable" })
            {
                const int n = CountCalls(b, name);
                total += n;
                CHECKF(n == 0, "%s: 生の %s が %d 件（ui:: / pg:: の部品を使うこと）", Rel(e.path(), root).c_str(), name, n);
            }
        }
        CHECK(files >= 10);
        std::printf("inspector_raw_widgets: %d files, raw calls %d\n", files, total);
    }

    // 2. BeginPopupModal の直接の呼び出し
    {
        const std::set<std::string> allowed = {
            "src/editor/UiWidgetsGg.cpp",          // ui::BeginModal / ConfirmModal の本体
            "src/core/ApplicationProject.cpp",     // BS の所有（W3 で ui::BeginModal へ）
        };
        int direct = 0;
        for (const char* sub : { "src/editor", "src/core" })
        {
            const fs::path base = root / sub;
            if (!fs::exists(base)) continue;
            for (const auto& e : fs::recursive_directory_iterator(base))
            {
                if (!e.is_regular_file() || !IsSource(e.path())) continue;
                const std::string rel = Rel(e.path(), root);
                if (allowed.count(rel)) continue;
                const int n = CountCalls(Blank(ReadAll(e.path())), "ImGui::BeginPopupModal");
                direct += n;
                CHECKF(n == 0, "%s: ImGui::BeginPopupModal の直接の呼び出しが %d 件（ui::BeginModal / ui::ConfirmModal を使うこと）", rel.c_str(), n);
            }
        }
        std::printf("inspector_raw_widgets: BeginPopupModal direct calls %d (allowed files: %zu)\n", direct, allowed.size());
    }

    if (g_fail)
    {
        std::printf("InspectorRawWidgetsTests: %d 件の失敗\n", g_fail);
        return 1;
    }
    std::printf("InspectorRawWidgetsTests: OK\n");
    return 0;
}
