// インスペクターの節: MeshRenderer, VirtualGeometry, DecalComponent, ReflectionProbe（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/ReflectionProbe.h"
#include "ecs/components/VirtualGeometry.h"

namespace dx12e
{

// MeshRenderer
void InspectorPanel::SecMeshRenderer(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<MeshRenderer>(reg, ctx))
    {
        if (IconHeader(ic, ic ? ic->entMesh : 0, "MeshRenderer"))
        {
            auto& r = reg.get<MeshRenderer>(ctx.selectedEntity);
            if (pg::Begin("MeshRenderer"))
            {
                pg::Text("Meshes",    "%d", static_cast<int>(r.meshes.size()));
                pg::Text("Materials", "%d", static_cast<int>(r.materials.size()));
                pg::End();
            }

            // ── モデル差し替え ──
            // 現在のモデルパス表示 + assets 内モデル一覧コンボ + アセットブラウザからの
            // D&D 受け。選択/ドロップは pendingModelSwaps に積み、フレーム境界で
            // SwapEntityModel が全コンポーネント・親子関係を維持したまま差し替える。
            {
                namespace fs = std::filesystem;

                // 現在パスを assets 相対で表示（プリミティブはマーカー名のまま）
                std::string cur = r.modelPath;
                {
                    std::string abs = fs::path(cur).lexically_normal().string();
                    std::string base = fs::path(m_assetsDir).lexically_normal().string();
                    std::replace(abs.begin(), abs.end(), '\\', '/');
                    std::replace(base.begin(), base.end(), '\\', '/');
                    if (abs.rfind(base, 0) == 0) cur = abs.substr(base.size());
                }

                if (pg::Begin("ModelSwap"))
                {
                    pg::Label("モデル Model");
                    if (ui::BeginCombo("##swapModel", cur.empty() ? "(none)" : cur.c_str()))
                    {
                        std::vector<std::string> options;
                        std::error_code ec;
                        fs::path root(m_assetsDir);
                        if (fs::exists(root, ec))
                        {
                            fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
                            fs::recursive_directory_iterator end;
                            for (; !ec && it != end; it.increment(ec))
                            {
                                std::error_code fec;
                                if (!it->is_regular_file(fec) || fec) continue;
                                std::string ext = it->path().extension().string();
                                for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                                if (AssetBrowserPanel::ClassifyExtension(ext) != AssetBrowserPanel::AssetType::Model)
                                    continue;
                                fs::path rel = fs::relative(it->path(), root, fec);
                                if (fec) continue;
                                options.push_back(rel.generic_string());
                            }
                        }
                        std::sort(options.begin(), options.end());
                        for (const auto& opt : options)
                        {
                            if (ImGui::Selectable(opt.c_str(), opt == cur) && opt != cur)
                                ctx.pendingModelSwaps.push_back(
                                    {ctx.selectedEntity, m_assetsDir + opt});
                        }
                        ImGui::EndCombo();
                    }
                    // アセットブラウザからモデルファイルを直接ドロップして差し替え
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (const ImGuiPayload* payload =
                                ImGui::AcceptDragDropPayload(AssetBrowserPanel::kDragDropPayloadType))
                        {
                            const char* droppedPath = static_cast<const char*>(payload->Data);
                            std::string ext = fs::path(droppedPath).extension().string();
                            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                            if (AssetBrowserPanel::ClassifyExtension(ext) == AssetBrowserPanel::AssetType::Model)
                                ctx.pendingModelSwaps.push_back(
                                    {ctx.selectedEntity, std::string(droppedPath)});
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup))
                        ImGui::SetTooltip("クリックで assets 内のモデル一覧から選択\n"
                                          "アセットブラウザからモデルをドロップしても差し替え可能\n"
                                          "Transform・スクリプト・物理などは維持されます");
                    pg::End();
                }
            }
        }
    }
}
INSPECTOR_LEGACY_DRAW(MeshRenderer)

// VirtualGeometry（仮想ジオメトリ = .vgeo）
void InspectorPanel::SecVirtualGeometry(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<VirtualGeometry>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Virtual Geometry");
        bool removed = ComponentRemoveMenu<VirtualGeometry>(reg, ctx, ctx.selectedEntity, "VirtualGeometry");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_virtualGeometryEdit);
            auto& v = reg.get<VirtualGeometry>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("VirtualGeometry"))
            {
                changed |= pg::Checkbox("有効 Enabled", &v.enabled,
                                        "OFF にするとこのエンティティだけ VG から外れ、プロキシのまま描かれる");
                changed |= pg::InputTextStr(".vgeo パス", v.vgeoPath, &active,
                                            "assets 相対 or 絶対。空なら MeshRenderer のモデルパスを使う");
                pg::End();
            }
            if (const char* why = dx12e::vg::VgIneligibleReason(reg, ctx.selectedEntity)) WarnText("%s", why);   // P4: 対象外の材質・設定
            ImGui::TextDisabled("ON/OFF と LOD しきい値はシーン設定 virtualGeometry（MCP: vg_stats で統計）");
            EndEdit(reg, ctx, ctx.selectedEntity, m_virtualGeometryEdit, changed, active, "VirtualGeometry");
        }
    }
}
INSPECTOR_LEGACY_DRAW(VirtualGeometry)

// Decal（投影デカール: 弾痕/血/汚れ/水たまり）
void InspectorPanel::SecDecalComponent(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<DecalComponent>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Decal");
        bool removed = ComponentRemoveMenu<DecalComponent>(reg, ctx, ctx.selectedEntity, "Decal");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_decalEdit);
            auto& dc = reg.get<DecalComponent>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("Decal"))
            {
                pg::Group("アトラス");
                changed |= pg::Float4("カラー矩形 UV", &dc.atlasUV.x, 0.005f, 0.0f, 1.0f, "%.4f", &active,
                    "シーン設定のデカールアトラスの中の (u0, v0, 幅, 高さ)。既定は全面");
                changed |= pg::Float4("法線矩形 UV", &dc.atlasUVNormal.x, 0.005f, 0.0f, 1.0f, "%.4f", &active,
                    "同アトラス内の法線マップ領域。高さ(4番目)を 0 にすると法線ブレンド無し");

                pg::Group("見た目");
                changed |= pg::Color3("色 Tint", &dc.tint.x);
                changed |= pg::SliderFloat("不透明度 Opacity", &dc.opacity, 0.0f, 1.0f, "%.2f", &active);
                changed |= pg::Color3("自己発光 Emissive", &dc.emissive.x);
                changed |= pg::SliderFloat("法線の強さ", &dc.normalStrength, 0.0f, 2.0f, "%.2f", &active);
                changed |= pg::Float("粗さ上書き Roughness", &dc.roughness, 0.01f, -1.0f, 1.0f, "%.2f", &active,
                    "-1 で「変更しない」。0..1 で受け面のラフネスを上書きする（濡れた床など）");
                changed |= pg::Float("金属度上書き Metallic", &dc.metallic, 0.01f, -1.0f, 1.0f, "%.2f", &active,
                    "-1 で「変更しない」");

                pg::Group("投影");
                changed |= pg::SliderFloat("角度フェード(度)", &dc.angleFadeDeg, 0.0f, 89.0f, "%.0f", &active);
                changed |= pg::SliderFloat("縁フェード", &dc.fadeEdge, 0.001f, 0.5f, "%.3f", &active);
                changed |= pg::Int("重ね順 SortOrder", &dc.sortOrder, 1.0f, -999, 999, &active,
                    "小さいものから下に重なる");
                pg::End();
            }
            ImGui::TextDisabled("Transform の scale が投影ボックスの大きさ。ローカル -Y 方向へ投影します");
            ImGui::TextDisabled("アトラスは「ツール > ライティング」ではなくシーン設定 decalAtlas で指定します");
            EndEdit(reg, ctx, ctx.selectedEntity, m_decalEdit, changed, active, "Decal");
        }
    }
}
INSPECTOR_LEGACY_DRAW(DecalComponent)

// ReflectionProbe（反射プローブ: 室内の金属・光沢床へ部屋の中身を映す局所キューブ）
void InspectorPanel::SecReflectionProbe(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<ReflectionProbe>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entLight : 0, "Reflection Probe");
        bool removed = ComponentRemoveMenu<ReflectionProbe>(reg, ctx, ctx.selectedEntity, "Reflection Probe");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_reflProbeEdit);
            auto& rp = reg.get<ReflectionProbe>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("ReflectionProbe"))
            {
                pg::Group("範囲");
                changed |= pg::Float3("影響範囲の半径 HalfExtents", &rp.halfExtents.x, 0.1f, 0.1f, 500.0f, "%.2f", &active,
                    "影響範囲の箱の半径 (x,y,z)。ワールド軸に平行で、中心は Transform の位置（撮影点でもある）");
                changed |= pg::Float("ブレンド幅 Blend", &rp.blendDistance, 0.05f, 0.0f, 50.0f, "%.2f", &active,
                    "箱の縁から内側へ向かって、隣のプローブ / 空の反射へなじませる幅 [m]");
                changed |= pg::Checkbox("視差補正 BoxProjection", &rp.boxProjection);
                pg::Group("見た目");
                changed |= pg::SliderFloat("強さ Intensity", &rp.intensity, 0.0f, 4.0f, "%.2f", &active);
                changed |= pg::Int("優先度 Priority", &rp.priority, 1.0f, -99, 99, &active,
                    "重なる箱で大きい方が先に重みを取る。同値は体積の小さい方");
                pg::End();
            }
            if (ctx.reflProbeStatusEntity == ctx.selectedEntity)
            {
                if (ctx.reflProbeStatusState == 2)
                    ImGui::TextDisabled("焼き済み（%.0f 秒前）", ctx.reflProbeAgeSec);
                else if (ctx.reflProbeStatusState == 1)
                    ImGui::TextDisabled("焼き待ち（シーン読み込み後に自動で焼く）");
                else
                    ImGui::TextDisabled("未登録");
            }
            if (ui::v2::Button("再キャプチャ（このプローブ）")) ctx.reflProbeCaptureEntity = ctx.selectedEntity;
            ImGui::SameLine();
            if (ui::v2::Button("全部焼き直す")) ctx.reflProbeCaptureAll = true;
            ImGui::TextDisabled("焼くのはシーン読み込み後と、このボタン / MCP reflection_capture のときだけ。自分自身は写りません");
            EndEdit(reg, ctx, ctx.selectedEntity, m_reflProbeEdit, changed, active, "Reflection Probe");
        }
    }
}
INSPECTOR_LEGACY_DRAW(ReflectionProbe)

} // namespace dx12e
