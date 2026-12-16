#include "editor/panels/SettingsWindowV2.h"

#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/panels/InputActionsPanel.h"
#include "editor/panels/LoadingSettingsPanel.h"
#include "editor/panels/PhysicsLayersPanel.h"
#include "editor/UiV2Editor.h"
#include "editor/UiWidgets.h"
#include "gui/uiv2/UiV2LargeIcons.h"
#include "core/PathResolver.h"
#include "editor/PlayKeepCore.h"
#include "editor/ScriptEditorOpen.h"
#include "editor/EditorPrefs.h"
#include "editor/EditorIcons.h"
#include "editor/UiType.h"
#include "gui/uiv2/UiV2Motion.h"

#include <cmath>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <string>
#include <vector>

namespace dx12e::settingsv2
{
namespace
{
namespace v2e = ::dx12e::ui::v2e;
namespace tok = ::dx12e::ui::v2e::tok;
namespace paint = ::dx12e::ui::v2e::paint;

float P(float logical) { return v2e::PF(logical); }

enum class Kind { Toggle, Combo, Float, Slider, Text, Info, Block };

// 1 つの設定項目。draw は「コントロールだけ」を今のカーソルに描く（幅は ImGui::SetNextItemWidth で渡す）。変更があれば true。
struct Item
{
    std::string cat, group, label, desc;
    Kind kind = Kind::Info;
    std::function<bool(float width)> draw;
    std::function<std::string()> cur;     // 今の値の表示（変更一覧用）
    std::function<std::string()> def;     // 既定の値の表示
    std::function<bool()> isDefault;      // null = 既定の追跡なし
    std::function<void()> reset;
    bool Changed() const { return isDefault && !isDefault(); }
};

struct Cat { std::string id, label, icon, group; };

// ---- 窓の状態（1 窓だけ）----
struct State
{
    int lastFrame = -10;
    int mode = 0;                 // 0 = エンジン / 1 = プロジェクト
    std::string cat[2] = {"graphics", "loading"};
    char query[96] = {};
    bool startupSound = false, startupSoundLoaded = false;
    editor::LoadingSettingsPanel loading;
    bool loadingLoaded = false;
};
State& S() { static State s; return s; }

bool IcontainsAscii(const std::string& h, const std::string& n)
{
    if (n.empty()) return true;
    auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    std::string a, b;
    a.reserve(h.size()); b.reserve(n.size());
    for (unsigned char c : h) a.push_back(lower(c));
    for (unsigned char c : n) b.push_back(lower(c));
    return a.find(b) != std::string::npos;
}

// "%.2f" / "%.1f deg" のような ImGui 用の書式から、小数の桁数と後ろの文字を取って表示用の文字列にする。
std::string F(const char* fmt, float v)
{
    const std::string f = fmt ? fmt : "";
    int prec = 3;
    std::string suffix;
    const size_t dot = f.find('.');
    const size_t fpos = f.find('f', dot == std::string::npos ? 0 : dot);
    if (dot != std::string::npos && dot + 1 < f.size() && std::isdigit(static_cast<unsigned char>(f[dot + 1]))) prec = f[dot + 1] - '0';
    if (fpos != std::string::npos) suffix = f.substr(fpos + 1);
    return std::format("{:.{}f}{}", static_cast<double>(v), prec, suffix);
}

// ---- 部品 ----
bool Switch(const char* id, bool* v)
{
    const float w = P(40.0f), h = P(22.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w + P(52.0f), h));
    const ImGuiID gid = ImGui::GetItemID();
    const bool hov = ImGui::IsItemHovered();
    if (clicked) *v = !*v;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float t = ui::v2::motion::Animate(gid, *v ? 1.0f : 0.0f, tok::kMsHover);
    const ImVec2 mn = p, mx(p.x + w, p.y + h);
    paint::FillRRect(dl, v2e::R(mn, mx), paint::Corners::All(h * 0.5f), v2e::U(v2e::Mix(hov ? tok::kLineStrong : tok::kS4, tok::kPrimary, t)));
    if (t < 0.99f) paint::StrokeRRect(dl, v2e::R(mn, mx), paint::Corners::All(h * 0.5f), 1.0f, paint::StrokeAlign::Inside, v2e::UA(tok::kLineRing, 1.0f - t));
    const float cx = p.x + h * 0.5f + t * (w - h);
    paint::Circle(dl, cx, p.y + h * 0.5f, h * 0.5f - P(3.0f), v2e::U(v2e::Mix(tok::kT3, tok::kPrimaryFg, t)));
    const char* txt = *v ? "\xe3\x82\xaa\xe3\x83\xb3" : "\xe3\x82\xaa\xe3\x83\x95";   // オン / オフ
    dl->AddText(ImVec2(p.x + w + P(10.0f), p.y + (h - ImGui::GetTextLineHeight()) * 0.5f), v2e::U(tok::kT2), txt);
    return clicked;
}

// ---- 項目の作り手 ----
using Items = std::vector<Item>;

Item ToggleItem(const char* cat, const char* group, const char* label, const char* desc, std::function<bool()> get, std::function<void(bool)> set, bool defVal)
{
    Item it; it.cat = cat; it.group = group; it.label = label; it.desc = desc; it.kind = Kind::Toggle;
    it.draw = [get, set, label](float) {
        bool v = get();
        if (Switch((std::string("##sw_") + label).c_str(), &v)) { set(v); return true; }
        return false;
    };
    auto txt = [](bool b) { return std::string(b ? "\xe3\x82\xaa\xe3\x83\xb3" : "\xe3\x82\xaa\xe3\x83\x95"); };
    it.cur = [get, txt] { return txt(get()); };
    it.def = [defVal, txt] { return txt(defVal); };
    it.isDefault = [get, defVal] { return get() == defVal; };
    it.reset = [set, defVal] { set(defVal); };
    return it;
}

Item ComboItem(const char* cat, const char* group, const char* label, const char* desc, std::vector<std::string> names, std::function<int()> get,
               std::function<void(int)> set, int defVal, bool track = true)
{
    Item it; it.cat = cat; it.group = group; it.label = label; it.desc = desc; it.kind = Kind::Combo;
    it.draw = [names, get, set, label](float w) {
        int idx = get();
        std::vector<const char*> ptrs;
        for (const auto& n : names) ptrs.push_back(n.c_str());
        ImGui::SetNextItemWidth(w);
        if (ui::Combo((std::string("##cb_") + label).c_str(), &idx, ptrs.data(), static_cast<int>(ptrs.size())))
        {
            set(idx);
            return true;
        }
        return false;
    };
    auto nameOf = [names](int i) { return (i >= 0 && i < static_cast<int>(names.size())) ? names[static_cast<size_t>(i)] : std::string("-"); };
    it.cur = [get, nameOf] { return nameOf(get()); };
    if (track)
    {
        it.def = [defVal, nameOf] { return nameOf(defVal); };
        it.isDefault = [get, defVal] { return get() == defVal; };
        it.reset = [set, defVal] { set(defVal); };
    }
    return it;
}

Item FloatItem(const char* cat, const char* group, const char* label, const char* desc, float* v, float speed, float mn, float mx, const char* fmt,
               float defVal, std::function<void()> onChange = nullptr, bool slider = false)
{
    Item it; it.cat = cat; it.group = group; it.label = label; it.desc = desc; it.kind = slider ? Kind::Slider : Kind::Float;
    std::string f = fmt;
    it.draw = [=](float w) {
        ImGui::SetNextItemWidth(w);
        const std::string id = std::string("##fl_") + label;
        const bool ch = slider ? ui::SliderFloat(id.c_str(), v, mn, mx, f.c_str()) : ui::DragFloat(id.c_str(), v, speed, mn, mx, f.c_str());
        if (ch && onChange) onChange();
        return ch;
    };
    it.cur = [=] { return F(f.c_str(), *v); };
    it.def = [=] { return F(f.c_str(), defVal); };
    it.isDefault = [=] { return std::fabs(*v - defVal) < 1e-5f; };
    it.reset = [=] { *v = defVal; if (onChange) onChange(); };
    return it;
}

Item InfoItem(const char* cat, const char* group, const char* label, const char* desc, std::function<std::string()> text)
{
    Item it; it.cat = cat; it.group = group; it.label = label; it.desc = desc; it.kind = Kind::Info;
    it.draw = [text](float) { ImGui::TextColored(v2e::v2::V4(tok::kT2), "%s", text().c_str()); return false; };
    it.cur = text;
    return it;
}

Item BlockItem(const char* cat, const char* label, std::function<void(float)> body)
{
    Item it; it.cat = cat; it.label = label; it.kind = Kind::Block;
    it.draw = [body](float w) { body(w); return false; };
    return it;
}

// ---- 項目の一覧を作る（毎フレーム。値は参照で持つので軽い）----
void BuildItems(EditorContext& ctx, const Binds& b, int mode, Items& out)
{
    State& st = S();
    if (!st.startupSoundLoaded) { st.startupSound = SplashScreen::GetStartupSoundSetting(); st.startupSoundLoaded = true; }

    static const std::vector<std::string> kQual = {"1024 (Low)", "2048 (Medium)", "4096 (High)", "8192 (Ultra)"};
    static const u32 kSizes[] = {1024, 2048, 4096, 8192};

    auto shadowItems = [&](const char* cat) {
        out.push_back(ComboItem(cat, "シャドウ", "影の解像度", "影のテクスチャの大きさ。大きいほど輪郭がきれいで、重くなります。", kQual,
                                [&b] { return static_cast<int>(*b.shadowQualityIndex); },
                                [&b](int i) { *b.shadowQualityIndex = i; *b.shadowMapSize = kSizes[std::clamp(i, 0, 3)]; *b.shadowMapDirty = true; }, 1));
        out.push_back(InfoItem(cat, "シャドウ", "実サイズ", "いま使っている影の大きさです。", [&b] { return std::format("{} x {}", *b.shadowMapSize, *b.shadowMapSize); }));
        out.push_back(FloatItem(cat, "シャドウ", "カスケード分割 λ", "0 で均等、1 で近くを細かく分けます。", b.cascadeSplitLambda, 0.01f, 0.0f, 1.0f, "%.2f", 0.7f, nullptr, true));
        out.push_back(FloatItem(cat, "シャドウ", "境界ブレンド", "カスケードの継ぎ目をなじませる幅です。", b.cascadeBlendBand, 0.01f, 0.0f, 5.0f, "%.2f", 1.5f, nullptr, true));
        out.push_back(ToggleItem(cat, "シャドウ", "カスケード可視化", "カスケードの範囲を色分けして表示します。", [&b] { return *b.showCascadeDebug; },
                                 [&b](bool v) { *b.showCascadeDebug = v; }, false));
    };
    auto displayItems = [&](const char* cat) {
        out.push_back(ToggleItem(cat, "表示", "VSync", "画面の更新に合わせて描画します。切ると速くなりますが、画面が割れることがあります。", [&b] { return *b.useVsync; },
                                 [&b](bool v) { *b.useVsync = v; }, true));
        out.push_back(ToggleItem(cat, "表示", "常にリアルタイム", "窓が裏に回っても、操作がなくても、描画を間引きません。",
                                 [] { return prefs::GetBool("perf.alwaysRealtime", false); }, [](bool v) { prefs::SetBool("perf.alwaysRealtime", v); }, false));
    };
    auto buildBlock = [&](const char* cat) {
        out.push_back(BlockItem(cat, "ビルド", [&ctx](float) {
            ImGui::TextColored(v2e::v2::V4(tok::kT2), "ビルドの構成・開始シーン・出力先は「ビルド設定」で決めます。");
            ImGui::Dummy(ImVec2(1, P(6.0f)));
            if (ui::v2::Button("ビルド設定を開く", ImVec2(P(180.0f), P(40.0f)))) ctx.showBuildSettings = true;
        }));
    };

    if (mode == 0)
    {
        // ---- グラフィックス ----
        shadowItems("graphics");
        displayItems("graphics");
        // ---- 入力 ----
        out.push_back(FloatItem("input", "ギズモ", "移動スナップ", "Ctrl ドラッグ中に位置がこの刻みへ吸着します。", &ctx.snapTranslate, 0.05f, 0.001f, 1000.0f, "%.3f m", 1.0f));
        out.push_back(FloatItem("input", "ギズモ", "回転スナップ", "Ctrl ドラッグ中に角度がこの刻みへ吸着します。", &ctx.snapRotateDeg, 0.5f, 0.1f, 180.0f, "%.1f deg", 15.0f));
        out.push_back(FloatItem("input", "ギズモ", "スケールスナップ", "Ctrl ドラッグ中に倍率がこの刻みへ吸着します。", &ctx.snapScale, 0.01f, 0.001f, 100.0f, "%.3f", 0.1f));
        out.push_back(ToggleItem("input", "ギズモ", "常にスナップ", "Ctrl を押さなくても、いつもスナップします。", [&ctx] { return ctx.snapAlways; }, [&ctx](bool v) { ctx.snapAlways = v; }, false));
        if (b.camera)
        {
            out.push_back(InfoItem("input", "カメラ", "位置", "シーンビューのカメラの位置です。", [&b] {
                const auto p = b.camera->GetPosition();
                return std::format("{:.1f}, {:.1f}, {:.1f}", p.x, p.y, p.z);
            }));
            static float s_camSpeed = 5.0f;
            s_camSpeed = b.camera->GetMoveSpeed();
            Item it = FloatItem("input", "カメラ", "移動速度", "右クリック + WASD で飛ぶときの速さです。", &s_camSpeed, 0.1f, 1.0f, 50.0f, "%.1f", 5.0f,
                                [&b] { b.camera->SetMoveSpeed(s_camSpeed); }, true);
            out.push_back(std::move(it));
        }
        // ---- 音 ----
        if (b.audio)
        {
            static float s_master = 1, s_bgm = 1, s_sfx = 1;
            s_master = b.audio->GetMasterVolume(); s_bgm = b.audio->GetBGMVolume(); s_sfx = b.audio->GetSFXVolume();
            out.push_back(FloatItem("audio", "音量", "マスター", "すべての音の大きさです。", &s_master, 0.01f, 0.0f, 1.0f, "%.2f", 1.0f, [&b] { b.audio->SetMasterVolume(s_master); }, true));
            out.push_back(FloatItem("audio", "音量", "BGM", "BGM の大きさです。", &s_bgm, 0.01f, 0.0f, 1.0f, "%.2f", 1.0f, [&b] { b.audio->SetBGMVolume(s_bgm); }, true));
            out.push_back(FloatItem("audio", "音量", "SE", "効果音の大きさです。", &s_sfx, 0.01f, 0.0f, 1.0f, "%.2f", 1.0f, [&b] { b.audio->SetSFXVolume(s_sfx); }, true));
            out.push_back(BlockItem("audio", "試聴", [&b](float) {
                AudioSystem* au = b.audio;
                for (const auto& bgm : au->GetBGMList())
                {
                    ImGui::PushID(bgm.c_str());
                    if (ui::v2::Button("\xe2\x96\xb6")) au->PlayBGM(bgm);
                    ImGui::SameLine(); ImGui::TextUnformatted(std::filesystem::path(bgm).filename().string().c_str());
                    ImGui::PopID();
                }
                if (!au->GetBGMList().empty() && ui::v2::Button("BGM \xe5\x81\x9c\xe6\xad\xa2")) au->StopBGM();
                for (const auto& sfx : au->GetSFXList())
                {
                    ImGui::PushID(sfx.c_str());
                    if (ui::v2::Button("\xe2\x96\xb6")) au->PlaySFX(sfx);
                    ImGui::SameLine(); ImGui::TextUnformatted(std::filesystem::path(sfx).filename().string().c_str());
                    ImGui::PopID();
                }
                if (!au->GetSFXList().empty() && ui::v2::Button("SE \xe5\x85\xa8\xe5\x81\x9c\xe6\xad\xa2")) au->StopAllSFX();
            }));
        }
        // ---- 外観 ----
        out.push_back(ToggleItem("appearance", "表示", "新しい見た目", "OFF にすると旧い見た目に戻せます（旧い見た目は 1 版だけ残します）。次回の起動から反映されます。",
                                 [] { return prefs::GetBool("ui.v2", true); }, [](bool v) { prefs::SetBool("ui.v2", v); }, true));
        out.push_back(ToggleItem("appearance", "表示", "詰めた表示", "行と部品の高さだけを低くして、一度にたくさん出します。次回の起動から反映されます。",
                                 [] { return prefs::GetBool("ui.v2.dense", false); }, [](bool v) { prefs::SetBool("ui.v2.dense", v); }, false));
        out.push_back(ToggleItem("appearance", "動きと音", "起動音", "エディタの起動画面で鳴る効果音です。次回の起動から反映されます。",
                                 [&st] { return st.startupSound; }, [&st](bool v) { st.startupSound = v; SplashScreen::SetStartupSoundSetting(v); }, false));
        // ---- エディタ ----
        {
            std::vector<std::string> pols = {playkeep::PolicyLabel(playkeep::Policy::Ask), playkeep::PolicyLabel(playkeep::Policy::Keep),
                                             playkeep::PolicyLabel(playkeep::Policy::Discard)};
            out.push_back(ComboItem("editor", "Play", "Play 中の変更", "Play 中に変えた値を、Stop したときにどうするかです。残した値は 1 回の Undo で戻せます。", pols,
                                    [] { return playkeep::PolicyToInt(playkeep::PolicyFromInt(prefs::GetInt("play.keepPolicy", 0))); },
                                    [](int i) { prefs::SetInt("play.keepPolicy", i); }, 0));
        }
        {
            std::vector<std::string> eds = {"自動（VS Code があれば優先）", "VS Code", "Rider", "Notepad++", "既定のアプリ", "カスタムコマンド"};
            out.push_back(ComboItem("editor", "スクリプト", "スクリプトエディタ", "エラーの file:line をクリックしたときに、その行を開くエディタです。", eds,
                                    [] { return static_cast<int>(scripteditor::GetKind()); },
                                    [](int i) { scripteditor::SetKind(static_cast<scripteditor::Kind>(i)); }, 0));
            if (scripteditor::GetKind() == scripteditor::Kind::Custom)
            {
                Item it; it.cat = "editor"; it.group = "スクリプト"; it.label = "コマンド"; it.kind = Kind::Text;
                it.desc = "実行ファイルと引数。{file} がファイル、{line} が行番号になります。";
                it.draw = [](float w) {
                    static char buf[512];
                    static bool init = false;
                    if (!init)
                    {
                        const std::string cur = scripteditor::GetCustomCommand();
                        const size_t n = std::min(cur.size(), sizeof(buf) - 1);
                        std::copy_n(cur.data(), n, buf);
                        buf[n] = '\0';
                        init = true;
                    }
                    ImGui::SetNextItemWidth(w);
                    if (ui::InputText("##edcmd", buf, sizeof(buf))) { scripteditor::SetCustomCommand(buf); return true; }
                    return false;
                };
                out.push_back(std::move(it));
            }
            out.push_back(InfoItem("editor", "スクリプト", "見つかったエディタ", "このPCで見つかったものです。", [] {
                const scripteditor::Found& fd = scripteditor::DetectEditors();
                return std::format("VS Code {} / Rider {} / Notepad++ {}", fd.vscode.empty() ? "なし" : "あり", fd.rider.empty() ? "なし" : "あり",
                                   fd.notepadpp.empty() ? "なし" : "あり");
            }));
        }
        // ---- ビューポート ----
        if (b.physics)
        {
            out.push_back(ToggleItem("viewport", "当たり判定", "当たり判定を表示", "コライダーとトリガーの形をワイヤーで重ねます。",
                                     [&b] { return b.physics->IsEnabled(); },
                                     [&b](bool v) { b.physics->SetEnabled(v); *b.physicsDebugDraw = v; }, false));
            if (b.physics->IsEnabled())
            {
                auto& flt = b.physics->Filter();
                out.push_back(ComboItem("viewport", "当たり判定", "表示範囲", "「選択中のみ」が見やすくなります。調べたいオブジェクトを選ぶと、それと子だけが出ます。",
                                        {"すべて", "選択中のみ（子も）", "カメラの近くだけ"}, [&flt] { return static_cast<int>(flt.scope); },
                                        [&flt](int i) { flt.scope = static_cast<dx12e::DebugDrawFilter::Scope>(i); }, 0, false));
                if (flt.scope == dx12e::DebugDrawFilter::Scope::NearCamera)
                    out.push_back(FloatItem("viewport", "当たり判定", "距離", "「カメラの近くだけ」のときの範囲です。", &flt.maxDistance, 0.5f, 1.0f, 500.0f, "%.0f m", 20.0f));
                out.push_back(BlockItem("viewport", "凡例", [&b](float) {
                    auto& f = b.physics->Filter();
                    auto swatch = [](ImVec4 c, const char* label, bool* on, const char* tip) {
                        ImGui::PushID(label);
                        ImGui::ColorButton("##swatch", c, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker, ui::Px(12.0f, 12.0f));
                        ImGui::SameLine();
                        ui::Checkbox(label, on);
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
                        ImGui::PopID();
                    };
                    swatch(ui::tok::V(ui::tok::K::SwatchDynamic), "動く (Dynamic)", &f.showDynamic, "物理で動くコライダー");
                    swatch(ui::tok::V(ui::tok::K::SwatchStatic), "動かない (Static)", &f.showStatic, "床や壁。数が多いと線が埋まるので、まず切ってみてください");
                    swatch(ui::tok::V(ui::tok::K::SwatchKinematic), "Kinematic", &f.showKinematic, "スクリプトが位置を決めるコライダー");
                    swatch(ui::tok::V(ui::tok::K::SwatchCharacter), "CharacterController", &f.showCharacter, "接地中は緑、空中はオレンジ");
                    swatch(ui::tok::V(ui::tok::K::SwatchTrigger), "トリガー", &f.showTriggers, "入っている間は白く光る");
                    swatch(ui::tok::V(ui::tok::K::SwatchOrphan), "当たらない", &f.showOrphans, "コライダーはあるが RigidBody が無い。物理に登録されていません");
                }));
            }
        }
        buildBlock("build");
    }
    else
    {
        // ---- プロジェクト設定 ----
        out.push_back(BlockItem("loading", "ロード画面", [&st](float) {
            if (!st.loadingLoaded) { st.loading.Load(PathResolver::AssetsDir()); st.loadingLoaded = true; }
            ImGui::SetNextItemOpen(true, ImGuiCond_Appearing);   // 項目が見えている窓なので、折りたたみは最初から開く
            st.loading.Draw();
        }));
        shadowItems("pgraphics");
        displayItems("pgraphics");
        out.push_back(BlockItem("physics", "物理レイヤー", [](float) { editor::DrawPhysicsLayersEditor(PathResolver::AssetsDir()); }));
        if (ctx.actionMap)
            out.push_back(BlockItem("pinput", "入力マップ", [&ctx](float) { editor::DrawInputActionsEditor(*ctx.actionMap, ctx.saveActionBindings); }));
        buildBlock("pbuild");
    }
}

std::vector<Cat> Cats(int mode)
{
    if (mode == 0)
        return {{"graphics", "グラフィックス", "settings.graphics", "エンジン"}, {"input", "入力", "settings.input", "エンジン"}, {"audio", "音", "settings.audio", "エンジン"},
                {"appearance", "外観", "settings.appearance", "エディタ"}, {"editor", "エディタ", "settings.editor", "エディタ"},
                {"viewport", "ビューポート", "settings.performance", "エディタ"}, {"build", "ビルド", "settings.project", "エディタ"}};
    return {{"loading", "ロード画面", "settings.general", "プロジェクト"}, {"pgraphics", "グラフィックス", "settings.graphics", "プロジェクト"},
            {"physics", "物理", "settings.physics", "プロジェクト"}, {"pinput", "入力マップ", "settings.input", "プロジェクト"}, {"pbuild", "ビルド", "settings.project", "プロジェクト"}};
}

void LargeOrSmall(ImDrawList* dl, const char* id, const char* fallback, ImVec2 c, float px, ImU32 col)
{
    if (!ui::v2::icons::DrawLarge(dl, id, c, px)) v2e::DrawIconId(dl, fallback, c, col, px);
}

void Text(ImDrawList* dl, ImVec2 p, tok::Rgba c, const char* s, bool bold = false)
{
    if (bold) ui::PushBold();
    dl->AddText(p, v2e::U(c), s);
    if (bold) ui::PopBold();
}
float TextW(const char* s, bool bold = false)
{
    if (bold) ui::PushBold();
    const float w = ImGui::CalcTextSize(s).x;
    if (bold) ui::PopBold();
    return w;
}

// 行: 戻り値は変更の有無。x0 = 行の左端（画面座標）、w = 行の幅。
bool DrawRow(ImDrawList* dl, Item& it, int idx, float w)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool wide = w >= P(760.0f);
    const float ctrlW = P(wide ? 300.0f : 280.0f);
    const float resetW = P(112.0f);
    const float labelW = P(wide ? 200.0f : 0.0f);
    const bool changed = it.Changed();

    float descW, descX;
    float rowH;
    const float lineH = ImGui::GetTextLineHeight();
    if (wide)
    {
        descX = labelW + ctrlW + P(24.0f);
        descW = std::max(P(120.0f), w - descX - resetW - P(8.0f));
        const float dh = it.desc.empty() ? 0.0f : ImGui::CalcTextSize(it.desc.c_str(), nullptr, false, descW).y;
        rowH = std::max(P(52.0f), dh + P(22.0f));
    }
    else
    {
        descX = 0.0f;
        descW = std::max(P(120.0f), w - ctrlW - resetW - P(24.0f));
        const float dh = it.desc.empty() ? 0.0f : ImGui::CalcTextSize(it.desc.c_str(), nullptr, false, descW).y;
        rowH = std::max(P(56.0f), lineH + dh + P(24.0f));
    }

    ImGui::PushID(idx);
    // 変更済みの印: 左の 3px の帯
    if (changed) paint::FillRRect(dl, paint::Rect{p.x - P(14.0f), p.y + P(14.0f), p.x - P(11.0f), p.y + rowH - P(14.0f)}, paint::Corners::All(P(1.5f)), v2e::U(tok::kT1));

    // ラベル（と、狭いときは説明を下に）
    const float ty = wide ? p.y + (rowH - lineH) * 0.5f : p.y + P(11.0f);
    Text(dl, ImVec2(p.x, ty), tok::kT1, it.label.c_str(), true);
    if (wide)
    {
        if (!it.desc.empty())
        {
            const ImVec2 dp(p.x + descX, p.y + P(11.0f));
            dl->AddText(nullptr, 0.0f, dp, v2e::U(tok::kT3), it.desc.c_str(), nullptr, descW);
        }
    }
    else if (!it.desc.empty())
    {
        dl->AddText(nullptr, 0.0f, ImVec2(p.x, ty + lineH + P(3.0f)), v2e::U(tok::kT3), it.desc.c_str(), nullptr, descW);
    }

    // コントロール
    const float cx = wide ? p.x + labelW : p.x + w - ctrlW - resetW;
    const float ch = P(34.0f);
    ImGui::SetCursorScreenPos(ImVec2(cx, p.y + (rowH - ch) * 0.5f));
    bool ret = false;
    if (it.draw) ret = it.draw(ctrlW);

    // 既定に戻す
    if (changed && it.reset)
    {
        ImGui::SetCursorScreenPos(ImVec2(p.x + w - resetW, p.y + (rowH - P(30.0f)) * 0.5f));
        const bool clicked = ImGui::InvisibleButton("##reset", ImVec2(resetW, P(30.0f)));
        const bool hov = ImGui::IsItemHovered();
        const ImVec2 mn = ImGui::GetItemRectMin();
        v2e::DrawIconId(dl, "refresh", ImVec2(mn.x + P(14.0f), mn.y + P(15.0f)), v2e::U(hov ? tok::kT1 : tok::kT3), P(16.0f));
        dl->AddText(ImVec2(mn.x + P(30.0f), mn.y + (P(30.0f) - lineH) * 0.5f), v2e::U(hov ? tok::kT1 : tok::kT3), "\xe6\x97\xa2\xe5\xae\x9a\xe3\x81\xab\xe6\x88\xbb\xe3\x81\x99");
        if (clicked) { it.reset(); ret = true; }
    }

    // 行の下の線
    paint::HLine(dl, p.x, p.x + w, std::floor(p.y + rowH - 1.0f), v2e::U(tok::kLineHair));
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rowH));
    ImGui::Dummy(ImVec2(w, 0.0f));
    ImGui::PopID();
    return ret;
}

} // namespace

bool Matches(const char* q, const char* label, const char* desc, const char* group)
{
    if (!q || !*q) return true;
    const std::string n = q;
    return IcontainsAscii(label ? label : "", n) || IcontainsAscii(desc ? desc : "", n) || IcontainsAscii(group ? group : "", n);
}

bool Showing() { return ImGui::GetFrameCount() - S().lastFrame <= 2; }

void Draw(EditorContext& ctx, const Binds& b)
{
    State& st = S();
    st.lastFrame = ImGui::GetFrameCount();
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const float W = std::min(vp->Size.x - P(96.0f), P(2100.0f));
    const float H = std::min(vp->Size.y - P(64.0f), P(1170.0f));
    ImGui::SetNextWindowSize(ImVec2(W, H), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImVec2(vp->GetCenter().x, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, P(tok::kRadiusFloating));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, v2e::v2::V4(tok::kS1));
    ImGui::PushStyleColor(ImGuiCol_Border, v2e::v2::V4(tok::kEdgeE3));
    const ImGuiWindowFlags wf = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                                ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;
    const bool open = ImGui::Begin("\xe3\x82\xa8\xe3\x83\xb3\xe3\x82\xb8\xe3\x83\xb3\xe8\xa8\xad\xe5\xae\x9a###\xe3\x82\xa8\xe3\x83\xb3\xe3\x82\xb8\xe3\x83\xb3\xe8\xa8\xad\xe5\xae\x9a", nullptr, wf);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    if (!open) { ImGui::End(); return; }
    v2e::MarkFloatingTool();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetWindowPos();
    const float w = ImGui::GetWindowWidth(), h = ImGui::GetWindowHeight();
    const float headH = P(56.0f), footH = P(60.0f), navW = P(290.0f), rightW = P(360.0f);
    const float lineH = ImGui::GetTextLineHeight();

    Items items;
    BuildItems(ctx, b, st.mode, items);
    const std::vector<Cat> cats = Cats(st.mode);
    std::string& curCat = st.cat[st.mode];
    {
        bool ok = false;
        for (const Cat& c : cats) ok |= (c.id == curCat);
        if (!ok) curCat = cats[0].id;
    }
    const std::string query = st.query;
    auto visible = [&](const Item& it) { return Matches(query.c_str(), it.label.c_str(), it.desc.c_str(), it.group.c_str()); };

    int changedTotal = 0;
    for (const Item& it : items) changedTotal += it.Changed() ? 1 : 0;

    // ---- 面 ----
    const ImVec2 bodyMn(o.x, o.y + headH), bodyMx(o.x + w, o.y + h - footH);
    paint::FillRRect(dl, v2e::R(o, ImVec2(o.x + w, o.y + headH)), paint::Corners{P(tok::kRadiusFloating), P(tok::kRadiusFloating), 0, 0}, v2e::U(tok::kS2));
    paint::HLine(dl, o.x, o.x + w, o.y + headH - 1.0f, v2e::U(tok::kLineHair));
    paint::FillRRect(dl, v2e::R(ImVec2(o.x, bodyMn.y), ImVec2(o.x + navW, bodyMx.y)), paint::Corners{}, v2e::U(tok::kS0));
    paint::VLine(dl, o.x + navW, bodyMn.y, bodyMx.y, v2e::U(tok::kLineHair));
    const bool hasRight = (st.mode == 0);
    if (hasRight)
    {
        paint::FillRRect(dl, v2e::R(ImVec2(o.x + w - rightW, bodyMn.y), bodyMx), paint::Corners{}, v2e::U(tok::kS0));
        paint::VLine(dl, o.x + w - rightW, bodyMn.y, bodyMx.y, v2e::U(tok::kLineHair));
    }
    paint::FillRRect(dl, v2e::R(ImVec2(o.x, bodyMx.y), ImVec2(o.x + w, o.y + h)), paint::Corners{0, 0, P(tok::kRadiusFloating), P(tok::kRadiusFloating)}, v2e::U(tok::kS2));
    paint::HLine(dl, o.x, o.x + w, bodyMx.y, v2e::U(tok::kLineHair));

    // ---- ヘッダ ----
    v2e::DrawIconId(dl, "sliders", ImVec2(o.x + P(30.0f), o.y + headH * 0.5f), v2e::U(tok::kT2), P(20.0f));
    const char* title = st.mode == 0 ? "\xe3\x82\xa8\xe3\x83\xb3\xe3\x82\xb8\xe3\x83\xb3\xe8\xa8\xad\xe5\xae\x9a" : "\xe3\x83\x97\xe3\x83\xad\xe3\x82\xb8\xe3\x82\xa7\xe3\x82\xaf\xe3\x83\x88\xe8\xa8\xad\xe5\xae\x9a";
    ui::type::Push(ui::type::Role::H2);
    dl->AddText(ImVec2(o.x + P(52.0f), o.y + (headH - ImGui::GetTextLineHeight()) * 0.5f), v2e::U(tok::kT1), title);
    const float titleW = ImGui::CalcTextSize(title).x;
    ui::type::Pop();
    // エンジン / プロジェクト の切り替え（見出しの右）
    {
        const char* names[2] = {"\xe3\x82\xa8\xe3\x83\xb3\xe3\x82\xb8\xe3\x83\xb3", "\xe3\x83\x97\xe3\x83\xad\xe3\x82\xb8\xe3\x82\xa7\xe3\x82\xaf\xe3\x83\x88"};
        const float segW = P(84.0f), segH = P(32.0f);
        const ImVec2 sp(o.x + P(52.0f) + titleW + P(24.0f), o.y + (headH - segH) * 0.5f);
        paint::FillRRect(dl, v2e::R(sp, ImVec2(sp.x + segW * 2.0f, sp.y + segH)), paint::Corners::All(P(6.0f)), v2e::U(tok::kWell));
        for (int i = 0; i < 2; ++i)
        {
            const ImVec2 a(sp.x + segW * static_cast<float>(i), sp.y), z(a.x + segW, a.y + segH);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##mode", ImVec2(segW, segH))) st.mode = i;
            ImGui::PopID();
            if (st.mode == i)
            {
                paint::FillRRect(dl, v2e::R(ImVec2(a.x + P(2.0f), a.y + P(2.0f)), ImVec2(z.x - P(2.0f), z.y - P(2.0f))), paint::Corners::All(P(5.0f)), v2e::U(tok::kS3));
                paint::StrokeRRect(dl, v2e::R(ImVec2(a.x + P(2.0f), a.y + P(2.0f)), ImVec2(z.x - P(2.0f), z.y - P(2.0f))), paint::Corners::All(P(5.0f)), 1.0f,
                                   paint::StrokeAlign::Inside, v2e::U(tok::kRaisedRing));
            }
            const float tw = TextW(names[i]);
            Text(dl, ImVec2(a.x + (segW - tw) * 0.5f, a.y + (segH - lineH) * 0.5f), st.mode == i ? tok::kT1 : tok::kT3, names[i]);
        }
        if (st.mode == 1)
        {
            std::string ad = PathResolver::AssetsDir();
            while (!ad.empty() && (ad.back() == '/' || ad.back() == '\\')) ad.pop_back();
            const std::string proj = std::filesystem::path(ad).parent_path().filename().string();
            Text(dl, ImVec2(sp.x + segW * 2.0f + P(18.0f), o.y + (headH - lineH) * 0.5f), tok::kT3, proj.c_str());
        }
    }
    // 検索欄と閉じる
    {
        const float sw = P(380.0f);
        const float closeSz = P(36.0f);
        ImGui::SetCursorScreenPos(ImVec2(o.x + w - P(18.0f) - closeSz - P(12.0f) - sw, o.y + (headH - P(36.0f)) * 0.5f));
        ImGui::SetNextItemWidth(sw);
        ui::SearchField("##setsearch", st.query, sizeof(st.query), "\xe8\xa8\xad\xe5\xae\x9a\xe3\x82\x92\xe6\xa4\x9c\xe7\xb4\xa2\xef\xbc\x88\xe4\xbe\x8b: \xe5\xbd\xb1 / VSync / \xe8\xb5\xb7\xe5\x8b\x95\xe9\x9f\xb3\xef\xbc\x89");
        ImGui::SetCursorScreenPos(ImVec2(o.x + w - P(18.0f) - closeSz, o.y + (headH - closeSz) * 0.5f));
        if (v2e::IconBtn("setclose", ICON_CLOSE, "\xe9\x96\x89\xe3\x81\x98\xe3\x82\x8b", v2e::BtnStyle::Ghost, 36.0f)) ctx.showEngineSettings = false;
    }

    // ---- 左: ナビ ----
    ImGui::SetCursorScreenPos(ImVec2(o.x, bodyMn.y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4());
    ImGui::BeginChild("##setnav", ImVec2(navW, bodyMx.y - bodyMn.y), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    {
        ImDrawList* ndl = ImGui::GetWindowDrawList();
        std::string lastGroup;
        ImGui::Dummy(ImVec2(1, P(8.0f)));
        for (const Cat& c : cats)
        {
            int count = 0, chg = 0;
            for (const Item& it : items)
                if (it.cat == c.id && it.kind != Kind::Block && it.kind != Kind::Info && visible(it)) { ++count; chg += it.Changed() ? 1 : 0; }
            int blocks = 0;
            for (const Item& it : items) if (it.cat == c.id && it.kind == Kind::Block && visible(it)) ++blocks;
            if (!query.empty() && count + blocks == 0) continue;
            if (c.group != lastGroup)
            {
                lastGroup = c.group;
                const ImVec2 gp = ImGui::GetCursorScreenPos();
                Text(ndl, ImVec2(gp.x + P(26.0f), gp.y + P(8.0f)), tok::kT3, c.group.c_str());
                ImGui::Dummy(ImVec2(1, P(34.0f)));
            }
            const ImVec2 ip = ImGui::GetCursorScreenPos();
            const float iw = navW - P(24.0f), ih = P(44.0f);
            ImGui::SetCursorScreenPos(ImVec2(ip.x + P(12.0f), ip.y));
            ImGui::PushID(c.id.c_str());
            if (ImGui::InvisibleButton("##cat", ImVec2(iw, ih))) curCat = c.id;
            const bool hov = ImGui::IsItemHovered();
            ImGui::PopID();
            const bool sel = (curCat == c.id);
            const ImVec2 mn(ip.x + P(12.0f), ip.y), mx(mn.x + iw, mn.y + ih);
            if (sel)
            {
                paint::FillRRect(ndl, v2e::R(mn, mx), paint::Corners::All(P(6.0f)), v2e::U(tok::kS3));
                paint::FillRRect(ndl, paint::Rect{mn.x, mn.y + P(8.0f), mn.x + P(3.0f), mx.y - P(8.0f)}, paint::Corners::All(P(1.5f)), v2e::U(tok::kAcc));
            }
            else if (hov) paint::FillRRect(ndl, v2e::R(mn, mx), paint::Corners::All(P(6.0f)), v2e::UA(tok::kS3, 0.6f));
            LargeOrSmall(ndl, c.icon.c_str(), "sliders", ImVec2(mn.x + P(26.0f), mn.y + ih * 0.5f), P(24.0f), v2e::U(tok::kT2));
            Text(ndl, ImVec2(mn.x + P(48.0f), mn.y + (ih - lineH) * 0.5f), sel ? tok::kT1 : tok::kT2, c.label.c_str(), sel);
            float rx = mx.x - P(12.0f);
            const std::string cnt = std::to_string(count);
            if (count > 0)
            {
                ui::PushMono();
                const float cw = ImGui::CalcTextSize(cnt.c_str()).x;
                ndl->AddText(ImVec2(rx - cw, mn.y + (ih - ImGui::GetTextLineHeight()) * 0.5f), v2e::U(tok::kT3), cnt.c_str());
                ui::PopMono();
                rx -= cw + P(10.0f);
            }
            if (chg > 0)
            {
                const std::string cs = std::to_string(chg);
                const float r = P(11.0f);
                paint::Circle(ndl, rx - r, mn.y + ih * 0.5f, r, v2e::U(tok::kT1));
                ui::PushMono();
                const float tw = ImGui::CalcTextSize(cs.c_str()).x;
                ndl->AddText(ImVec2(rx - r - tw * 0.5f, mn.y + (ih - ImGui::GetTextLineHeight()) * 0.5f), v2e::U(tok::kPrimaryFg), cs.c_str());
                ui::PopMono();
            }
            ImGui::SetCursorScreenPos(ImVec2(ip.x, ip.y + ih + P(2.0f)));
            ImGui::Dummy(ImVec2(1, 0));
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // ---- 中: 項目 ----
    const float centerX = o.x + navW, centerW = w - navW - (hasRight ? rightW : 0.0f);
    ImGui::SetCursorScreenPos(ImVec2(centerX, bodyMn.y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4());
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(P(34.0f), P(20.0f)));
    ImGui::BeginChild("##setbody", ImVec2(centerW, bodyMx.y - bodyMn.y), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    {
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const float cw = ImGui::GetContentRegionAvail().x;
        std::string lastCat, lastGroup;
        int shown = 0;
        for (size_t i = 0; i < items.size(); ++i)
        {
            Item& it = items[i];
            const bool inCat = query.empty() ? (it.cat == curCat) : true;
            if (!inCat || !visible(it)) continue;
            if (!query.empty() && it.kind == Kind::Info) continue;
            if (it.cat != lastCat)
            {
                lastCat = it.cat;
                lastGroup.clear();
                const Cat* cc = nullptr;
                for (const Cat& c : cats) if (c.id == it.cat) cc = &c;
                if (cc)
                {
                    const ImVec2 hp = ImGui::GetCursorScreenPos();
                    ui::type::Push(ui::type::Role::H1);
                    cdl->AddText(hp, v2e::U(tok::kT1), cc->label.c_str());
                    ImGui::Dummy(ImVec2(1, ImGui::GetTextLineHeight() + P(10.0f)));
                    ui::type::Pop();
                }
            }
            if (it.kind != Kind::Block && it.group != lastGroup)
            {
                lastGroup = it.group;
                int n = 0;
                for (const Item& x : items) if (x.cat == it.cat && x.group == it.group && x.kind != Kind::Block && x.kind != Kind::Info && visible(x)) ++n;
                const ImVec2 gp = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(1, P(10.0f)));
                Text(cdl, ImVec2(gp.x, gp.y + P(10.0f)), tok::kT1, it.group.c_str(), true);
                const float gw = TextW(it.group.c_str(), true);
                ui::PushMono();
                cdl->AddText(ImVec2(gp.x + gw + P(10.0f), gp.y + P(10.0f)), v2e::U(tok::kT3), std::to_string(n).c_str());
                ui::PopMono();
                ImGui::Dummy(ImVec2(1, lineH + P(8.0f)));
                paint::HLine(cdl, gp.x, gp.x + cw, std::floor(ImGui::GetCursorScreenPos().y), v2e::U(tok::kLineHair));
            }
            if (it.kind == Kind::Block)
            {
                ImGui::PushID(static_cast<int>(i));
                ImGui::SetNextItemWidth(cw);
                it.draw(cw);
                ImGui::PopID();
            }
            else DrawRow(cdl, it, static_cast<int>(i), cw);
            ++shown;
        }
        if (shown == 0)
        {
            ImGui::Dummy(ImVec2(1, P(40.0f)));
            ImGui::TextColored(v2e::v2::V4(tok::kT3), "\xe4\xb8\x80\xe8\x87\xb4\xe3\x81\x99\xe3\x82\x8b\xe8\xa8\xad\xe5\xae\x9a\xe3\x81\x8c\xe3\x81\x82\xe3\x82\x8a\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\xe3\x80\x82");
        }
        ImGui::Dummy(ImVec2(1, P(24.0f)));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // ---- 右: 変更した設定 ----
    if (hasRight)
    {
        ImGui::SetCursorScreenPos(ImVec2(o.x + w - rightW, bodyMn.y));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4());
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(P(24.0f), P(20.0f)));
        ImGui::BeginChild("##setright", ImVec2(rightW, bodyMx.y - bodyMn.y), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar();
        {
            ImDrawList* rdl = ImGui::GetWindowDrawList();
            const float rw = ImGui::GetContentRegionAvail().x;
            ImVec2 hp = ImGui::GetCursorScreenPos();
            Text(rdl, hp, tok::kT1, "\xe5\xa4\x89\xe6\x9b\xb4\xe3\x81\x97\xe3\x81\x9f\xe8\xa8\xad\xe5\xae\x9a", true);
            const float hw = TextW("\xe5\xa4\x89\xe6\x9b\xb4\xe3\x81\x97\xe3\x81\x9f\xe8\xa8\xad\xe5\xae\x9a", true);
            ui::PushMono();
            rdl->AddText(ImVec2(hp.x + hw + P(10.0f), hp.y), v2e::U(tok::kT3), std::to_string(changedTotal).c_str());
            ui::PopMono();
            ImGui::Dummy(ImVec2(1, lineH + P(14.0f)));
            if (changedTotal == 0)
            {
                ImGui::TextColored(v2e::v2::V4(tok::kT3), "\xe5\xa4\x89\xe3\x81\x88\xe3\x81\x9f\xe9\xa0\x85\xe7\x9b\xae\xe3\x81\x8c\xe3\x81\x93\xe3\x81\x93\xe3\x81\xab\xe5\x87\xba\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82");
            }
            int n = 0;
            for (Item& it : items)
            {
                if (!it.Changed()) continue;
                ImGui::PushID(n++);
                const ImVec2 rp = ImGui::GetCursorScreenPos();
                const float rowH = P(54.0f);
                Text(rdl, ImVec2(rp.x, rp.y + P(6.0f)), tok::kT1, it.label.c_str(), true);
                const std::string ch = it.def ? (it.def() + "  \xe2\x86\x92  " + (it.cur ? it.cur() : std::string())) : std::string();
                rdl->AddText(ImVec2(rp.x, rp.y + P(6.0f) + lineH + P(2.0f)), v2e::U(tok::kT3), ch.c_str());
                ImGui::SetCursorScreenPos(ImVec2(rp.x + rw - P(30.0f), rp.y + (rowH - P(28.0f)) * 0.5f));
                if (v2e::IconBtn("rst", ICON_REFRESH, "\xe6\x97\xa2\xe5\xae\x9a\xe3\x81\xab\xe6\x88\xbb\xe3\x81\x99", v2e::BtnStyle::Ghost, 28.0f) && it.reset) it.reset();
                paint::HLine(rdl, rp.x, rp.x + rw, std::floor(rp.y + rowH), v2e::U(tok::kLineHair));
                ImGui::SetCursorScreenPos(ImVec2(rp.x, rp.y + rowH));
                ImGui::Dummy(ImVec2(rw, 0));
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // ---- フッタ ----
    {
        const float fy = bodyMx.y;
        v2e::DrawIconId(dl, "info", ImVec2(o.x + P(30.0f), fy + footH * 0.5f), v2e::U(tok::kT3), P(16.0f));
        Text(dl, ImVec2(o.x + P(48.0f), fy + (footH - lineH) * 0.5f), tok::kT3,
             "\xe5\xa4\x89\xe6\x9b\xb4\xe3\x81\xaf\xe3\x81\x99\xe3\x81\x90\xe3\x81\xab\xe5\x8f\x8d\xe6\x98\xa0\xe3\x81\x95\xe3\x82\x8c\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82\xe3\x80\x8c\xe6\x97\xa2\xe5\xae\x9a\xe3\x81\xab\xe6\x88\xbb\xe3\x81\x99\xe3\x80\x8d\xe3\x81\xa7\xe9\xa0\x85\xe7\x9b\xae\xe3\x81\x94\xe3\x81\xa8\xe3\x81\xab\xe6\x88\xbb\xe3\x81\x9b\xe3\x81\xbe\xe3\x81\x99\xe3\x80\x82");
        const float bh = P(40.0f), bw1 = P(150.0f), bw2 = P(96.0f);
        ImGui::SetCursorScreenPos(ImVec2(o.x + w - P(24.0f) - bw2, fy + (footH - bh) * 0.5f));
        if (ui::PrimaryButton("\xe9\x96\x89\xe3\x81\x98\xe3\x82\x8b", ImVec2(bw2, bh))) ctx.showEngineSettings = false;
        ImGui::SetCursorScreenPos(ImVec2(o.x + w - P(24.0f) - bw2 - P(10.0f) - bw1, fy + (footH - bh) * 0.5f));
        if (ui::v2::Button("\xe3\x81\x99\xe3\x81\xb9\xe3\x81\xa6\xe6\x97\xa2\xe5\xae\x9a\xe3\x81\xab\xe6\x88\xbb\xe3\x81\x99", ImVec2(bw1, bh)))
            for (Item& it : items) if (it.Changed() && it.reset) it.reset();
    }

    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        ctx.showEngineSettings = false;

    ImGui::End();
}

} // namespace dx12e::settingsv2
