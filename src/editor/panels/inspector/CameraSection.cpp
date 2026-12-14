// インスペクターの節: CameraComponent（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/MeshRenderer.h"

namespace dx12e
{

// CameraComponent
void InspectorPanel::SecCameraComponent(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<CameraComponent>(reg, ctx))
    {
        // コンソールのエラー行から飛んできたら、Camera と下の「画面シェーダー」節を開く
        const bool revealCamScreen =
            RevealMatches(reg.get<CameraComponent>(ctx.selectedEntity).screenShaderPath);
        if (revealCamScreen) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        bool open = IconHeader(ic, ic ? ic->entCamera : 0, "Camera");
        if (revealCamScreen) ImGui::SetScrollHereY(0.15f);
        bool removed = ComponentRemoveMenu<CameraComponent>(reg, ctx, ctx.selectedEntity, "Camera");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_camEdit);
            auto& cam = reg.get<CameraComponent>(ctx.selectedEntity);
            bool changed = false, active = false;

            // 投影方式（透視 / 正射）。正射＝平行投影は距離で大きさが変わらない（2D/見下ろし向け）。
            // 近づくとスプライト/メッシュを大きく見せたいなら「透視」を選ぶ。
            if (pg::Begin("Camera"))
            {
                int projIdx = (cam.projection == CameraProjection::Orthographic) ? 1 : 0;
                const char* projItems[] = { "Perspective (透視)", "Orthographic (正射)" };
                if (pg::Combo("投影 Projection", &projIdx, projItems, 2,
                              "正射は距離で大きさが変わりません（2D/見下ろし向け）。\n"
                              "近づくと大きくしたいなら透視を選びます。"))
                {
                    cam.projection = (projIdx == 1) ? CameraProjection::Orthographic
                                                    : CameraProjection::Perspective;
                    changed = true;
                }

                // 透視は FOV、正射は Ortho Size（ビュー縦の半分の世界単位）を出す。
                if (cam.projection == CameraProjection::Perspective)
                    changed |= pg::Float("視野角 FOV", &cam.fovDegrees, 1.0f, 1.0f, 179.0f, "%.1f", &active);
                else
                    changed |= pg::Float("Ortho Size", &cam.orthoSize, 0.1f, 0.01f, 1000.0f, "%.2f", &active);
                changed |= pg::Float("Near", &cam.nearClip, 0.01f, 0.001f, 100.0f, "%.3f", &active);
                changed |= pg::Float("Far", &cam.farClip, 10.0f, 1.0f, 100000.0f, "%.0f", &active);
                if (pg::Checkbox("アクティブ Active", &cam.isActive))
                {
                    changed = true;
                    // アクティブカメラは常に1つだけ
                    if (cam.isActive)
                    {
                        for (auto [oe, oc] : reg.view<CameraComponent>().each())
                            if (oe != ctx.selectedEntity) oc.isActive = false;
                    }
                }
                pg::End();
            }

            // ── 画面全体のカスタムシェーダー（スクリーンシェーダー）──
            // ポストプロセスが終わった【完成した絵】をこの .hlsl が受け取って書き換える。
            // MeshRenderer の shaderPath が「1 個のモデルの描き方」を差し替えるのに対し、
            // こちらは「画面そのもの」を差し替える。
            if (revealCamScreen) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
            if (IconHeader(nullptr, 0, "\xe7\x94\xbb\xe9\x9d\xa2\xe3\x82\xb7\xe3\x82\xa7\xe3\x83\xbc\xe3\x83\x80\xe3\x83\xbc##CamScreenShader"))
            {
                namespace fs = std::filesystem;
                if (pg::Begin("CameraScreenShader"))
                {
                    pg::Label("\xe3\x82\xb7\xe3\x82\xa7\xe3\x83\xbc\xe3\x83\x80\xe3\x83\xbc");  // シェーダー
                    std::string label = cam.screenShaderPath.empty()
                        ? "\xe3\x81\xaa\xe3\x81\x97\xef\xbc\x88\xe9\x80\x9a\xe5\xb8\xb8\xe6\x8f\x8f\xe7\x94\xbb\xef\xbc\x89"  // なし（通常描画）
                        : cam.screenShaderPath;
                    if (ui::BeginCombo("##camScreenShader", label.c_str()))
                    {
                        if (ImGui::Selectable("\xe3\x81\xaa\xe3\x81\x97\xef\xbc\x88\xe9\x80\x9a\xe5\xb8\xb8\xe6\x8f\x8f\xe7\x94\xbb\xef\xbc\x89",
                                              cam.screenShaderPath.empty()))
                        { cam.screenShaderPath.clear(); changed = true; }

                        std::vector<std::string> camOptions;
                        std::error_code ec;
                        fs::path root(m_assetsDir + "shaders/");
                        if (fs::exists(root, ec))
                        {
                            fs::recursive_directory_iterator it(root,
                                fs::directory_options::skip_permission_denied, ec);
                            fs::recursive_directory_iterator end;
                            for (; !ec && it != end; it.increment(ec))
                            {
                                std::error_code fec;
                                if (!it->is_regular_file(fec) || fec) continue;
                                if (it->path().extension() != L".hlsl") continue;
                                fs::path rel = fs::relative(it->path(), root, fec);
                                if (fec) continue;
                                std::string relStr = rel.generic_string();
                                if (FindShaderSourceByRelPath(relStr) != nullptr) continue;
                                camOptions.push_back(std::move(relStr));
                            }
                        }
                        // 画面用の契約で書かれたものだけを、グループ見出し付きで出す。
                        if (DrawShaderPicker(camOptions, dx12e::shaderparams::Contract::Screen,
                                             cam.screenShaderPath))
                            changed = true;
                        ImGui::EndCombo();
                    }
                    {   // ★.hlsl をここへ D&D するだけで画面全体のシェーダーになる
                        std::string dropped;
                        if (assetdrop::AcceptShader(dropped, m_assetsDir + "shaders/"))
                        { cam.screenShaderPath = dropped; changed = true; }
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip(".hlsl \xe3\x82\x92\xe3\x81\x93\xe3\x81\x93\xe3\x81\xb8\xe3\x83\x89\xe3\x83\xad\xe3\x83\x83\xe3\x83\x97"
                                          "\xe3\x81\xa7\xe7\x94\xbb\xe9\x9d\xa2\xe5\x85\xa8\xe4\xbd\x93\xe3\x81\xab\xe9\x81\xa9\xe7\x94\xa8\xe3\x81\xa7\xe3\x81\x8d\xe3\x81\xbe\xe3\x81\x99");

                    if (!cam.screenShaderPath.empty())
                    {
                        changed |= pg::Checkbox("\xe6\x9c\x89\xe5\x8a\xb9 Enabled", &cam.screenShaderEnabled,
                            "\xe5\x89\xb2\xe3\x82\x8a\xe5\xbd\x93\xe3\x81\xa6\xe3\x81\x9f\xe3\x81\xbe\xe3\x81\xbe\xe4\xb8\x80\xe6\x99\x82\xe7\x9a\x84\xe3\x81\xab\xe5\x88\x87\xe3\x82\x8b");
                        // ★HLSL に書いた名前で並べる（メッシュ側と同じ仕組み）。
                        //   ScreenShaderCB の params(float4) の位置に好きな名前・型で宣言すれば
                        //   その名前で出る。取れなければ従来の 4 連スライダーへ落ちる。
                        if (!DrawNamedShaderParams(cam.screenShaderPath, &cam.screenShaderParams.x,
                                                   dx12e::shaderparams::Space::Screen,
                                                   &changed, &active))
                        {
                            changed |= pg::Float4("\xe3\x83\x91\xe3\x83\xa9\xe3\x83\xa1\xe3\x83\xbc\xe3\x82\xbf\xe3\x83\xbc params",
                                &cam.screenShaderParams.x, 0.01f, 0.0f, 0.0f, "%.3f", &active,
                                "HLSL \xe5\x81\xb4\xe3\x81\xaf cbuffer ScreenShaderCB \xe3\x81\xae params \xe3\x81\xa7\xe8\xaa\xad\xe3\x82\x81\xe3\x81\xbe\xe3\x81\x99");
                        }
                    }
                    pg::End();
                }
                ShaderIssueBox(cam.screenShaderPath, dx12e::shaderdiag::kIdScreen, "CamScreen");
                if (!cam.isActive && !cam.screenShaderPath.empty())
                    WarnText("\xe3\x82\xa2\xe3\x82\xaf\xe3\x83\x86\xe3\x82\xa3\xe3\x83\x96\xe3\x81\xaa\xe3\x82\xab\xe3\x83\xa1\xe3\x83\xa9\xe3\x81\xa0\xe3\x81\x91\xe3\x81\xab\xe9\x81\xa9\xe7\x94\xa8\xe3\x81\x95\xe3\x82\x8c\xe3\x81\xbe\xe3\x81\x99");
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_camEdit, changed, active, "Camera");
        }
    }
}
INSPECTOR_LEGACY_DRAW(CameraComponent)

} // namespace dx12e
