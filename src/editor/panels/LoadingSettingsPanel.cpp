#include "editor/panels/LoadingSettingsPanel.h"
#include "editor/UiWidgets.h"

#include <imgui.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "core/AtomicFile.h"
#include "editor/EditorTheme.h"

namespace dx12e::editor
{
namespace
{
using namespace dx12e::loading;

constexpr const char* kStyleLabels[] = {"ゲージ", "キーアート", "ミニマル", "カスタム"};

bool ColorEdit(const char* label, uint32_t& rgb)
{
    float c[3] = {static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f, static_cast<float>(rgb & 0xFF) / 255.0f};
    if (!ImGui::ColorEdit3(label, c, ImGuiColorEditFlags_NoInputs)) return false;
    auto u8 = [](float v) { return static_cast<uint32_t>(v < 0.0f ? 0.0f : (v > 1.0f ? 255.0f : v * 255.0f + 0.5f)); };
    rgb = (u8(c[0]) << 16) | (u8(c[1]) << 8) | u8(c[2]);
    return true;
}

// 複数行の文字列リスト（画像・ヒント）。変更があれば true
bool StringList(const char* id, std::vector<std::string>& list, const char* addLabel)
{
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < list.size(); ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        char buf[512];
        std::snprintf(buf, sizeof(buf), "%s", list[i].c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - theme::Px(36.0f));
        if (ImGui::InputText(id, buf, sizeof(buf))) { list[i] = buf; changed = true; }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) { list.erase(list.begin() + remove); changed = true; }
    if (ImGui::SmallButton(addLabel)) { list.emplace_back(); changed = true; }
    return changed;
}

// 遷移のコンボ（-1 = プロジェクトの既定）
bool TransitionCombo(const char* label, int& kind)
{
    bool changed = false;
    const char* cur = kind < 0 ? "既定" : TransitionKindName(kind);
    if (ImGui::BeginCombo(label, cur))
    {
        if (ImGui::Selectable("既定", kind < 0)) { kind = -1; changed = true; }
        for (int i = 0; i < kTransitionKindCount; ++i)
            if (ImGui::Selectable(TransitionKindName(i), kind == i)) { kind = i; changed = true; }
        ImGui::EndCombo();
    }
    return changed;
}
} // namespace

void LoadingSettingsPanel::Load(const std::string& assetsDir)
{
    m_assetsDir = assetsDir;
    m_cfg = LoadingConfig{};
    m_msg.clear();
    m_loaded = true;
    const std::filesystem::path p = std::filesystem::path(assetsDir) / "loading.json";
    std::error_code ec;
    if (!std::filesystem::exists(p, ec)) return;
    std::ifstream f(p, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    ParseResult r = ParseLoadingJson(text);
    if (!r.Ok()) { m_msg = "loading.json を読めません: " + r.errors.front(); return; }
    m_cfg = std::move(r.config);
    if (!r.warnings.empty()) m_msg = r.warnings.front();
}

bool LoadingSettingsPanel::Save()
{
    std::vector<std::string> warnings, errors;
    ClampAndValidate(m_cfg, warnings, errors);
    if (!errors.empty()) { m_msg = "保存できません: " + errors.front(); return false; }
    const auto res = atomicfile::WriteFile(std::filesystem::path(m_assetsDir) / "loading.json", SerializeLoadingJson(m_cfg));
    if (!res) { m_msg = "保存できません: " + res.error; return false; }
    m_msg = warnings.empty() ? "保存しました" : warnings.front();
    return true;
}

bool LoadingSettingsPanel::Draw()
{
    if (!m_loaded) return false;
    if (!ImGui::CollapsingHeader("ロード画面")) return false;
    bool changed = false;
    ImGui::PushID("loading_settings");

    int style = static_cast<int>(m_cfg.style);
    ImGui::SetNextItemWidth(theme::Px(220.0f));
    if (ImGui::Combo("種類", &style, kStyleLabels, 4)) { m_cfg.style = static_cast<LoadingStyle>(style); changed = true; }

    char cap[256];
    std::snprintf(cap, sizeof(cap), "%s", m_cfg.caption.c_str());
    ImGui::SetNextItemWidth(theme::Px(320.0f));
    if (ImGui::InputText("文言", cap, sizeof(cap))) { m_cfg.caption = cap; changed = true; }

    bool accent = m_cfg.hasAccent;
    if (ImGui::Checkbox("アクセント色を指定", &accent)) { m_cfg.hasAccent = accent; changed = true; }
    if (m_cfg.hasAccent) { ImGui::SameLine(); changed |= ColorEdit("##accent", m_cfg.accentRgb); }
    if (m_cfg.style == LoadingStyle::Minimal || m_cfg.style == LoadingStyle::Custom)
    {
        changed |= ColorEdit("地色", m_cfg.backgroundRgb);
    }

    if (m_cfg.style == LoadingStyle::KeyArt || m_cfg.style == LoadingStyle::Custom)
    {
        ImGui::TextUnformatted("背景画像（複数ならロードごとにランダム）");
        changed |= StringList("##img", m_cfg.images, "+ 画像");
    }
    ImGui::TextUnformatted("ヒント");
    changed |= StringList("##tip", m_cfg.tips, "+ ヒント");

    ImGui::SetNextItemWidth(theme::Px(180.0f));
    changed |= TransitionCombo("閉じる遷移", m_cfg.closeTransition);
    ImGui::SetNextItemWidth(theme::Px(180.0f));
    changed |= TransitionCombo("開く遷移", m_cfg.openTransition);
    ImGui::SetNextItemWidth(theme::Px(120.0f));
    changed |= ImGui::InputInt("閉じる時間 ms（0 = 既定）", &m_cfg.closeMs, 50, 200);
    ImGui::SetNextItemWidth(theme::Px(120.0f));
    changed |= ImGui::InputInt("開く時間 ms（0 = 既定）", &m_cfg.openMs, 50, 200);
    ImGui::SetNextItemWidth(theme::Px(120.0f));
    changed |= ImGui::InputInt("最短表示 ms", &m_cfg.minShowMs, 100, 500);
    ImGui::SetNextItemWidth(theme::Px(120.0f));
    changed |= ImGui::InputInt("この時間未満なら出さない ms", &m_cfg.skipBelowMs, 10, 50);
    if (m_cfg.style == LoadingStyle::Custom)
        ImGui::TextDisabled("カスタムの画像・文字・ゲージ（キーフレーム）は assets/loading.json を直接編集します。");

    if (ui::v2::Button("プレビュー")) m_previewRequested = true;
    if (!m_msg.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", m_msg.c_str()); }
    ImGui::PopID();

    bool saved = false;
    if (changed) saved = Save();
    return saved;
}

} // namespace dx12e::editor
