// 起動画面の色表 kGaugeColors（src/core/SplashGaugeTokens.h）と、GG の生成物 src/editor/ThemeGraphite.gen.h の一致テスト（W2 BD-B1 / BA-3b）。GPU 不要。
//   ・対応表（トークンのパス -> gen.h のフィールド）は下の kMap の 1 表。RGB は手で書かず、両方のヘッダの値を読んで突き合わせる（許容 0.5/255）。
//   ・SplashGaugeTokens.h の GaugeRgba 行のコメントに書いたトークンのパスを正規表現で拾い、表に無いものがあれば赤にする。
//   ・表の側にだけある項目（ヘッダがもう使わないトークン）も赤にする。
// 今ある splash_gauge_renderer_test.cpp の tokens.json との突き合わせは残す（生成器の誤りを捕まえる二重の網）。
// ThemeGraphite.gen.h は ImGui の型（ThemeVariants.h）を引く。include するのはこのテストの TU だけで、スプラッシュの本体は ImGui に依存しない。
#include "core/SplashGaugeTokens.h"
#include "editor/ThemeGraphite.gen.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#ifndef GG_TEST_ROOT
#error GG_TEST_ROOT must be defined
#endif

namespace
{
int g_fail = 0;
#define CHECKF(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

namespace sp = dx12e::splash;
namespace gg = dx12e::theme::gg;

struct Entry
{
    const char* path;                    // tokens.json のパス（SplashGaugeTokens.h のコメントと同じ綴り）
    const sp::GaugeRgba* splash;         // SplashGaugeTokens.h 側
    const ImVec4* generated;             // ThemeGraphite.gen.h 側
};

// 対応表（トークンのパス -> 両方のヘッダのフィールド）。値は書かない。
const Entry kMap[] = {
    { "color.surface.groove",       &sp::kGaugeColors.groove,       &gg::kGraphitePalette.separator },
    { "color.surface.bg0",          &sp::kGaugeColors.bg0,          &gg::kGraphitePalette.bg0 },
    { "color.surface.bg2",          &sp::kGaugeColors.bg2,          &gg::kGraphitePalette.bg2 },
    { "color.surface.border",       &sp::kGaugeColors.border,       &gg::kGraphitePalette.border },
    { "color.surface.borderStrong", &sp::kGaugeColors.borderStrong, &gg::kGraphitePalette.borderStrong },
    { "color.surface.inLineHover",  &sp::kGaugeColors.inLineHover,  &gg::kChrome.inLineHover },
    { "color.text.t1",              &sp::kGaugeColors.t1,           &gg::kGraphitePalette.text },
    { "color.text.t2",              &sp::kGaugeColors.t2,           &gg::kGraphitePalette.textMid },
    { "color.text.t3",              &sp::kGaugeColors.t3,           &gg::kGraphitePalette.textDim },
    { "color.text.t4",              &sp::kGaugeColors.t4,           &gg::kGraphitePalette.textFaint },
    { "color.accent.accent",        &sp::kGaugeColors.accent,       &gg::kGraphitePalette.accent },
    { "color.viewport.gridMinor",   &sp::kGaugeColors.gridMinor,    &gg::kViewport.gridMinor },
};

constexpr double kTol = 0.5;   // 8bit 単位

bool Near(double a255, double b255) { return std::fabs(a255 - b255) <= kTol; }

std::string ReadAll(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
} // namespace

int main()
{
    // (1) 値の一致
    for (const Entry& e : kMap)
    {
        const ImVec4& g = *e.generated;
        const sp::GaugeRgba& s = *e.splash;
        CHECKF(Near(s.r, g.x * 255.0) && Near(s.g, g.y * 255.0) && Near(s.b, g.z * 255.0) && Near(s.a, g.w * 255.0),
               "%s: splash=(%u,%u,%u,%u) gen=(%.2f,%.2f,%.2f,%.2f)/255", e.path, s.r, s.g, s.b, s.a,
               g.x * 255.0, g.y * 255.0, g.z * 255.0, g.w * 255.0);
    }

    // (2) SplashGaugeTokens.h の GaugeRgba 行のコメントにあるトークンのパスが、全部表にあり、表の項目も全部使われている
    const std::string src = ReadAll(GG_TEST_ROOT "/src/core/SplashGaugeTokens.h");
    CHECKF(!src.empty(), "SplashGaugeTokens.h を読めない");
    std::set<std::string> used;
    {
        const std::regex line(R"(GaugeRgba\s+\w+[^\n]*//\s*(color\.[A-Za-z0-9]+\.[A-Za-z0-9]+))");
        for (auto it = std::sregex_iterator(src.begin(), src.end(), line); it != std::sregex_iterator(); ++it)
            used.insert((*it)[1].str());
    }
    CHECKF(!used.empty(), "SplashGaugeTokens.h からトークンのパスを 1 つも拾えない（コメントの書式が変わった？）");
    std::set<std::string> mapped;
    for (const Entry& e : kMap) mapped.insert(e.path);
    for (const std::string& p : used)
        CHECKF(mapped.count(p) == 1, "SplashGaugeTokens.h が使うトークン %s が対応表に無い（表へ足して gen.h と突き合わせる）", p.c_str());
    for (const std::string& p : mapped)
        CHECKF(used.count(p) == 1, "対応表の %s を SplashGaugeTokens.h が使っていない（表から消す）", p.c_str());

    // (3) gen.h の kGgFieldMap（トークン -> フィールドの機械の表）と、この表のフィールドが同じものを指している
    for (const Entry& e : kMap)
    {
        bool found = false;
        for (const gg::GgFieldRef& r : gg::kGgFieldMap)
            if (std::string(r.path) == e.path) { found = true; CHECKF(r.ptr == e.generated, "%s: 対応表のフィールドが gen.h の kGgFieldMap と違う", e.path); }
        CHECKF(found, "%s が gen.h の kGgFieldMap に無い", e.path);
    }

    if (g_fail == 0) std::printf("OK splash_gauge_tokens (%zu tokens)\n", sizeof(kMap) / sizeof(kMap[0]));
    return g_fail == 0 ? 0 : 1;
}
