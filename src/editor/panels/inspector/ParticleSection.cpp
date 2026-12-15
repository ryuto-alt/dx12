// インスペクターの節: ParticleEmitter, TrailRenderer（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/TrailRenderer.h"
#include "ecs/components/Trigger.h"

namespace dx12e
{

// ParticleEmitter（配置できるエフェクト部品）
void InspectorPanel::SecParticleEmitter(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<ParticleEmitter>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Particle Emitter");
        bool removed = ComponentRemoveMenu<ParticleEmitter>(reg, ctx, ctx.selectedEntity, "Particle Emitter");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_emitterEdit);
            auto& emitter = reg.get<ParticleEmitter>(ctx.selectedEntity);
            // レイヤーが 0 枚だと何も出ないので、最低 1 枚は必ず用意する。
            if (emitter.layers.empty()) emitter.layers.emplace_back();
            bool changed = false, active = false;
            const char* kinds[] = { "Glow", "Fire", "Smoke", "Spark", "Magic", "Electric", "Ring", "Star" };
            const char* blends[] = { "加算 Additive", "アルファ Alpha" };
            // ── レイヤーの追加/削除 ──
            // 1 つのオブジェクトに炎+煙+火の粉、のように重ねられる。
            if (ImGui::SmallButton("＋ レイヤーを追加"))
            {
                emitter.layers.emplace_back();
                emitter.layers.back().name = "Layer " + std::to_string(emitter.layers.size());
                changed = true;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%d 枚", static_cast<int>(emitter.layers.size()));
            ImGui::SameLine();
            if (ImGui::SmallButton("▶ 再生"))
                ParticleOneShot::Retrigger(emitter);   // ランタイム状態のみ。データは変えない（Undo 対象外）
            ImGui::SetItemTooltip("ワンショットを先頭から再生し直します（ループのレイヤーは変化なし）");

            int layerToRemove = -1;
            for (size_t li = 0; li < emitter.layers.size(); ++li)
            {
            ParticleLayer& pe = emitter.layers[li];
            ImGui::PushID(static_cast<int>(li));

            // レイヤーの見出し。名前が空なら "Layer N"（Trigger からもこの名前で指せる）。
            const std::string layerLabel =
                pe.name.empty() ? ("Layer " + std::to_string(li + 1)) : pe.name;
            const bool layerOpen =
                (emitter.layers.size() == 1)
                    ? true   // 1 枚だけのときは折りたたまない（従来と同じ見た目）
                    : ui::CollapsingHeader((layerLabel + "###peLayer").c_str(),
                                              ImGuiTreeNodeFlags_DefaultOpen);
            if (emitter.layers.size() > 1)
            {
                ImGui::SameLine(ImGui::GetContentRegionAvail().x - ui::Px(20.0f));
                if (ImGui::SmallButton("×")) layerToRemove = static_cast<int>(li);
            }
            if (!layerOpen) { ImGui::PopID(); continue; }

            if (emitter.layers.size() > 1)
            {
                char nameBuf[64] = {};
                std::snprintf(nameBuf, sizeof(nameBuf), "%s", pe.name.c_str());
                if (ui::InputText("名前##peLayerName", nameBuf, sizeof(nameBuf)))
                {
                    pe.name = nameBuf;
                    changed = true;
                }
                ImGui::SetItemTooltip(
                    "Trigger の PlayEffect / StopEffect の str にこの名前を書くと、\n"
                    "このレイヤーだけを鳴らす/止められます（空なら全レイヤーが対象）");
                if (pg::Begin("ParticleLayerOffset"))
                {
                    changed |= pg::Float3("位置ずらし Offset", &pe.offset.x, 0.01f, 0.0f, 0.0f,
                                          "%.2f", &active,
                                          "エンティティ原点からのローカルオフセット。\n"
                                          "松明の炎は先端、煙はその少し上、のように分けられます");
                }
                pg::End();
            }

            if (pg::Begin("ParticleEmitter"))
            {
                changed |= pg::Combo("見た目 Kind", &pe.kind, kinds, IM_ARRAYSIZE(kinds));
                changed |= pg::Combo("合成 Blend", &pe.blend, blends, IM_ARRAYSIZE(blends));
                {
                    const char* orients[] = { "ビルボード(カメラ正対)", "水平(地面向き)", "垂直(+Z正対)" };
                    changed |= pg::Combo("向き Orient", &pe.orient, orients, IM_ARRAYSIZE(orients),
                        "粒子クアッドの向き。ビルボード=常にカメラを向く(従来)。\n"
                        "水平=XZ平面(リング/衝撃波/魔法陣)。垂直=XY平面固定。\n"
                        "stretch>0 の速度ストレッチ時と GPUパーティクルでは無効");
                }
                {
                    // ★static バッファ + 確定時コミットだった。バッファが全エンティティで
                    //   共有なので、パスを打ってから Enter を押さずにヒエラルキーで別の
                    //   エンティティをクリックすると（Hierarchy が Inspector より前に走る）、
                    //   入力が捨てられるか **選び直した方の放出器へ書き込まれる**。
                    //   Sprite2D 側と同じ「ローカルバッファ + 打鍵ごとにコミット」に揃える。
                    char texBuf[260] = {};
                    const size_t tn = pe.texturePath.copy(texBuf, sizeof(texBuf) - 1);
                    texBuf[tn] = '\0';
                    pg::Label("テクスチャ", "assetsからの相対パス。空=プロシージャル質感");
                    if (ui::InputTextWithHint("##peTex", "空=プロシージャル質感", texBuf, sizeof(texBuf)))
                    { pe.texturePath = texBuf; changed = true; }
                }
                // ★無効になるのは GpuParticleSystem::EmitRequest に無いものが全部。
                //   ここを増やしたら EmitRequest と突き合わせて更新すること。
                //   ツールチップだけだとホバーしないと読まれないので、本文にも出す
                //   （「設定したのに変わらない」で悩ませないため）。
                changed |= pg::Checkbox("GPUパーティクル", &pe.gpu,
                    "compute シムで最大 131072 粒子（加算専用・大量粒子向け）。\n"
                    "CPU 専用の項目は無効: 中間色 / 中間サイズ / 乱流の細かさ / 画面歪み /\n"
                    "ライト放出 / 明滅 / テクスチャ / 向き / 合成（加算固定）");
                if (pe.gpu)
                    WarnRow("GPU では無効: 中間色・中間サイズ・乱流の細かさ・画面歪み・"
                            "ライト放出・明滅・テクスチャ・向き（合成は加算固定）");
                changed |= pg::Float("放出レート Rate(/s)", &pe.rate, 0.5f, 0.0f, pe.gpu ? 100000.0f : 500.0f, "%.1f", &active);
                changed |= pg::Checkbox("Play開始で放出", &pe.playOnStart);
                changed |= pg::Checkbox("ループ Looping", &pe.looping);
                if (!pe.looping)
                    changed |= pg::Float("継続秒 Duration", &pe.duration, 0.05f, 0.0f, 60.0f, "%.2f", &active);

                pg::Group("見た目");
                changed |= pg::Color3("開始色 Color", &pe.color.x);
                changed |= pg::Checkbox("中間色を使う", &pe.hasColorMid);
                if (pe.hasColorMid)
                    changed |= pg::Color3("中間色 ColorMid", &pe.colorMid.x);
                changed |= pg::Color3("終了色 ColorEnd", &pe.colorEnd.x);
                changed |= pg::Float("輝度 Intensity", &pe.intensity, 0.05f, 0.0f, 30.0f, "%.2f", &active);
                changed |= pg::Float("サイズ Size", &pe.size, 0.01f, 0.0f, 10.0f, "%.3f", &active);
                changed |= pg::Float("中間サイズ SizeMid", &pe.sizeMid, 0.01f, -1.0f, 10.0f, "%.3f", &active,
                    "-1で無効。0以上で 開始→中間→終了 の3キーサイズカーブ");
                changed |= pg::Float("終了サイズ SizeEnd", &pe.sizeEnd, 0.01f, 0.0f, 10.0f, "%.3f", &active);
                changed |= pg::Float("寿命 Life(s)", &pe.life, 0.01f, 0.01f, 30.0f, "%.2f", &active);
                changed |= pg::SliderFloat("寿命ばらつき", &pe.lifeVar, 0.0f, 1.0f, "%.2f", &active);

                pg::Group("動き");
                changed |= pg::Float3("方向 Dir", &pe.dir.x, 0.01f, 0, 0, "%.2f", &active);
                changed |= pg::SliderFloat("拡がり Spread", &pe.spread, 0.0f, 1.0f, "%.2f", &active);
                changed |= pg::Float("速度 Speed", &pe.speed, 0.02f, 0.0f, 50.0f, "%.2f", &active);
                changed |= pg::SliderFloat("速度ばらつき", &pe.speedVar, 0.0f, 1.0f, "%.2f", &active);
                changed |= pg::Float("重力 Gravity", &pe.gravity, 0.02f, -50.0f, 50.0f, "%.2f", &active);
                changed |= pg::Float("抵抗 Drag", &pe.drag, 0.02f, 0.0f, 10.0f, "%.2f", &active);
                changed |= pg::Float("上向き Up", &pe.up, 0.02f, 0.0f, 10.0f, "%.2f", &active);
                changed |= pg::Float("ストレッチ Stretch", &pe.stretch, 0.02f, 0.0f, 10.0f, "%.2f", &active);
                changed |= pg::Float("乱流 Turbulence", &pe.turbStrength, 0.01f, 0.0f, 10.0f, "%.2f", &active,
                    ">0 でカールノイズによる有機的な揺らぎ（煙/炎向け）");
                if (pe.turbStrength > 0.0f)
                    changed |= pg::Float("乱流の細かさ", &pe.turbFreq, 0.01f, 0.01f, 10.0f, "%.2f", &active);

                pg::Group("特殊効果");
                changed |= pg::SliderFloat("画面歪み Distort", &pe.distort, 0.0f, 3.0f, "%.2f", &active,
                    ">0 で色でなく画面の歪みを描く（熱ゆらぎ。Kind=Ring で衝撃波）");
                changed |= pg::Checkbox("ライト放出 Light", &pe.light,
                    "明るい粒子の上位数個が実ポイントライトになり周囲を照らす（炎/魔法）");
                if (pe.light)
                    changed |= pg::Float("光の距離 Range", &pe.lightRange, 0.05f, 0.1f, 50.0f, "%.2f", &active);
                changed |= pg::SliderFloat("明滅 Flicker", &pe.flicker, 0.0f, 1.0f, "%.2f", &active);
                if (pe.flicker > 0.0f)
                    changed |= pg::Float("明滅の速さ", &pe.flickerFreq, 0.2f, 0.1f, 60.0f, "%.1f", &active);
                pg::End();
            }
            ImGui::PopID();
            }   // レイヤーループ

            // 削除は走査の外で行う（ループ中に vector を縮めると参照が壊れる）。
            // 最後の 1 枚は消せない: 0 枚のエミッタは「付いているのに何も出ない」
            // という分かりにくい状態になるため。丸ごと消すならコンポーネントごと削除する。
            if (layerToRemove >= 0 && emitter.layers.size() > 1)
            {
                emitter.layers.erase(emitter.layers.begin() + layerToRemove);
                changed = true;
            }
            ImGui::TextDisabled("エディタでもプレビュー表示されます。詳細な作成は ツール > パーティクルエディタ が便利です");
            EndEdit(reg, ctx, ctx.selectedEntity, m_emitterEdit, changed, active, "Particle Emitter");
        }
    }
}
INSPECTOR_LEGACY_DRAW(ParticleEmitter)

// TrailRenderer（軌跡リボン: 剣の残像/弾道/魔法の尾）
void InspectorPanel::SecTrailRenderer(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<TrailRenderer>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Trail Renderer");
        bool removed = ComponentRemoveMenu<TrailRenderer>(reg, ctx, ctx.selectedEntity, "Trail Renderer");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_trailEdit);
            auto& tr = reg.get<TrailRenderer>(ctx.selectedEntity);
            bool changed = false, active = false;
            const char* tblends[] = { "加算 Additive", "アルファ Alpha" };
            if (pg::Begin("TrailRenderer"))
            {
                changed |= pg::Checkbox("記録中 Emitting", &tr.emitting);
                changed |= pg::Float("幅 Width", &tr.width, 0.01f, 0.01f, 10.0f, "%.3f", &active);
                changed |= pg::Float("寿命 Life(s)", &tr.life, 0.02f, 0.05f, 10.0f, "%.2f", &active);
                changed |= pg::Color3("先頭色 Color", &tr.color.x);
                changed |= pg::Color3("尾の色 ColorEnd", &tr.colorEnd.x);
                changed |= pg::Float("輝度 Intensity", &tr.intensity, 0.05f, 0.0f, 30.0f, "%.2f", &active);
                changed |= pg::Combo("合成 Blend", &tr.blend, tblends, IM_ARRAYSIZE(tblends));
                changed |= pg::Float("最小移動 MinDist", &tr.minDist, 0.005f, 0.001f, 2.0f, "%.3f", &active);
                pg::End();
            }
            ImGui::TextDisabled("エンティティを動かすと軌跡の帯が出ます（エディタでもプレビュー）");
            EndEdit(reg, ctx, ctx.selectedEntity, m_trailEdit, changed, active, "Trail Renderer");
        }
    }
}
INSPECTOR_LEGACY_DRAW(TrailRenderer)

} // namespace dx12e
