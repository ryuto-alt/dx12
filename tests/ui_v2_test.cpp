// UI v2（A+ の自前レンダラー。R0 = 土台）の単体テスト。窓も GPU も無し。
//   tokens   : GraphiteTokensV2.h の値が assets/editor/theme/aplus/tokens.json（正本の写し）と一致する（色・半径・動き・密度・影 2 層）
//   sdf      : 距離関数（角丸矩形・縁・線分・円弧）の値と性質（対称・連続・単調）、影の減衰（縁で 0.5・単調・内側の影との補数）
//   batch    : ImDrawList に差し込んだバッチの順序（ImGui の描画と図形が描いた順に重なる / 連続する図形は 1 バッチ / クリップが変われば分ける / OFF では何も積まない）
//   motion   : 補間（時間・イージング・retarget・即時・動きを減らす設定・掃除・指数追従）
//   icons    : アトラスの配置（73 個 × 4 サイズ、重ならない、空でない）
//   paint    : 縁 1px の画素合わせ
// 実行: ctest --output-on-failure -R UiV2

#define _CRT_SECURE_NO_WARNINGS
#include "gui/uiv2/GraphiteTokensV2.h"
#include "gui/uiv2/UiShapeMath.h"
#include "gui/uiv2/UiShapes.h"
#include "gui/uiv2/UiV2Guard.h"
#include "gui/uiv2/UiV2Icons.h"
#include "gui/uiv2/UiV2Motion.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#pragma warning(pop)

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef UIV2_TOKENS_JSON
#error UIV2_TOKENS_JSON must be defined
#endif

using namespace dx12e::ui::v2;
namespace sdf = dx12e::ui::v2::sdf;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECKF(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)
bool Near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

// ---------------- tokens ----------------
const nlohmann::json* Find(const nlohmann::json& root, const std::string& path)
{
    const nlohmann::json* cur = &root;
    std::stringstream ss(path);
    std::string part;
    while (std::getline(ss, part, '.'))
    {
        if (!cur->is_object() || !cur->contains(part)) return nullptr;
        cur = &(*cur)[part];
    }
    return cur;
}

bool ParseHex(const std::string& s, tok::Rgba& out)
{
    if (s.size() < 7 || s[0] != '#') return false;
    const std::string h = s.substr(1);
    if (h.size() != 6 && h.size() != 8) return false;
    char* end = nullptr;
    const unsigned long v = std::strtoul(h.c_str(), &end, 16);
    if (end == h.c_str() || *end) return false;
    out = (h.size() == 6) ? ((static_cast<uint32_t>(v) << 8) | 0xFFu) : static_cast<uint32_t>(v);
    return true;
}

void TestTokens()
{
    std::ifstream f(UIV2_TOKENS_JSON);
    CHECK(f.good());
    const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    CHECK(j.is_object());
    if (!j.is_object()) return;

    for (const auto& c : tok::kColorTable)
    {
        const nlohmann::json* v = Find(j, c.path);
        CHECKF(v && v->is_string(), "tokens.json に %s が無い", c.path);
        if (!v || !v->is_string()) continue;
        tok::Rgba want = 0;
        CHECKF(ParseHex(v->get<std::string>(), want), "%s の値が色でない: %s", c.path, v->get<std::string>().c_str());
        CHECKF(want == c.value, "%s: json=%08X C++=%08X", c.path, want, c.value);
    }
    for (const auto& n : tok::kNumberTable)
    {
        const nlohmann::json* v = Find(j, n.path);
        CHECKF(v != nullptr, "tokens.json に %s が無い", n.path);
        if (!v) continue;
        double want = 0;
        if (v->is_number()) want = v->get<double>();
        else if (v->is_string()) want = std::atof(v->get<std::string>().c_str());
        else CHECKF(false, "%s が数値でない", n.path);
        CHECKF(Near(want, n.value, 1e-4), "%s: json=%g C++=%g", n.path, want, n.value);
    }
    // 影の 2 層: "0 0 0 1px #46443F, 0 8px 24px #000000a0, 0 2px 4px #00000080"
    for (const auto& e : tok::kElevationTable)
    {
        const nlohmann::json* v = Find(j, e.path);
        CHECKF(v && v->is_string(), "tokens.json に %s が無い", e.path);
        if (!v || !v->is_string()) continue;
        std::vector<std::string> layers;
        std::stringstream ss(v->get<std::string>());
        std::string part;
        while (std::getline(ss, part, ',')) layers.push_back(part);
        CHECKF(layers.size() == 3, "%s は 3 要素（縁 + 影 2 層）", e.path);
        if (layers.size() != 3) continue;
        auto parseLayer = [](const std::string& s, std::vector<float>& nums, tok::Rgba& col)
        {
            std::stringstream ls(s);
            std::string t;
            while (ls >> t)
            {
                if (t[0] == '#') ParseHex(t, col);
                else nums.push_back(static_cast<float>(std::atof(t.c_str())));
            }
        };
        std::vector<float> n0, n1, n2;
        tok::Rgba c0 = 0, c1 = 0, c2 = 0;
        parseLayer(layers[0], n0, c0); parseLayer(layers[1], n1, c1); parseLayer(layers[2], n2, c2);
        CHECKF(c0 == e.value->edge, "%s 縁: json=%08X C++=%08X", e.path, c0, e.value->edge);
        CHECKF(n1.size() == 3 && Near(n1[1], e.value->wide.dy, 1e-4) && Near(n1[2], e.value->wide.blur, 1e-4) && c1 == e.value->wide.color, "%s の広い影", e.path);
        CHECKF(n2.size() == 3 && Near(n2[1], e.value->narrow.dy, 1e-4) && Near(n2[2], e.value->narrow.blur, 1e-4) && c2 == e.value->narrow.color, "%s の狭い影", e.path);
    }
    // イージング（正本の cubic-bezier 文字列）
    {
        const nlohmann::json* v = Find(j, "motion.ease");
        CHECK(v && v->is_string());
        if (v && v->is_string())
        {
            float a, b, c, d;
            CHECK(std::sscanf(v->get<std::string>().c_str(), "cubic-bezier(%f,%f,%f,%f)", &a, &b, &c, &d) == 4);
            CHECK(Near(a, tok::kEase.x1, 1e-5) && Near(b, tok::kEase.y1, 1e-5) && Near(c, tok::kEase.x2, 1e-5) && Near(d, tok::kEase.y2, 1e-5));
        }
        const nlohmann::json* w = Find(j, "motion.ease_in");
        CHECK(w && w->is_string());
        if (w && w->is_string())
        {
            float a, b, c, d;
            CHECK(std::sscanf(w->get<std::string>().c_str(), "cubic-bezier(%f,%f,%f,%f)", &a, &b, &c, &d) == 4);
            CHECK(Near(a, tok::kEaseIn.x1, 1e-5) && Near(b, tok::kEaseIn.y1, 1e-5) && Near(c, tok::kEaseIn.x2, 1e-5) && Near(d, tok::kEaseIn.y2, 1e-5));
        }
    }
    CHECK(tok::ToImU32(0x112233FF) == IM_COL32(0x11, 0x22, 0x33, 0xFF));
    CHECK(tok::ToImU32(0xAABBCC80) == IM_COL32(0xAA, 0xBB, 0xCC, 0x80));
}

// ---------------- sdf ----------------
void TestSdf()
{
    using sdf::V2;
    const V2 c{0, 0}, h{50, 20};
    const sdf::Radii r8{8, 8, 8, 8};
    CHECK(Near(sdf::RoundRect({0, 0}, c, h, r8), -20.0, 1e-4));                 // 中心は短辺の半分
    CHECK(Near(sdf::RoundRect({50, 0}, c, h, r8), 0.0, 1e-4));                  // 辺の中央は 0
    CHECK(Near(sdf::RoundRect({60, 0}, c, h, r8), 10.0, 1e-4));
    CHECK(Near(sdf::RoundRect({50, 20}, c, h, r8), std::sqrt(128.0) - 8.0, 1e-4));   // 角の外（半径 8 の弧の外）
    CHECK(Near(sdf::RoundRect({50, 20}, c, h, {0, 0, 0, 0}), 0.0, 1e-4));       // 半径 0 は角が立つ
    CHECK(sdf::RoundRect({49.5f, 19.5f}, c, h, {0, 0, 0, 0}) < 0.0f);
    // 半径を半幅・半高より大きくしても壊れない（短辺の半分に丸める。円）
    CHECK(Near(sdf::RoundRect({0, 0}, c, {20, 20}, {100, 100, 100, 100}), -20.0, 1e-4));
    // 角ごとの半径: 左上だけ 0、右下だけ 10
    {
        const sdf::Radii r{0, 0, 10, 0};
        const float tlIn = sdf::RoundRect({-49.5f, -19.5f}, c, h, r);   // 左上は角が立つので内側
        const float brIn = sdf::RoundRect({49.5f, 19.5f}, c, h, r);     // 右下は丸いので外側
        CHECK(tlIn < 0.0f && brIn > 0.0f);
    }
    // 対称性（上下左右の反転で同じ距離。全部同じ半径のとき）
    {
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> u(-80.0f, 80.0f);
        for (int i = 0; i < 2000; ++i)
        {
            const float x = u(rng), y = u(rng);
            const float d0 = sdf::RoundRect({x, y}, c, h, r8);
            CHECK(Near(d0, sdf::RoundRect({-x, y}, c, h, r8), 1e-4));
            CHECK(Near(d0, sdf::RoundRect({x, -y}, c, h, r8), 1e-4));
        }
    }
    // 連続性（Lipschitz 1）
    {
        std::mt19937 rng(2);
        std::uniform_real_distribution<float> u(-80.0f, 80.0f), du(-0.7f, 0.7f);
        const sdf::Radii mixed{2, 9, 14, 5};
        int bad = 0;
        for (int i = 0; i < 4000; ++i)
        {
            const float x = u(rng), y = u(rng), dx = du(rng), dy = du(rng);
            const float a = sdf::RoundRect({x, y}, c, h, mixed), b = sdf::RoundRect({x + dx, y + dy}, c, h, mixed);
            if (std::fabs(a - b) > std::sqrt(dx * dx + dy * dy) * 1.0005f + 1e-4f) ++bad;
        }
        CHECKF(bad == 0, "RoundRect の連続性が崩れた: %d 件", bad);
    }
    // 被覆率
    CHECK(Near(sdf::Coverage(-1.0f), 1.0, 1e-6) && Near(sdf::Coverage(0.0f), 0.5, 1e-6) && Near(sdf::Coverage(1.0f), 0.0, 1e-6));
    {
        float prev = 2.0f;
        for (int i = -30; i <= 30; ++i) { const float v = sdf::Coverage(static_cast<float>(i) * 0.1f); CHECK(v <= prev + 1e-6f && v >= 0.0f && v <= 1.0f); prev = v; }
    }
    // 縁: 太さ 2 の中央・内側・外側
    CHECK(Near(sdf::StrokeDistance(0.0f, 2.0f, 1), -1.0, 1e-6));       // 中央: 縁の線上は -t/2
    CHECK(Near(sdf::StrokeDistance(-1.0f, 2.0f, 0), -1.0, 1e-6));      // 内側: d = -t/2 が帯の中心
    CHECK(Near(sdf::StrokeDistance(1.0f, 2.0f, 2), -1.0, 1e-6));       // 外側
    CHECK(sdf::StrokeDistance(-5.0f, 2.0f, 0) > 0.0f && sdf::StrokeDistance(0.5f, 2.0f, 0) > 0.0f);   // 帯の外は正
    // 1px の内側の縁は、図形の最外周の 1 画素列だけ（画素中心 d = -0.5 で 1、-1.5 で 0）
    CHECK(Near(sdf::Coverage(sdf::StrokeDistance(-0.5f, 1.0f, 0)), 1.0, 1e-6));
    CHECK(Near(sdf::Coverage(sdf::StrokeDistance(-1.5f, 1.0f, 0)), 0.0, 1e-6));
    CHECK(Near(sdf::Coverage(sdf::StrokeDistance(0.5f, 1.0f, 0)), 0.0, 1e-6));
    // 影の減衰: 縁で 0.5、内側 blur で 1、外側 blur で 0、単調
    for (float blur : {2.0f, 4.0f, 24.0f})
    {
        CHECK(Near(sdf::ShadowFalloff(0.0f, blur), 0.5, 1e-5));
        CHECK(Near(sdf::ShadowFalloff(-blur, blur), 1.0, 1e-5));
        CHECK(Near(sdf::ShadowFalloff(blur, blur), 0.0, 1e-5));
        CHECK(Near(sdf::ShadowFalloff(-3.0f * blur, blur), 1.0, 1e-6) && Near(sdf::ShadowFalloff(3.0f * blur, blur), 0.0, 1e-6));
        float prev = 2.0f;
        for (int i = -100; i <= 100; ++i)
        {
            const float v = sdf::ShadowFalloff(static_cast<float>(i) * blur / 40.0f, blur);
            CHECK(v <= prev + 1e-6f);
            prev = v;
            // 内側の影は同じ曲線の補数
            CHECK(Near(sdf::InnerShadowFalloff(static_cast<float>(i) * blur / 40.0f, blur), 1.0 - v, 1e-5));
        }
    }
    CHECK(sdf::ShadowFalloff(-0.1f, 0.0f) == 1.0f && sdf::ShadowFalloff(0.1f, 0.0f) == 0.0f);   // ぼかし 0 は階段
    // 上辺ハイライト: 上端の 1 行だけ。内部は 0
    {
        const sdf::Radii sq{0, 0, 0, 0};
        const V2 cc{0, 0}, hh{20, 10};
        auto hl = [&](float x, float y) { return sdf::TopHighlight(sdf::RoundRect({x, y}, cc, hh, sq), sdf::RoundRect({x, y - 1.0f}, cc, hh, sq)); };
        CHECK(Near(hl(0.0f, -9.5f), 1.0, 1e-5));   // 最上段の画素中心
        CHECK(Near(hl(0.0f, -8.5f), 0.0, 1e-5));   // 2 段目は光らない
        CHECK(Near(hl(0.0f, 0.0f), 0.0, 1e-5));
        CHECK(Near(hl(0.0f, 9.5f), 0.0, 1e-5));    // 下端も光らない
    }
    // 線分
    {
        const V2 a{0, 0}, b{10, 0};
        CHECK(Near(sdf::Segment({5, 0}, a, b, 1.0f, true), -1.0, 1e-5));
        CHECK(Near(sdf::Segment({5, 3}, a, b, 1.0f, true), 2.0, 1e-5));
        CHECK(Near(sdf::Segment({12, 0}, a, b, 1.0f, true), 1.0, 1e-5));    // 丸い端: 端点から 2 - 太さの半分
        CHECK(Near(sdf::Segment({12, 0}, a, b, 1.0f, false), 2.0, 1e-5));   // 平らな端: 端の線から 2
        CHECK(Near(sdf::Segment({10.5f, 0}, a, b, 1.0f, false), 0.5, 1e-5));
        CHECK(Near(sdf::Segment({5, 0.5f}, a, b, 1.0f, false), -0.5, 1e-5));
        CHECK(Near(sdf::Segment({3, 3}, {2, 2}, {2, 2}, 0.5f, true), std::sqrt(2.0) - 0.5, 1e-5));   // 長さ 0 は円
        // 向きに依らない
        CHECK(Near(sdf::Segment({5, 2}, a, b, 1.0f, false), sdf::Segment({5, 2}, b, a, 1.0f, false), 1e-5));
        // 連続性（丸い端）
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> u(-20.0f, 30.0f), du(-0.5f, 0.5f);
        int bad = 0;
        for (int i = 0; i < 3000; ++i)
        {
            const float x = u(rng), y = u(rng), dx = du(rng), dy = du(rng);
            if (std::fabs(sdf::Segment({x, y}, {1, 2}, {18, 9}, 1.5f, true) - sdf::Segment({x + dx, y + dy}, {1, 2}, {18, 9}, 1.5f, true)) > std::sqrt(dx * dx + dy * dy) * 1.0005f + 1e-4f) ++bad;
        }
        CHECKF(bad == 0, "Segment の連続性: %d 件", bad);
    }
    // 円弧（時計回り。y 下向き）
    {
        const V2 o{0, 0};
        const float half = sdf::kPi * 0.5f;
        CHECK(Near(sdf::Arc({10, 0}, o, 10.0f, 0.0f, sdf::kTwoPi, 1.0f, true), -1.0, 1e-5));                       // 全周
        CHECK(Near(sdf::Arc({-10, 0}, o, 10.0f, 0.0f, sdf::kTwoPi, 1.0f, true), -1.0, 1e-5));
        const float s2 = std::sqrt(0.5f) * 10.0f;
        CHECK(Near(sdf::Arc({s2, s2}, o, 10.0f, 0.0f, half, 1.0f, true), -1.0, 1e-4));                            // 0..90° の真ん中
        CHECK(Near(sdf::Arc({-10, 0}, o, 10.0f, 0.0f, half, 1.0f, true), std::sqrt(200.0) - 1.0, 1e-4));          // 弧の外: 近い端点（0, 10）まで
        CHECK(sdf::Arc({s2, -s2}, o, 10.0f, 0.0f, half, 1.0f, true) > 5.0f);                                      // 反対側（上）は弧ではない
        // 平らな端: 終点（0,10）の先（角度が増える向き）に出ると、丸い端より遠い
        const float flat = sdf::Arc({-3, 10}, o, 10.0f, 0.0f, half, 1.0f, false);
        const float rnd = sdf::Arc({-3, 10}, o, 10.0f, 0.0f, half, 1.0f, true);
        CHECK(flat >= rnd - 1e-4f);
        CHECK(Near(sdf::Arc({0, 10}, o, 10.0f, 0.0f, half, 1.0f, false), -1.0, 1e-4));                            // 端の線の上は太さの内側
        // 連続性（丸い端）
        std::mt19937 rng(4);
        std::uniform_real_distribution<float> u(-16.0f, 16.0f), du(-0.4f, 0.4f);
        int bad = 0;
        for (int i = 0; i < 3000; ++i)
        {
            const float x = u(rng), y = u(rng), dx = du(rng), dy = du(rng);
            if (std::fabs(sdf::Arc({x, y}, o, 9.0f, 0.7f, 3.9f, 1.2f, true) - sdf::Arc({x + dx, y + dy}, o, 9.0f, 0.7f, 3.9f, 1.2f, true)) > std::sqrt(dx * dx + dy * dy) * 1.0005f + 1e-3f) ++bad;
        }
        CHECKF(bad == 0, "Arc の連続性: %d 件", bad);
    }
}

// ---------------- batch ----------------
void AckTextures()
{
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)
    {
        if (tex->Status == ImTextureStatus_WantCreate) { tex->SetTexID(static_cast<ImTextureID>(1)); tex->SetStatus(ImTextureStatus_OK); }
        else if (tex->Status == ImTextureStatus_WantUpdates) tex->SetStatus(ImTextureStatus_OK);
        else if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0) { tex->SetTexID(ImTextureID_Invalid); tex->SetStatus(ImTextureStatus_Destroyed); }
    }
}

// 描画フックの呼ばれた順を文字で記録する（"b0" = バッチ 0、"i" = ImGui の通常の描画）。
std::vector<std::string> g_events;
void Hook(uint32_t batchIndex, const ImVec4&) { g_events.push_back("b" + std::to_string(batchIndex)); }

// バックエンドと同じ手順で CmdBuffer を走査して、コールバックを呼ぶ。
void Replay(ImDrawList* dl)
{
    g_events.clear();
    for (int i = 0; i < dl->CmdBuffer.Size; ++i)
    {
        const ImDrawCmd& c = dl->CmdBuffer[i];
        if (c.UserCallback)
        {
            if (c.UserCallback == ImDrawCallback_ResetRenderState) g_events.push_back("r");
            else c.UserCallback(dl, &c);
        }
        else if (c.ElemCount > 0) g_events.push_back("i");
    }
}
// 先頭の ImGui の描画（窓の背景など）は除いて並べる。
std::string Joined()
{
    std::string s;
    size_t i = 0;
    while (i < g_events.size() && g_events[i] == "i") ++i;
    for (; i < g_events.size(); ++i) { if (!s.empty()) s += ","; s += g_events[i]; }
    return s;
}

void TestBatches()
{
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(400, 300);
    io.DeltaTime = 1.0f / 60.0f;

    ShapeStore& st = ShapeStore::Get();
    st.SetDrawHook(&Hook);

    auto frame = [&](auto&& body)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(400, 300));
        ImGui::Begin("t", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground);
        body(ImGui::GetWindowDrawList());
        ImGui::End();
        ImGui::Render();
        AckTextures();
    };
    const paint::Rect r{10, 10, 60, 30};
    const auto c4 = paint::Corners::All(4);
    const ImU32 col = IM_COL32(200, 100, 50, 255);

    // OFF: 何も積まず、ImDrawList にも触らない
    {
        st.SetEnabled(false);
        st.Begin();
        int cmds = -1;
        frame([&](ImDrawList* dl)
        {
            const int before = dl->CmdBuffer.Size;
            paint::FillRRect(dl, r, c4, col);
            paint::Line(dl, 0, 0, 10, 10, 2, paint::Cap::Round, col);
            cmds = dl->CmdBuffer.Size - before;
        });
        CHECK(st.Shapes().empty() && st.Batches().empty());
        CHECK(cmds == 0);
    }

    st.SetEnabled(true);

    // 図形 → 図形（同じバッチ）→ ImGui → 図形（新しいバッチ）→ ImGui → 図形（新しいバッチ）
    {
        st.Begin();
        std::string seq;
        uint32_t shapesAfterFirst = 0;
        frame([&](ImDrawList* dl)
        {
            paint::FillRRect(dl, r, c4, col);                                        // バッチ 0
            paint::StrokeRRect(dl, r, c4, 1.0f, paint::StrokeAlign::Inside, col);    // 同じバッチ
            shapesAfterFirst = static_cast<uint32_t>(st.Shapes().size());
            dl->AddRectFilled(ImVec2(20, 20), ImVec2(40, 40), col);                  // ImGui
            paint::FillRRect(dl, r, c4, col);                                        // バッチ 1
            dl->AddRectFilled(ImVec2(25, 25), ImVec2(45, 45), col);                  // ImGui
            paint::Shadow(dl, r, c4, 0, 2, 4, 0, col);                               // バッチ 2
            Replay(dl);
            seq = Joined();
        });
        CHECK(shapesAfterFirst == 2);
        CHECKF(seq == "b0,r,i,b1,r,i,b2,r", "順序: %s", seq.c_str());
        CHECK(st.Batches().size() == 3);
        if (st.Batches().size() == 3)
        {
            CHECK(st.Batches()[0].first == 0 && st.Batches()[0].count == 2);
            CHECK(st.Batches()[1].first == 2 && st.Batches()[1].count == 1);
            CHECK(st.Batches()[2].first == 3 && st.Batches()[2].count == 1);
        }
        CHECK(st.Shapes().size() == 4);
        CHECK(st.Shapes()[0].kind == static_cast<uint32_t>(ShapeKind::Fill) && st.Shapes()[1].kind == static_cast<uint32_t>(ShapeKind::Stroke) && st.Shapes()[3].kind == static_cast<uint32_t>(ShapeKind::Shadow));
    }

    // クリップ矩形が変われば別のバッチ（シザーが違うため）。戻せば（Pop 後）また別。
    {
        st.Begin();
        std::string seq;
        frame([&](ImDrawList* dl)
        {
            paint::FillRRect(dl, r, c4, col);
            dl->PushClipRect(ImVec2(0, 0), ImVec2(30, 30), true);
            paint::FillRRect(dl, r, c4, col);
            paint::FillRRect(dl, r, c4, col);   // 同じクリップ内は同じバッチ
            dl->PopClipRect();
            paint::FillRRect(dl, r, c4, col);
            Replay(dl);
            seq = Joined();
        });
        CHECKF(seq == "b0,r,b1,r,b2,r", "クリップ: %s", seq.c_str());
        CHECK(st.Batches().size() == 3 && st.Batches()[1].count == 2);
    }

    // 別の描画リストの図形が間に入ると、配列が連続でなくなるので同じバッチにしない（順序を守る）
    {
        st.Begin();
        frame([&](ImDrawList* dl)
        {
            ImDrawList* bg = ImGui::GetBackgroundDrawList();
            paint::FillRRect(dl, r, c4, col);   // dl のバッチ 0
            paint::FillRRect(bg, r, c4, col);   // bg のバッチ 1（配列の 2 番目）
            paint::FillRRect(dl, r, c4, col);   // dl の最後のバッチ 0 は連続でない → バッチ 2
        });
        CHECK(st.Batches().size() == 3);
    }

    // 上限: 超えた分は捨てて数える（落ちない）
    {
        st.Begin();
        const uint32_t before = st.Overflow();
        frame([&](ImDrawList* dl)
        {
            for (uint32_t i = 0; i < ShapeStore::kMaxShapes + 25; ++i) paint::FillRRect(dl, r, c4, col);
        });
        CHECK(st.Shapes().size() == ShapeStore::kMaxShapes);
        CHECK(st.Overflow() - before == 25);
    }

    // 透明・面積 0 は積まない
    {
        st.Begin();
        frame([&](ImDrawList* dl)
        {
            paint::FillRRect(dl, r, c4, IM_COL32(1, 2, 3, 0));
            paint::FillRRect(dl, paint::Rect{5, 5, 5, 20}, c4, col);
            paint::StrokeRRect(dl, r, c4, 0.0f, paint::StrokeAlign::Inside, col);
        });
        CHECK(st.Shapes().empty());
    }

    // 縁 1px は画素に合わせる（座標は四捨五入、太さ 1）。太い縁はそのまま
    {
        st.Begin();
        frame([&](ImDrawList* dl)
        {
            paint::StrokeRRect(dl, paint::Rect{10.3f, 10.6f, 50.4f, 30.2f}, c4, 0.8f, paint::StrokeAlign::Inside, col);
            paint::StrokeRRect(dl, paint::Rect{10.3f, 10.6f, 50.4f, 30.2f}, c4, 2.5f, paint::StrokeAlign::Center, col);
        });
        CHECK(st.Shapes().size() == 2);
        if (st.Shapes().size() == 2)
        {
            const Shape& a = st.Shapes()[0];
            CHECK(a.rect[0] == 10.0f && a.rect[1] == 11.0f && a.rect[2] == 50.0f && a.rect[3] == 30.0f && a.prm[0] == 1.0f);
            const Shape& b = st.Shapes()[1];
            CHECK(Near(b.rect[0], 10.3, 1e-5) && b.prm[0] == 2.5f && b.prm[1] == 1.0f);
            // 色は straight の 0..1
            CHECK(Near(a.color[0], 200.0 / 255.0, 1e-5) && Near(a.color[3], 1.0, 1e-6));
        }
        CHECK(paint::SnapPx(2.5f) == 3.0f && paint::SnapPx(2.49f) == 2.0f && paint::SnapPx(-0.4f) == 0.0f);
    }

    st.SetDrawHook(nullptr);
    st.SetEnabled(false);
    ImGui::DestroyContext(ctx);
}

// ---------------- motion ----------------
double RefBezier(const tok::Bezier& b, double x)
{
    double best = 1e9, y = 0.0;
    const int N = 200000;
    for (int i = 0; i <= N; ++i)
    {
        const double s = static_cast<double>(i) / N, u = 1.0 - s;
        const double bx = 3 * u * u * s * b.x1 + 3 * u * s * s * b.x2 + s * s * s;
        const double by = 3 * u * u * s * b.y1 + 3 * u * s * s * b.y2 + s * s * s;
        const double d = std::fabs(bx - x);
        if (d < best) { best = d; y = by; }
    }
    return y;
}

void TestMotion()
{
    using motion::Ease;
    // 曲線: 端点・単調・[0,1] の外へ出ない・独立の参照実装と一致
    for (Ease e : {Ease::Standard, Ease::Exit})
    {
        CHECK(motion::Apply(e, 0.0f) == 0.0f && motion::Apply(e, 1.0f) == 1.0f);
        CHECK(motion::Apply(e, -1.0f) == 0.0f && motion::Apply(e, 2.0f) == 1.0f);
        float prev = -1.0f;
        for (int i = 0; i <= 100; ++i)
        {
            const float v = motion::Apply(e, static_cast<float>(i) / 100.0f);
            CHECK(v >= prev - 1e-6f && v >= 0.0f && v <= 1.0f);
            prev = v;
        }
        const tok::Bezier& b = (e == Ease::Standard) ? tok::kEase : tok::kEaseIn;
        for (int i = 1; i < 20; ++i)
        {
            const double x = i / 20.0;
            CHECKF(Near(motion::Apply(e, static_cast<float>(x)), RefBezier(b, x), 1e-3), "ease x=%.2f", x);
        }
    }
    CHECK(motion::Apply(Ease::Standard, 0.4f) > 0.9f);   // 立ち上がりが速い（40% の時間で 90% 以上）
    CHECK(motion::Apply(Ease::Exit, 0.5f) < 0.35f);      // 閉じるときは遅く始まる

    motion::Store s;
    const uint32_t id = 0x1234;
    // 初回は行き先そのまま（0 から動かない）
    CHECK(s.Animate(id, 1.0f, tok::kMsHover, Ease::Standard, 10.0, 1, false) == 1.0f);
    // 行き先を 0 に変える。時間とともに 1 → 0（90ms）
    const double t0 = 10.0;
    CHECK(Near(s.Animate(id, 0.0f, tok::kMsHover, Ease::Standard, t0, 2, false), 1.0, 1e-6));     // 変えた瞬間はまだ 1
    const float mid = s.Animate(id, 0.0f, tok::kMsHover, Ease::Standard, t0 + 0.045, 3, false);
    CHECK(mid > 0.0f && mid < 0.5f);                                                              // 45ms で半分以上進んでいる（立ち上がりが速い）
    CHECK(s.Active(id, t0 + 0.045));
    CHECK(Near(s.Animate(id, 0.0f, tok::kMsHover, Ease::Standard, t0 + 0.09, 4, false), 0.0, 1e-6));   // 90ms でちょうど終点
    CHECK(Near(s.Animate(id, 0.0f, tok::kMsHover, Ease::Standard, t0 + 1.0, 5, false), 0.0, 1e-6));
    CHECK(!s.Active(id, t0 + 1.0));

    // retarget は現在値から再開する（飛ばない）
    {
        motion::Store r;
        r.Animate(7, 0.0f, 200.0f, Ease::Standard, 0.0, 1, false);
        r.Animate(7, 1.0f, 200.0f, Ease::Standard, 1.0, 2, false);                 // 0 → 1 を開始
        const float a = r.Animate(7, 1.0f, 200.0f, Ease::Standard, 1.05, 3, false); // 途中の値
        const float b = r.Animate(7, 0.0f, 200.0f, Ease::Exit, 1.05, 4, false);     // 途中で逆向き
        CHECK(Near(a, b, 1e-5));                                                    // 行き先を変えた瞬間は値が連続
        CHECK(r.Animate(7, 0.0f, 200.0f, Ease::Exit, 1.05 + 0.2, 5, false) == 0.0f);
    }
    // 即時（--background / 決定論 / 仮想入力）: 変えた呼び出しで行き先
    {
        motion::Store r;
        r.Animate(9, 0.0f, 200.0f, Ease::Standard, 0.0, 1, true);
        CHECK(r.Animate(9, 1.0f, 200.0f, Ease::Standard, 0.0, 2, true) == 1.0f);
    }
    // 動きを減らす: 1ms で着く
    {
        motion::Store r;
        r.Animate(11, 0.0f, 200.0f, Ease::Standard, 0.0, 1, false, true);
        r.Animate(11, 1.0f, 200.0f, Ease::Standard, 5.0, 2, false, true);
        CHECK(Near(r.Animate(11, 1.0f, 200.0f, Ease::Standard, 5.0 + 0.002, 3, false, true), 1.0, 1e-6));
        CHECK(Near(tok::kReducedMotionMs, 1.0, 1e-6));
    }
    // 掃除: 参照されない id は捨てる
    {
        motion::Store r;
        for (uint32_t i = 0; i < 50; ++i) r.Animate(i, 0.0f, 90.0f, Ease::Standard, 0.0, 1, false);
        for (uint32_t i = 0; i < 10; ++i) r.Animate(i, 0.0f, 90.0f, Ease::Standard, 0.0, 400, false);
        CHECK(r.Size() == 50);
        r.Collect(400, 120);
        CHECK(r.Size() == 10);
    }
    // 指数追従: 時定数ぶん進むと 63%、即時なら行き先
    {
        motion::Store r;
        r.Follow(21, 0.0f, 100.0f, 0.0, 1, false);
        const float v = r.Follow(21, 1.0f, 100.0f, 0.1, 2, false);   // dt = 100ms = 1 時定数
        CHECK(Near(v, 1.0 - std::exp(-1.0), 1e-4));
        float w = v;
        for (int i = 0; i < 400; ++i) w = r.Follow(21, 1.0f, 100.0f, 0.1 + 0.016 * (i + 1), 3 + i, false);
        CHECK(w == 1.0f);   // 十分たてば終点にスナップ
        CHECK(r.Follow(21, 0.25f, 100.0f, 100.0, 999, true) == 0.25f);
    }
}

// ---------------- icons ----------------
void TestIcons()
{
    namespace ic = dx12e::ui::v2::icons;
    CHECK(ic::Count() == 162);   // 自作アイコン v2 の small（icons_v2.json）
    std::set<std::string> names;
    for (int i = 0; i < ic::Count(); ++i) names.insert(ic::Name(i));
    CHECK(static_cast<int>(names.size()) == ic::Count());   // 名前は重複しない
    CHECK(ic::Find("cube") >= 0 && ic::Find("gauge") >= 0 && ic::Find("win-close") >= 0 && ic::Find("nope") == -1 && ic::Find(nullptr) == -1);
    CHECK(ic::Find("ui.cube") == ic::Find("cube") && ic::Find("ui.cloud-download") >= 0);   // ID は "ui." つきでも引ける
    CHECK(std::string(ic::LargeIconPath("comp.light_point", 48)) == "large/comp_light_point_48.png");
    CHECK(ic::NearestSize(18.0f) == 16 || ic::NearestSize(18.0f) == 20);
    CHECK(ic::NearestSize(100.0f) == 32 && ic::NearestSize(1.0f) == 16 && ic::NearestSize(24.0f) == 24);

    const int W = ic::AtlasWidth(), H = ic::AtlasHeight();
    std::vector<uint8_t> used(static_cast<size_t>(W) * H, 0);
    int overlaps = 0, outOfRange = 0, empty = 0;
    for (int s : ic::kSizes)
        for (int i = 0; i < ic::Count(); ++i)
        {
            const ic::AtlasRect r = ic::RectFor(i, s);
            if (r.w != s || r.h != s || r.x < 0 || r.y < 0 || r.x + r.w > W || r.y + r.h > H) { ++outOfRange; continue; }
            for (int y = r.y; y < r.y + r.h; ++y)
                for (int x = r.x; x < r.x + r.w; ++x)
                    if (used[static_cast<size_t>(y) * W + x]++) ++overlaps;
            const uint8_t* bm = ic::Bitmap(i, s);
            int lit = 0;
            for (int k = 0; k < s * s; ++k) lit += bm[k] > 64 ? 1 : 0;
            if (lit < 4) ++empty;
            // 20 格子の外周 2px（ライブ領域の外）には線が出ない（16px でも約 1.6px の余白）。縁の画素の合計がごく小さい
            int border = 0;
            for (int k = 0; k < s; ++k) border += bm[k] + bm[(s - 1) * s + k] + bm[k * s] + bm[k * s + s - 1];
            if (border > 255 * 6) ++empty;
        }
    CHECKF(outOfRange == 0, "アトラスの範囲外: %d", outOfRange);
    CHECKF(overlaps == 0, "アトラスの重なり: %d", overlaps);
    CHECKF(empty == 0, "空・はみ出しのアイコン: %d", empty);
    CHECK(ic::Bitmap(0, 18) == nullptr && ic::Bitmap(-1, 16) == nullptr && ic::Bitmap(162, 16) == nullptr);
    CHECK(ic::RectFor(0, 18).w == 0 && ic::RectFor(999, 16).w == 0);
}

// ---------------- guard（GPU に 0 / 範囲外を渡さない）----------------
void TestGuard()
{
    namespace g = dx12e::ui::v2::guard;
    CHECK(g::BatchInRange(0, 5, 5));
    CHECK(g::BatchInRange(3, 2, 5));
    CHECK(!g::BatchInRange(3, 3, 5));            // 範囲を超える
    CHECK(!g::BatchInRange(5, 1, 5));            // 先頭が末尾
    CHECK(!g::BatchInRange(0, 0, 5));            // 空
    CHECK(!g::BatchInRange(0xFFFFFFFFu, 2, 5));  // 桁あふれ
    CHECK(!g::BatchInRange(0, 1, 0));            // 何もアップロードしていない
    CHECK(g::DescriptorInRange(1000, 1000, 32, 10));
    CHECK(g::DescriptorInRange(1000 + 32 * 9, 1000, 32, 10));
    CHECK(!g::DescriptorInRange(0, 1000, 32, 10));
    CHECK(!g::DescriptorInRange(1000 + 32 * 10, 1000, 32, 10));   // 末尾の次
    CHECK(!g::DescriptorInRange(1000 + 5, 1000, 32, 10));         // 刻みが合わない
    CHECK(!g::DescriptorInRange(999, 1000, 32, 10));
    CHECK(!g::DescriptorInRange(1000, 0, 32, 10) && !g::DescriptorInRange(1000, 1000, 0, 10) && !g::DescriptorInRange(1000, 1000, 32, 0));

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(400, 300);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(400, 300));
    ImGui::Begin("t", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddImage(static_cast<ImTextureID>(0), ImVec2(0, 0), ImVec2(10, 10));                          // 0
    dl->AddImage(static_cast<ImTextureID>(1000 + 32 * 3), ImVec2(20, 0), ImVec2(30, 10));             // 有効
    dl->AddImage(static_cast<ImTextureID>(1000 + 32 * 99), ImVec2(40, 0), ImVec2(50, 10));            // 範囲外
    ImGui::End();
    ImGui::Render();
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)
        if (tex->Status == ImTextureStatus_WantCreate) { tex->SetTexID(static_cast<ImTextureID>(1000)); tex->SetStatus(ImTextureStatus_OK); }
    const g::SanitizeResult r = g::SanitizeTextureIds(ImGui::GetDrawData(), 1000, 32, 10);
    CHECKF(r.fixed == 2, "弾いた数 %u（期待 2）", r.fixed);
    CHECK(r.firstBad == 0);
    int zeroElem = 0, drawn = 0;
    for (int n = 0; n < ImGui::GetDrawData()->CmdListsCount; ++n)
        for (const ImDrawCmd& c : ImGui::GetDrawData()->CmdLists[n]->CmdBuffer)
        {
            if (c.UserCallback || c.TexRef._TexData) continue;
            const uint64_t id = static_cast<uint64_t>(c.TexRef._TexID);
            CHECK(g::DescriptorInRange(id, 1000, 32, 10));   // 弾いた後は全部ヒープの中
            if (c.ElemCount == 0) ++zeroElem; else ++drawn;
        }
    CHECK(drawn >= 1);
    const g::SanitizeResult r2 = g::SanitizeTextureIds(ImGui::GetDrawData(), 1000, 32, 10);
    CHECK(r2.fixed == 0);   // 2 回目は何も弾かない
    (void)zeroElem;
    ImGui::DestroyContext(ctx);
}

} // namespace

int main()
{
    TestGuard();
    TestTokens();
    TestSdf();
    TestBatches();
    TestMotion();
    TestIcons();
    if (g_fail == 0) std::printf("UiV2Tests: OK\n");
    return g_fail == 0 ? 0 : 1;
}
