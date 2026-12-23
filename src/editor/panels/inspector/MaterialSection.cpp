// インスペクターの節: Material（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "scene/DefaultPrimitiveLook.h"
#include "editor/UiWidgets.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/SkeletalAnimation.h"
#include "ecs/components/Sprite2D.h"

namespace dx12e
{

// --- Material (PBR) ---
void InspectorPanel::SecMaterial(entt::registry& reg, EditorContext& ctx, Scene* scene)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<MeshRenderer>(reg, ctx))
    {
        auto& mr = reg.get<MeshRenderer>(ctx.selectedEntity);
        if (!mr.meshes.empty() && mr.meshes[0] && mr.meshes[0]->GetMaterial())
        {
            const auto* mat = mr.meshes[0]->GetMaterial();
            if (IconHeader(ic, ic ? ic->entMesh : 0, "Material"))
            {
                // ★ここは以前「ヘッダを開いた瞬間に -1(継承) を mat の既定値で潰す」
                //   だった。描画側は override >= 0 を materialAsset より優先するので
                //   （ApplicationRender.cpp の matAsset 分岐）、.dxmat を割り当てた
                //   メッシュでも **Material 節を一度展開しただけで .dxmat の
                //   metallic/roughness が恒久的に無視される**。しかも保存されるので戻らない
                //   （-1 を書き戻す UI はどこにも無かった）。
                //   表示用のローカルへ入れ、実際に動かされたときだけ override を書く。
                const bool inheritMetal = (mr.overrideMetallic  < 0.0f);
                const bool inheritRough = (mr.overrideRoughness < 0.0f);
                float uiMetal = inheritMetal ? mat->defaultMetallic  : mr.overrideMetallic;
                float uiRough = inheritRough ? mat->defaultRoughness : mr.overrideRoughness;

                // PBR 編集前スナップショット（metallic / roughness / 透明をひとまとめ）
                if (!m_pbrEditing)
                    m_pbrSnapshot = PbrOverrides::From(mr);

                // 透明の実効値（モデル焼き込み × エンティティ上書き）。
                // ★合成規則は renderer/Material.h の ResolveAlphaParams が正。ここで
                //   別の規則を書くと「インスペクタの表示と実際の絵が食い違う」になる。
                const AlphaParams effAlpha = ResolveAlphaParams(mat, mr.alphaModeOverride,
                                                                mr.alphaCutoffOverride, mr.opacity);
                int   alphaIdx  = mr.alphaModeOverride + 1;   // -1..2 → 0..3（0 = 継承）
                float uiCutoff  = effAlpha.cutoff;
                float uiOpacity = mr.opacity;

                bool cutoffActive = false, opacityActive = false;
                bool metalActive = false, roughActive = false;
                bool emisActive = false;
                bool hasNormal = mat->normalMapTexture != nullptr;
                bool hasMR2 = mat->metalRoughnessTexture != nullptr;
                bool hasEmis = mat->emissiveTexture != nullptr;

                // ---- 自己発光（emissive）----
                // 表示は「実効値」（合成規則は ResolveEmissiveParams が正）。metallic/roughness と
                // 同じで、スライダーを動かしたときだけ override を書く＝開いただけでは潰さない。
                const EmissiveParams effEmis = ResolveEmissiveParams(
                    mat->emissiveColor, mat->emissiveIntensity,
                    mr.overrideEmissiveColor, mr.overrideEmissiveIntensity);
                float uiEmisColor[3] = { effEmis.color.x, effEmis.color.y, effEmis.color.z };
                float uiEmisIntensity = effEmis.intensity;
                if (pg::Begin("MaterialPBR"))
                {
                    if (pg::SliderFloat("金属感 Metallic", &uiMetal, 0.0f, 1.0f, "%.3f", &metalActive))
                        mr.overrideMetallic = uiMetal;   // 動かしたときだけ上書きにする
                    if (pg::SliderFloat("粗さ Roughness", &uiRough, 0.0f, 1.0f, "%.3f", &roughActive))
                        mr.overrideRoughness = uiRough;
                    pg::Text("Normal Map", "%s", hasNormal ? "あり" : "なし");
                    pg::Text("MetalRough Map", "%s", hasMR2 ? "あり" : "なし");

                    // ---- 自己発光（emissive）----
                    // 最終色へライティングも影も通さずそのまま加算する。1 を超えるとブルームが乗る
                    // （天井照明パネル・看板・非常口サイン。屋内の絵の大半はこれで決まる）。
                    pg::Group("自己発光 Emissive");
                    if (pg::SliderFloat("強さ Intensity", &uiEmisIntensity,
                                        0.0f, kEmissiveIntensityMax, "%.2f", &emisActive,
                                        "0 で消灯。1 を超えるとブルームが乗る"
                                        "（看板 2..5 / 天井照明 4..10 が目安）"))
                    {
                        mr.overrideEmissiveIntensity = uiEmisIntensity;
                        // 色が未指定（＝マテリアルも黒）なら白を入れておく。入れないと
                        // 黒×強度=0 で「スライダーを上げても何も起きない」になる。
                        if (mr.overrideEmissiveColor.x < 0.0f
                            && mat->emissiveColor.x <= 0.0f && mat->emissiveColor.y <= 0.0f
                            && mat->emissiveColor.z <= 0.0f)
                            mr.overrideEmissiveColor = {1.0f, 1.0f, 1.0f};
                    }
                    if (uiEmisIntensity > 0.0f
                        && pg::Color3("発光色 Emissive Color", uiEmisColor))
                    {
                        mr.overrideEmissiveColor = { uiEmisColor[0], uiEmisColor[1], uiEmisColor[2] };
                        if (mr.overrideEmissiveIntensity < 0.0f)
                            mr.overrideEmissiveIntensity = uiEmisIntensity;
                    }
                    pg::Text("Emissive Map", "%s", hasEmis ? "あり" : "なし");

                    // ---- 透明（アルファクリップ / アルファブレンド）----
                    // 既定は「継承」＝モデルの glTF alphaMode に従う。ここを触ると
                    // エンティティ単位の上書きになり、シーン JSON の material ブロックに載る。
                    pg::Group("透明 Transparency");
                    static const char* const kAlphaModes[4] = {
                        "継承 (モデルに従う)", "不透明 Opaque",
                        "アルファクリップ Mask", "半透明 Blend" };
                    if (pg::Combo("扱い Alpha Mode", &alphaIdx, kAlphaModes, 4,
                                  "継承 = glTF の alphaMode。Mask は葉・フェンス・角膜の抜き"
                                  "（影も同じ形に抜ける）。Blend は不透明の後に奥から順に描く"))
                    {
                        // コンボは押した瞬間に確定する＝下のドラッグ終了検出には拾われない
                        const PbrOverrides before = PbrOverrides::From(mr);
                        mr.alphaModeOverride = alphaIdx - 1;
                        ctx.undoSystem.PushCommand(std::make_unique<PBRCommand>(
                            &reg, ctx.selectedEntity, before, PbrOverrides::From(mr)));
                    }
                    if (effAlpha.mode == AlphaMode::Mask)
                    {
                        if (pg::SliderFloat("しきい値 Cutoff", &uiCutoff, 0.0f, 1.0f, "%.2f", &cutoffActive))
                            mr.alphaCutoffOverride = uiCutoff;
                    }
                    if (pg::SliderFloat("不透明度 Opacity", &uiOpacity, 0.0f, 1.0f, "%.2f", &opacityActive))
                        mr.opacity = uiOpacity;
                    if (effAlpha.mode == AlphaMode::Blend)
                        WarnRow("半透明は深度を書かず影も落としません"
                                "（エンティティ単位で奥から手前へ描画）");

                    if (inheritMetal || inheritRough)
                        WarnRow("継承中（この値はモデル/マテリアル側の既定。動かすと上書きになります）");
                    if (!inheritMetal || !inheritRough || mr.alphaModeOverride >= 0
                        || mr.alphaCutoffOverride >= 0.0f || mr.opacity != 1.0f
                        || mr.overrideEmissiveIntensity >= 0.0f
                        || mr.overrideEmissiveColor.x >= 0.0f
                        || mr.overrideShading.Any())
                    {
                        pg::Label("");
                        if (ImGui::SmallButton("継承に戻す"))
                        {
                            // ★Undo に積む。m_pbrEditing はスライダー操作でしか立たないので、
                            //   このボタンだけは下のドラッグ終了検出に拾われず、
                            //   Undo にも未保存フラグにも一切残らなかった
                            //   （overrideMetallic/Roughness は material ブロックの出力を左右する）。
                            // ★透明の上書きもここで一緒に落とす（節の中の全上書きが対象）。
                            const PbrOverrides before = PbrOverrides::From(mr);
                            PbrOverrides{}.ApplyTo(mr);   // 既定 = 全部「継承」/ opacity 1
                            if (!(before == PbrOverrides::From(mr)))
                            {
                                ctx.undoSystem.PushCommand(std::make_unique<PBRCommand>(
                                    &reg, ctx.selectedEntity, before, PbrOverrides::From(mr)));
                            }
                        }
                    }
                    pg::End();
                }

                // ---- 拡張シェーディング（クリアコート / 異方性 / シーン(布) / スペキュラ・IOR）----
                // 表示は「実効値」（材質 × エンティティ上書き。合成は ResolveShadingExt が正）。metallic/roughness と同じで、
                // 動かしたときだけ上書きを書く＝開いただけでは潰さない。各節の「継承に戻す」で節ごとに従う状態へ戻せる。
                // 基準は model の Material（.dxmat を割り当てている場合は .dxmat の値が基準になる）。
                bool shActive = false;
                {
                    ShadingExtOverride& ov = mr.overrideShading;
                    const ShadingExt eff = ResolveShadingExt(mat->shading, ov);
                    const ShadingExt& bs = mat->shading;
                    auto resetBtn = [&](const char* id, bool overridden, auto&& clear)
                    {
                        if (!overridden) { WarnRow("継承中（動かすと上書きになります）"); return; }
                        pg::Label("");
                        ImGui::PushID(id);
                        if (ImGui::SmallButton("継承に戻す"))
                        {
                            const PbrOverrides before = PbrOverrides::From(mr);
                            clear();
                            if (!(before == PbrOverrides::From(mr)))
                                ctx.undoSystem.PushCommand(std::make_unique<PBRCommand>(
                                    &reg, ctx.selectedEntity, before, PbrOverrides::From(mr)));
                        }
                        ImGui::PopID();
                    };
                    // 負 = 継承の float 欄
                    auto ovSlider = [&](const char* label, f32& field, f32 shown, f32 lo, f32 hi, const char* tip)
                    {
                        bool act = false;
                        f32 v = shown;
                        if (pg::SliderFloat(label, &v, lo, hi, "%.3f", &act, tip)) field = v;
                        shActive |= act;
                    };
                    auto ovColor = [&](const char* label, f32 (&field)[3], const f32 (&shown)[3])
                    {
                        f32 c[3] = { shown[0], shown[1], shown[2] };
                        if (pg::Color3(label, c))
                        {
                            field[0] = c[0]; field[1] = c[1]; field[2] = c[2];
                            shActive = true;   // Undo は離したときに m_pbrEditing の流れで 1 つだけ積む
                        }
                    };

                    if (ui::CollapsingHeader("クリアコート Clear Coat", (ov.clearCoat >= 0.0f || ov.clearCoatRoughness >= 0.0f || bs.HasClearCoat()) ? ImGuiTreeNodeFlags_DefaultOpen : 0)
                        && pg::Begin("ShadingCoat"))
                    {
                        ovSlider("強さ Coat", ov.clearCoat, eff.clearCoat, 0.0f, 1.0f, "車のクリア塗装・ラッカーのような透明な上塗り。0 で無し");
                        ovSlider("粗さ Coat Roughness", ov.clearCoatRoughness, eff.clearCoatRoughness, 0.0f, 1.0f, "コート層の粗さ。0 で鏡面");
                        resetBtn("coat", ov.clearCoat >= 0.0f || ov.clearCoatRoughness >= 0.0f,
                                 [&]() { ov.clearCoat = -1.0f; ov.clearCoatRoughness = -1.0f; });
                        pg::End();
                    }
                    if (ui::CollapsingHeader("異方性 Anisotropy", (ov.anisotropySet || ov.anisotropyRotation >= 0.0f || bs.HasAnisotropy()) ? ImGuiTreeNodeFlags_DefaultOpen : 0)
                        && pg::Begin("ShadingAniso"))
                    {
                        f32 a = eff.anisotropy;
                        bool act = false;
                        if (pg::SliderFloat("強さ Anisotropy", &a, -1.0f, 1.0f, "%.3f", &act,
                                            "ヘアライン金属・ブラシ仕上げ。正は接線方向、負は従法線方向に伸びる"))
                        { ov.anisotropySet = true; ov.anisotropy = a; }
                        shActive |= act;
                        f32 deg = eff.anisotropyRotation * 57.29577951f;
                        act = false;
                        if (pg::SliderFloat("向き Rotation (度)", &deg, 0.0f, 360.0f, "%.1f", &act, "接線(UV の U 方向)から反時計回り"))
                            ov.anisotropyRotation = std::fmod(deg, 360.0f) * 0.017453292519943295f;
                        shActive |= act;
                        resetBtn("aniso", ov.anisotropySet || ov.anisotropyRotation >= 0.0f,
                                 [&]() { ov.anisotropySet = false; ov.anisotropy = 0.0f; ov.anisotropyRotation = -1.0f; });
                        pg::End();
                    }
                    if (ui::CollapsingHeader("シーン（布の縁の光沢） Sheen", (ov.sheenColor[0] >= 0.0f || ov.sheenRoughness >= 0.0f || bs.HasSheen()) ? ImGuiTreeNodeFlags_DefaultOpen : 0)
                        && pg::Begin("ShadingSheen"))
                    {
                        ovColor("色 Sheen Color", ov.sheenColor, eff.sheenColor);
                        ovSlider("粗さ Sheen Roughness", ov.sheenRoughness, eff.sheenRoughness, 0.0f, 1.0f, "ベルベット・サテンなどの布の縁の光沢。色が黒なら無し");
                        resetBtn("sheen", ov.sheenColor[0] >= 0.0f || ov.sheenRoughness >= 0.0f,
                                 [&]() { ov.sheenColor[0] = ov.sheenColor[1] = ov.sheenColor[2] = -1.0f; ov.sheenRoughness = -1.0f; });
                        pg::End();
                    }
                    if (ui::CollapsingHeader("スペキュラ / IOR", (ov.specularFactor >= 0.0f || ov.specularColor[0] >= 0.0f || ov.ior >= 0.0f || bs.HasSpecular()) ? ImGuiTreeNodeFlags_DefaultOpen : 0)
                        && pg::Begin("ShadingSpec"))
                    {
                        ovSlider("強さ Specular", ov.specularFactor, eff.specularFactor, 0.0f, 1.0f, "誘電体の鏡面反射の強さ。0 で消える");
                        ovColor("色 Specular Color", ov.specularColor, eff.specularColor);
                        ovSlider("屈折率 IOR", ov.ior, eff.ior, 1.0f, 3.0f, "既定 1.5（F0 = 0.04）。水 1.33 / ダイヤ 2.4");
                        resetBtn("spec", ov.specularFactor >= 0.0f || ov.specularColor[0] >= 0.0f || ov.ior >= 0.0f,
                                 [&]() { ov.specularFactor = -1.0f; ov.specularColor[0] = ov.specularColor[1] = ov.specularColor[2] = -1.0f; ov.ior = -1.0f; });
                        pg::End();
                    }
                }

                const bool pbrActive = metalActive || roughActive || cutoffActive
                                    || opacityActive || emisActive || shActive;
                if (pbrActive)
                    m_pbrEditing = true;

                if (m_pbrEditing && !pbrActive && !ImGui::IsAnyItemActive())
                {
                    if (!(m_pbrSnapshot == PbrOverrides::From(mr)))
                    {
                        ctx.undoSystem.PushCommand(std::make_unique<PBRCommand>(
                            &reg, ctx.selectedEntity, m_pbrSnapshot, PbrOverrides::From(mr)));
                    }
                    m_pbrEditing = false;
                }

                // テクスチャ上書き（アセットブラウザからテクスチャをドラッグ&ドロップして割当。
                // Unity/Unreal 風）。サブメッシュ単位。Material 自体は同一モデルパスの全インスタンスで
                // 共有されているため直接書き換えず、MeshRenderer にインスタンス単位で保持する
                // (描画側 Application::EnsureMaterialOverrideSrv が専用SRVブロックを合成する)。
                ImGui::Separator();
                ImGui::TextDisabled("\xe3\x83\x86\xe3\x82\xaf\xe3\x82\xb9\xe3\x83\x81\xe3\x83\xa3\xe4\xb8\x8a\xe6\x9b\xb8\xe3\x81\x8d"
                    "(\xe3\x82\xa2\xe3\x82\xbb\xe3\x83\x83\xe3\x83\x88\xe3\x83\x96\xe3\x83\xa9\xe3\x82\xa6\xe3\x82\xb6\xe3\x81\x8b\xe3\x82\x89 D&D)");

                // 割当/解除を1箇所にまとめる(ドラッグ&ドロップ・ピッカー・xボタンの全経路から呼ぶ)。
                auto applyOverride = [&](std::vector<std::string>& slotVec, u32 smi, const std::string& rel)
                {
                    MeshRenderer before = mr;
                    MeshRenderer::SetOverride(slotVec, smi, rel);
                    ReleaseDefaultPrimitiveTint(mr);
                    ctx.undoSystem.PushCommand(std::make_unique<ComponentEditCommand<MeshRenderer>>(
                        &reg, ctx.selectedEntity, before, mr, "Material Texture"));
                };

                constexpr float kThumbSize = 64.0f;

                auto drawTextureOverrideSlot = [&](const char* label, std::vector<std::string>& slotVec, u32 smi)
                {
                    ImGui::PushID(label);
                    ImGui::PushID(static_cast<int>(smi));

                    const std::string& cur = MeshRenderer::SafeGetOverride(slotVec, smi);
                    bool hasTex = !cur.empty();

                    pg::Label(label);

                    // サムネイル(実テクスチャ画像)。AssetBrowserPanel と同じキャッシュを使い回す
                    // (GetOrQueueThumbnail、無ければロードキューに積んで0=読込中を返す)。
                    u64 gpuHandle = 0;
                    if (hasTex && m_assetBrowser)
                        gpuHandle = m_assetBrowser->GetOrQueueThumbnail(m_assetsDir + cur);

                    bool clicked;
                    if (gpuHandle != 0)
                    {
                        clicked = ImGui::ImageButton("##slotThumb", static_cast<ImTextureID>(gpuHandle),
                                                      ui::Px(kThumbSize, kThumbSize));
                    }
                    else
                    {
                        clicked = ui::v2::Button(hasTex ? "..." : "(default)", ui::Px(kThumbSize * 3.0f, kThumbSize));
                    }
                    if (clicked)
                        ImGui::OpenPopup("TexturePicker");

                    // ドラッグ&ドロップ(アセットブラウザから直接)
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (const ImGuiPayload* payload =
                                ImGui::AcceptDragDropPayload(AssetBrowserPanel::kDragDropPayloadType))
                        {
                            const char* droppedPath = static_cast<const char*>(payload->Data);
                            namespace fs = std::filesystem;
                            std::string ext = fs::path(droppedPath).extension().string();
                            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

                            if (AssetBrowserPanel::ClassifyExtension(ext) == AssetBrowserPanel::AssetType::Texture)
                            {
                                std::string abs = fs::path(droppedPath).lexically_normal().string();
                                std::string base = fs::path(m_assetsDir).lexically_normal().string();
                                std::replace(abs.begin(), abs.end(), '\\', '/');
                                std::replace(base.begin(), base.end(), '\\', '/');
                                std::string rel = (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;
                                applyOverride(slotVec, smi, rel);
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }

                    if (hasTex)
                    {
                        ImGui::SameLine();
                        ImGui::BeginGroup();
                        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ui::Px(160.0f));
                        ImGui::TextWrapped("%s", cur.c_str());
                        ImGui::PopTextWrapPos();
                        if (ImGui::SmallButton("x"))
                            applyOverride(slotVec, smi, "");
                        ImGui::EndGroup();
                    }

                    // クリックで開く一覧ダイアログ(Unity風: プロジェクト内の全テクスチャから選択)
                    if (ImGui::BeginPopup("TexturePicker"))
                    {
                        ImGui::TextDisabled("Select Texture");
                        ImGui::Separator();
                        if (ImGui::Selectable("(None)", !hasTex))
                        {
                            applyOverride(slotVec, smi, "");
                            ImGui::CloseCurrentPopup();
                        }

                        namespace fs = std::filesystem;
                        std::error_code ec;
                        fs::path root(m_assetsDir);
                        if (fs::exists(root, ec))
                        {
                            fs::recursive_directory_iterator dirIt(
                                root, fs::directory_options::skip_permission_denied, ec);
                            fs::recursive_directory_iterator dirEnd;
                            for (; !ec && dirIt != dirEnd; dirIt.increment(ec))
                            {
                                std::error_code fec;
                                if (!dirIt->is_regular_file(fec) || fec) continue;
                                std::string rowExt = dirIt->path().extension().string();
                                for (char& c : rowExt) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                                if (AssetBrowserPanel::ClassifyExtension(rowExt) != AssetBrowserPanel::AssetType::Texture)
                                    continue;

                                fs::path relPath = fs::relative(dirIt->path(), root, fec);
                                if (fec) continue;
                                std::string relStr = relPath.generic_string();

                                ImGui::PushID(relStr.c_str());
                                u64 rowThumb = m_assetBrowser
                                    ? m_assetBrowser->GetOrQueueThumbnail(dirIt->path().string()) : 0;
                                if (rowThumb != 0)
                                {
                                    ImGui::Image(static_cast<ImTextureID>(rowThumb), ui::Px(20.0f, 20.0f));
                                    ImGui::SameLine();
                                }
                                if (ImGui::Selectable(relStr.c_str(), cur == relStr))
                                {
                                    applyOverride(slotVec, smi, relStr);
                                    ImGui::CloseCurrentPopup();
                                }
                                ImGui::PopID();
                            }
                        }
                        ImGui::EndPopup();
                    }

                    ImGui::PopID();
                    ImGui::PopID();
                };

                // マテリアルアセット(assets/materials/*.dxmat、Unrealのマテリアルインスタンス相当)。
                // 割当があれば上記3スロットのテクスチャ個別上書きより優先される(描画側 Application 参照)。
                auto drawMaterialAssetSlot = [&](u32 smi)
                {
                    ImGui::PushID("MaterialAsset");
                    ImGui::PushID(static_cast<int>(smi));

                    const std::string& cur = MeshRenderer::SafeGetOverride(mr.materialAsset, smi);
                    bool hasMat = !cur.empty();

                    pg::Label("Material Asset");

                    // サムネイルは .dxmat の albedo テクスチャを軽量パースして使い回す
                    // (AssetBrowserPanel::Refresh と同じ方式。JSON数百バイトなので毎フレーム読んでも軽い)。
                    u64 gpuHandle = 0;
                    if (hasMat && m_assetBrowser)
                    {
                        std::ifstream ifs(m_assetsDir + cur, std::ios::binary);
                        if (ifs)
                        {
                            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                            MaterialAssetData data;
                            if (ParseMaterialAsset(bytes, data) && !data.albedoPath.empty())
                                gpuHandle = m_assetBrowser->GetOrQueueThumbnail(m_assetsDir + data.albedoPath);
                        }
                    }

                    bool clicked;
                    if (gpuHandle != 0)
                    {
                        clicked = ImGui::ImageButton("##matThumb", static_cast<ImTextureID>(gpuHandle),
                                                      ui::Px(kThumbSize, kThumbSize));
                    }
                    else
                    {
                        clicked = ui::v2::Button(hasMat ? "..." : "(none)", ui::Px(kThumbSize * 3.0f, kThumbSize));
                    }
                    if (clicked)
                        ImGui::OpenPopup("MaterialPicker");

                    // ドラッグ&ドロップ(アセットブラウザから .dxmat のみ受理)
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (const ImGuiPayload* payload =
                                ImGui::AcceptDragDropPayload(AssetBrowserPanel::kDragDropPayloadType))
                        {
                            const char* droppedPath = static_cast<const char*>(payload->Data);
                            namespace fs = std::filesystem;
                            std::string ext = fs::path(droppedPath).extension().string();
                            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

                            if (AssetBrowserPanel::ClassifyExtension(ext) == AssetBrowserPanel::AssetType::Material)
                            {
                                std::string abs = fs::path(droppedPath).lexically_normal().string();
                                std::string base = fs::path(m_assetsDir).lexically_normal().string();
                                std::replace(abs.begin(), abs.end(), '\\', '/');
                                std::replace(base.begin(), base.end(), '\\', '/');
                                std::string rel = (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;
                                applyOverride(mr.materialAsset, smi, rel);

                                // 割当時: UVタイリングが既定値(1.0)のままなら.dxmatの値を初期値としてコピーする
                                // (描画時に合成はしない。Mesh::ApplyUVScaleは頂点焼き込みのため)。
                                if (mr.uvScaleU == 1.0f && mr.uvScaleV == 1.0f)
                                {
                                    std::ifstream ifs2(m_assetsDir + rel, std::ios::binary);
                                    if (ifs2)
                                    {
                                        std::vector<uint8_t> bytes2((std::istreambuf_iterator<char>(ifs2)),
                                                                     std::istreambuf_iterator<char>());
                                        MaterialAssetData data2;
                                        if (ParseMaterialAsset(bytes2, data2) && mr.meshes[smi])
                                        {
                                            mr.uvScaleU = data2.uvTilingU;
                                            mr.uvScaleV = data2.uvTilingV;
                                            if (scene)
                                                for (auto* mesh : mr.meshes)
                                                    if (mesh) mesh->ApplyUVScale(*scene->GetDevice(), mr.uvScaleU, mr.uvScaleV);
                                        }
                                    }
                                }
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }

                    if (hasMat)
                    {
                        ImGui::SameLine();
                        ImGui::BeginGroup();
                        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ui::Px(160.0f));
                        ImGui::TextWrapped("%s", cur.c_str());
                        ImGui::PopTextWrapPos();
                        if (ImGui::SmallButton("x"))
                            applyOverride(mr.materialAsset, smi, "");
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Edit"))
                        {
                            ctx.pendingOpenMaterialPath = m_assetsDir + cur;
                            ctx.showMaterialEditor = true;
                        }
                        ImGui::EndGroup();
                    }

                    // クリックで開く一覧ダイアログ(TexturePickerの.dxmat版)
                    if (ImGui::BeginPopup("MaterialPicker"))
                    {
                        ImGui::TextDisabled("Select Material");
                        ImGui::Separator();
                        if (ImGui::Selectable("(None)", !hasMat))
                        {
                            applyOverride(mr.materialAsset, smi, "");
                            ImGui::CloseCurrentPopup();
                        }

                        namespace fs = std::filesystem;
                        std::error_code ec;
                        fs::path root(m_assetsDir);
                        if (fs::exists(root, ec))
                        {
                            fs::recursive_directory_iterator dirIt(
                                root, fs::directory_options::skip_permission_denied, ec);
                            fs::recursive_directory_iterator dirEnd;
                            for (; !ec && dirIt != dirEnd; dirIt.increment(ec))
                            {
                                std::error_code fec;
                                if (!dirIt->is_regular_file(fec) || fec) continue;
                                std::string rowExt = dirIt->path().extension().string();
                                for (char& c : rowExt) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                                if (AssetBrowserPanel::ClassifyExtension(rowExt) != AssetBrowserPanel::AssetType::Material)
                                    continue;

                                fs::path relPath = fs::relative(dirIt->path(), root, fec);
                                if (fec) continue;
                                std::string relStr = relPath.generic_string();

                                if (ImGui::Selectable(relStr.c_str(), cur == relStr))
                                {
                                    applyOverride(mr.materialAsset, smi, relStr);
                                    ImGui::CloseCurrentPopup();
                                }
                            }
                        }
                        ImGui::EndPopup();
                    }

                    ImGui::PopID();
                    ImGui::PopID();
                };

                if (pg::Begin("MaterialTex"))
                {
                    for (u32 smi = 0; smi < static_cast<u32>(mr.meshes.size()); ++smi)
                    {
                        if (!mr.meshes[smi]) continue;
                        if (mr.meshes.size() > 1)
                        {
                            char sub[32];
                            snprintf(sub, sizeof(sub), "Submesh %u", smi);
                            pg::Group(sub);
                        }
                        drawMaterialAssetSlot(smi);

                        bool matAssigned = mr.HasMaterialAsset(smi);
                        if (matAssigned)
                        {
                            ImGui::BeginDisabled();
                            ImGui::TextDisabled("\xe3\x83\x9e\xe3\x83\x86\xe3\x83\xaa\xe3\x82\xa2\xe3\x83\xab\xe5\x89\xb2\xe5\xbd\x93\xe4\xb8\xad\xe3\x81\xaf\xe7\x84\xa1\xe5\x8a\xb9"); // マテリアル割当中は無効
                        }
                        drawTextureOverrideSlot("Albedo", mr.overrideAlbedoTexture, smi);
                        drawTextureOverrideSlot("Normal", mr.overrideNormalTexture, smi);
                        drawTextureOverrideSlot("MetalRoughness", mr.overrideMetalRoughnessTexture, smi);
                        // 自己発光。貼っただけでは光らない（Material セクションの
                        // 「強さ Intensity」を上げること）。
                        drawTextureOverrideSlot("Emissive", mr.overrideEmissiveTexture, smi);
                        if (matAssigned)
                            ImGui::EndDisabled();
                    }
                    pg::End();
                }
            }
        }

        // UV タイリング / UVスクロール / 連番アニメ
        // ★UV & Anim とシェーダーの 2 節は長らく Undo に積まれていなかった。
        //   普通の ComponentEditCommand では戻せない（uvScale は頂点へ焼くので
        //   値だけ戻すと「値は新しいのに絵は古い」になる）ため、
        //   焼き直しまで面倒を見る MeshRendererLookCommand を使う。
        //   節をまたぐので、スナップショットは両方の外側で取る。
        // ★毎フレーム取り直してはいけない。ドラッグ中は push を抑止するので、
        //   離したフレームには「今フレームの値」と一致してしまい差分が消える
        //   ＝ドラッグ編集が一度も積まれない。選択が変わったときだけ取り直す。
        if (m_lookEntity != ctx.selectedEntity)
        {
            m_lookEntity   = ctx.selectedEntity;
            m_lookSnapshot = MeshRendererLook::From(mr);
        }
        const MeshRendererLook& lookBefore = m_lookSnapshot;

        if (IconHeader(nullptr, 0, "UV & Anim"))
        {
            bool uvChanged = false;
            if (pg::Begin("UVTiling"))
            {
                uvChanged |= pg::Float("U Scale", &mr.uvScaleU, 0.1f, 0.01f, 100.0f, "%.2f");
                uvChanged |= pg::Float("V Scale", &mr.uvScaleV, 0.1f, 0.01f, 100.0f, "%.2f");
                pg::End();
            }
            // U,V を連動させるボタン
            if (ui::v2::Button("U=V"))
            {
                mr.uvScaleV = mr.uvScaleU;
                uvChanged = true;
            }
            ImGui::SameLine();
            if (ui::v2::Button("Reset 1x"))
            {
                mr.uvScaleU = 1.0f;
                mr.uvScaleV = 1.0f;
                uvChanged = true;
            }
            if (uvChanged)
            {
                // 全メッシュに UV スケールを適用
                for (auto* mesh : mr.meshes)
                {
                    if (mesh)
                        mesh->ApplyUVScale(*scene->GetDevice(), mr.uvScaleU, mr.uvScaleV);
                }
            }

            // 影を落とすか（UE の Cast Shadow）。Undo は下の MeshRendererLook がまとめて積む
            ImGui::Checkbox("影を落とす castShadows", &mr.castShadows);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("OFF: 影マップに描かない（本体は描かれ、影は受ける）。\n"
                                  "照明器具の筐体・薄い飾り・大量の小物に。RT の影/GI には効かない");

            // UVスクロール（頂点は触らずシェーダー側で流す。滝/溶岩/コンベア）と
            // 連番アニメ（有効中はタイリング/スクロールより優先）
            if (pg::Begin("UVAnim"))
            {
                pg::Group("アニメ");
                pg::Float("UVスクロールU uvScrollU", &mr.uvScrollU, 0.01f, -100.0f, 100.0f,
                          "%.2f", nullptr,
                          "uv/秒。頂点は触らないので VB 再生成なし（タイリングと併用可）");
                pg::Float("UVスクロールV uvScrollV", &mr.uvScrollV, 0.01f, -100.0f, 100.0f,
                          "%.2f");
                pg::Int("連番フレーム数 animFrames", &mr.animFrames, 1.0f, 0, 1024, nullptr,
                        "0=なし。1以上でアルベドをコマ送り再生（炎/水しぶき/アニメする看板）。\n"
                        "有効中は UV タイリング/スクロールより優先される");
                if (mr.animFrames > 0)
                {
                    pg::Float("速度 animFps", &mr.animFps, 0.1f, 0.0f, 120.0f, "%.1f");
                    pg::Int("列数 animCols", &mr.animCols, 1.0f, 0, 1024, nullptr,
                            "0=animFrames と同じ（横1行ストリップ）");
                    pg::Int("開始行 animRow", &mr.animRow, 1.0f, 0, 1024);
                    pg::Int("総行数 animRows", &mr.animRows, 1.0f, 0, 1024, nullptr,
                            "0=自動（開始行 + ceil(animFrames/animCols)）");
                    static const char* meshAnimModes[] = {"ループ", "単発(最後で停止)", "往復(ピンポン)"};
                    pg::Combo("再生モード animMode", &mr.animMode, meshAnimModes,
                              IM_ARRAYSIZE(meshAnimModes),
                              "単発=1回きりの演出。往復=0→末尾→0 の呼吸アニメ");
                }
                pg::End();
            }
        }

        // カスタムシェーダー割当（静的メッシュのみ有効。スキンド/インスタンシングは既定へフォールバック）。
        // 一覧はプロジェクト assets/shaders/ 配下の .hlsl のうち、Registry(エンジン組み込み)と
        // 一致しないもの＝自作シェーダーだけ(一致するものは全体に効く「上書き」用途なので個別割当から除外)。
        // コンソールのエラー行から飛んできたら、この節を開いてそこまでスクロールする
        const bool revealMesh = RevealMatches(mr.shaderPath);
        if (revealMesh) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        const bool meshShaderOpen = IconHeader(nullptr, 0, "Shader");
        if (revealMesh) ImGui::SetScrollHereY(0.15f);
        if (meshShaderOpen)
        {
            namespace fs = std::filesystem;
            std::string currentLabel = mr.shaderPath.empty() ? "\xe6\x97\xa2\xe5\xae\x9a (Forward)" : mr.shaderPath;
            bool shaderGrid = pg::Begin("MeshShader");
            if (shaderGrid)
                pg::Label("\xe3\x82\xb7\xe3\x82\xa7\xe3\x83\xbc\xe3\x83\x80\xe3\x83\xbc");  // シェーダー
            if (ui::BeginCombo("##meshShader", currentLabel.c_str()))
            {
                std::vector<std::string> options;
                std::error_code ec;
                fs::path root(m_assetsDir + "shaders/");
                if (fs::exists(root, ec))
                {
                    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
                    fs::recursive_directory_iterator end;
                    for (; !ec && it != end; it.increment(ec))
                    {
                        std::error_code fec;
                        if (!it->is_regular_file(fec) || fec) continue;
                        if (it->path().extension() != L".hlsl") continue;
                        fs::path rel = fs::relative(it->path(), root, fec);
                        if (fec) continue;
                        std::string relStr = rel.generic_string();
                        if (FindShaderSourceByRelPath(relStr) != nullptr)
                            continue;  // Registry一致=上書き用途。個別割当の選択肢からは除外
                        options.push_back(relStr);
                    }
                }

                if (ImGui::Selectable("\xe6\x97\xa2\xe5\xae\x9a (Forward)", mr.shaderPath.empty()))
                    mr.shaderPath.clear();
                DrawShaderPicker(options, dx12e::shaderparams::Contract::Mesh, mr.shaderPath);
                if (options.empty())
                    ImGui::TextDisabled("(assets/shaders/ \xe3\x81\xab\xe8\x87\xaa\xe4\xbd\x9c\xe3\x82\xb7\xe3\x82\xa7\xe3\x83\xbc\xe3\x83\x80\xe3\x83\xbc\xe3\x81\xaa\xe3\x81\x97)");
                ImGui::EndCombo();
            }
            // ★アセットブラウザから .hlsl を直接ドロップして割り当てられる
            //   （コンボを開いて探さなくてよい。落とせる先は Mesh / Sprite2D / Camera）。
            {
                std::string dropped;
                if (assetdrop::AcceptShader(dropped, m_assetsDir + "shaders/"))
                    mr.shaderPath = dropped;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(".hlsl \xe3\x82\x92\xe3\x81\x93\xe3\x81\x93\xe3\x81\xb8\xe3\x83\x89\xe3\x83\xad\xe3\x83\x83\xe3\x83\x97\xe3\x81\xa7\xe3\x82\x82\xe5\x89\xb2\xe3\x82\x8a\xe5\xbd\x93\xe3\x81\xa6\xe3\x82\x89\xe3\x82\x8c\xe3\x81\xbe\xe3\x81\x99");
            // カスタムシェーダー割当時のみ意味を持つ: PSが書く float4 の alpha を実際に
            // ブレンドに使うかどうか。既定 OFF(不透明、DepthWrite=ON)のままだと
            // シェーダー側でどれだけ alpha を作り込んでも画面には反映されない。
            if (shaderGrid)
            {
                if (!mr.shaderPath.empty())
                {
                    pg::Checkbox("アルファブレンド有効", &mr.shaderAlphaBlend,
                        "ON: シェーダーの alpha 出力を SrcAlpha/InvSrcAlpha でブレンド(DepthWrite OFF)。"
                        "OFF(既定): 不透明固定で alpha は無視される");
                    // ★HLSL に書いた名前のままパラメーターを並べる。cbuffer b0 の自由枠に
                    //   `float _Glow;` と足して保存すれば、ホットリロードでこの欄に「_Glow」が生える。
                    //   リフレクションが取れないとき(未コンパイル / 配布ビルドで .cso しか無い)は
                    //   従来どおりの汎用 2 行へ落ちるので、既存シェーダーの操作感は変わらない。
                    if (!DrawNamedShaderParams(mr.shaderPath, mr.CustomParamBase(),
                                               dx12e::shaderparams::Space::MeshObject))
                    {
                        pg::Float("エフェクト値 effectValue", &mr.effectValue, 0.005f, 0.0f, 1.0f, "%.3f", nullptr,
                            "シェーダーへ渡す汎用の進捗/強度値(意味はシェーダー依存)。"
                            "Luaの scene:setMeshEffect(e, value) で実行時にも変更可");
                        pg::Float4("パラメーター shaderParams", &mr.shaderParams.x, 0.01f, 0.0f, 0.0f, "%.3f", nullptr,
                            "シェーダーへ渡す汎用パラメーター4つ(意味はシェーダー依存)。HLSL側は cbuffer の "
                            "effectValue の後ろに float4 shaderParams; を足して読む。"
                            "Luaの scene:setMeshParams(e, x,y,z,w) でも変更可");
                    }
                }
                pg::End();
            }
            ShaderIssueBox(mr.shaderPath, dx12e::shaderdiag::kIdMesh, "MeshRenderer");
            if (reg.all_of<SkeletalAnimation>(ctx.selectedEntity) && !mr.shaderPath.empty())
                WarnText("スキンドメッシュは既定シェーダーへフォールバック");
        }

        // 上の 2 節で見た目まわりが変わっていたら 1 エントリだけ積む。
        // ドラッグ中（IsAnyItemActive）は積まない＝離した時にまとめて 1 回。
        {
            const MeshRendererLook lookAfter = MeshRendererLook::From(mr);
            if (!(lookBefore == lookAfter) && !ImGui::IsAnyItemActive())
            {
                ctx.undoSystem.PushCommand(std::make_unique<MeshRendererLookCommand>(
                    scene, &reg, ctx.selectedEntity, lookBefore, lookAfter));
                m_lookSnapshot = lookAfter;   // 次の編集の基準を更新（同じ差分で積み続けない）
            }
        }
    }
}
INSPECTOR_LEGACY_DRAW(Material)

} // namespace dx12e
