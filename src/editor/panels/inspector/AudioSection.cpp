// インスペクターの節: AudioReverbZone（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/AudioReverbZone.h"
#include "editor/UiTokens.h"

namespace dx12e
{

// AudioReverbZone（リバーブ域）
void InspectorPanel::SecAudioReverbZone(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<AudioReverbZone>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entAudio : 0, "Audio Reverb Zone");
        bool removed = ComponentRemoveMenu<AudioReverbZone>(reg, ctx, ctx.selectedEntity, "AudioReverbZone");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_reverbZoneEdit);
            auto& z = reg.get<AudioReverbZone>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("AudioReverbZone"))
            {
                changed |= pg::Checkbox("有効 Enabled", &z.enabled);
                // プリセットは audio::ReverbPresetTable の名前（シーン JSON にも名前で入る）
                std::size_t presetCount = 0;
                const audio::ReverbPreset* presets = audio::ReverbPresetTable(presetCount);
                int cur = -1;
                std::vector<const char*> labels;
                std::vector<std::string> labelStore;
                labelStore.reserve(presetCount);
                for (std::size_t i = 0; i < presetCount; ++i)
                {
                    labelStore.push_back(std::string(presets[i].label) + " (" + presets[i].name + ")");
                    if (z.preset == presets[i].name) cur = static_cast<int>(i);
                }
                for (const auto& s : labelStore) labels.push_back(s.c_str());
                if (cur < 0)
                    ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnA),
                                       "未知のプリセット '%s'（汎用で鳴ります）", z.preset.c_str());
                int sel = (cur < 0) ? 0 : cur;
                if (pg::Combo("プリセット Preset", &sel, labels.data(), static_cast<int>(labels.size()),
                              "部屋・廊下・洞窟などの響きの性格。量は下の Wet で決める"))
                { z.preset = presets[sel].name; changed = true; }
                changed |= pg::SliderFloat("響きの量 Wet", &z.wet, 0.0f, 1.0f, "%.2f", &active);
                static const char* kShapes[] = {"箱 Box", "球 Sphere"};
                changed |= pg::Combo("形 Shape", &z.shape, kShapes, 2);
                if (z.shape == 1)
                    changed |= pg::Float("半径 Radius", &z.radius, 0.05f, 0.1f, 1000.0f, "%.2f", &active);
                else
                    changed |= pg::Float3("半径 Half Extents", &z.halfExtents.x, 0.05f, 0.05f, 1000.0f,
                                          "%.2f", &active, "ローカル単位（エンティティのスケールが掛かる）");
                changed |= pg::Float("境界のぼかし Fade", &z.fadeDistance, 0.05f, 0.0f, 100.0f, "%.2f",
                                     &active, "形の外側この幅で響きが 0 まで下がる（0 = くっきり切り替え）");
                changed |= pg::Int("優先度 Priority", &z.priority, 1.0f, -100, 100, &active,
                                   "重なったら大きい方が内側として勝つ（洞窟 0 の中の小部屋 1 など）");
                pg::End();
            }
            ImGui::TextDisabled("Play 中にリスナーが入ると響きが切り替わります（audio_state で確認）");
            EndEdit(reg, ctx, ctx.selectedEntity, m_reverbZoneEdit, changed, active, "AudioReverbZone");
        }
    }
}
INSPECTOR_LEGACY_DRAW(AudioReverbZone)

} // namespace dx12e
