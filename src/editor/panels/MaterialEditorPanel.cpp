#include "editor/UiWidgets.h"
#include "ecs/components/MeshRenderer.h"
#include "editor/UiTokens.h"
#include "editor/panels/MaterialEditorPanel.h"
#include "editor/EditorContext.h"
#include "editor/panels/AssetBrowserPanel.h"
#include "resource/MaterialAssetManager.h"
#include "core/Logger.h"
#include "core/AtomicFileJson.h"
#include "core/PathResolver.h"
#include "input/VirtualInput.h"   // 仮想入力モード中は OS のカーソルに触らない
#include "core/VirtualGuard.h"    // 同 ネイティブダイアログを出さない

#include <imgui.h>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstdio>

#include <commdlg.h>

namespace fs = std::filesystem;

namespace dx12e
{

namespace
{
// AssetBrowserPanel/InspectorPanel と同じ絶対→assets相対の正規化(バックスラッシュ→スラッシュ、
// assetsDir プレフィックス除去)。ここでも独立実装が一番シンプルなので踏襲する。
std::string ToRelative(const std::string& absOrRelPath, const std::string& assetsDir)
{
    std::string abs  = fs::path(absOrRelPath).lexically_normal().string();
    std::string base = fs::path(assetsDir).lexically_normal().string();
    std::replace(abs.begin(), abs.end(), '\\', '/');
    std::replace(base.begin(), base.end(), '\\', '/');
    if (abs.rfind(base, 0) == 0)
    {
        std::string rel = abs.substr(base.size());
        while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
        return rel;
    }
    return abs;  // 既に相対 or assetsDir 外
}

std::string Slugify(const std::string& name)
{
    std::string s;
    s.reserve(name.size());
    for (char c : name)
    {
        if (std::isalnum(static_cast<unsigned char>(c))) s += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        else if (!s.empty() && s.back() != '_') s += '_';
    }
    while (!s.empty() && s.back() == '_') s.pop_back();
    return s.empty() ? "material" : s;
}
}

void MaterialEditorPanel::Initialize(MaterialAssetManager* materialAssetManager, AssetBrowserPanel* assetBrowser,
                                     GraphicsDevice& device, DescriptorHeap* srvHeap, ResourceManager* resourceManager)
{
    m_materialAssetManager = materialAssetManager;
    m_assetBrowser = assetBrowser;
    m_preview.Initialize(device, srvHeap, resourceManager);
}

void MaterialEditorPanel::RenderPreview3D(EditorContext& ctx, CommandList& cmd)
{
    if (!ctx.showMaterialEditor || !m_preview.IsValid()) return;

    MaterialPreviewRenderer::DrawInput input;
    input.albedoPath         = m_current.albedoPath;
    input.normalPath         = m_current.normalPath;
    input.metalRoughnessPath = m_current.metalRoughnessPath;
    input.metallic           = m_current.metallic;
    input.roughness          = m_current.roughness;
    m_preview.Render(cmd, input, m_previewShape, m_camYaw, m_camPitch, m_camDist);
}

void MaterialEditorPanel::NewAsset()
{
    m_current = MaterialAssetData{};
    m_current.metallic = 1.0f;
    m_current.roughness = 1.0f;
    m_current.uvTilingU = 1.0f;
    m_current.uvTilingV = 1.0f;
    m_current.name = "NewMaterial";
    m_currentPath.clear();
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", m_current.name.c_str());
}

bool MaterialEditorPanel::LoadAsset(const std::string& relPath, const std::string& assetsDir)
{
    std::ifstream ifs(assetsDir + relPath, std::ios::binary);
    if (!ifs) return false;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());

    MaterialAssetData data;
    if (!ParseMaterialAsset(bytes, data)) return false;
    if (data.name.empty()) data.name = fs::path(relPath).stem().string();

    m_current = data;
    m_currentPath = relPath;
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", m_current.name.c_str());
    return true;
}

bool MaterialEditorPanel::SaveAsset(const std::string& assetsDir)
{
    m_current.name = m_nameBuf;
    if (m_currentPath.empty())
        m_currentPath = "materials/" + Slugify(m_current.name) + ".dxmat";

    std::error_code ec;
    fs::path fullPath(assetsDir + m_currentPath);
    fs::create_directories(fullPath.parent_path(), ec);

    const std::string json = SerializeMaterialAsset(m_current);
    const auto wr = dx12e::atomicfile::WriteFile(fullPath, json, dx12e::atomicfile::JsonVerifier());
    if (!wr)
    {
        Logger::Warn("マテリアルアセットの保存に失敗しました: {} ({})", fullPath.string(), wr.error);
        return false;
    }

    if (m_materialAssetManager)
        m_materialAssetManager->Invalidate(m_currentPath);
    m_preview.InvalidateThumbnail(assetsDir + m_currentPath);   // アセットブラウザの球体サムネも更新
    return true;
}

void MaterialEditorPanel::DrawTextureSlot(const std::string& assetsDir, const char* label, std::string& texRelPath)
{
    ImGui::PushID(label);
    constexpr float kThumbSizeL = 72.0f;   // 論理 px
    const float kThumbSize = ui::Px(kThumbSizeL);   // DPI

    bool hasTex = !texRelPath.empty();
    u64 gpuHandle = (hasTex && m_assetBrowser) ? m_assetBrowser->GetOrQueueThumbnail(assetsDir + texRelPath) : 0;

    ImGui::TextWrapped("%s", label);   // 長いラベルは狭い列で切れないよう折り返す
    bool clicked;
    if (gpuHandle != 0)
        clicked = ImGui::ImageButton("##thumb", static_cast<ImTextureID>(gpuHandle), ImVec2(kThumbSize, kThumbSize));
    else
        clicked = ui::v2::Button(hasTex ? "..." : "(none)", ImVec2(kThumbSize * 2.5f, kThumbSize));
    if (clicked)
        ImGui::OpenPopup("MatEditTexPicker");

    bool changed = false;
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(AssetBrowserPanel::kDragDropPayloadType))
        {
            const char* droppedPath = static_cast<const char*>(payload->Data);
            std::string ext = fs::path(droppedPath).extension().string();
            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (AssetBrowserPanel::ClassifyExtension(ext) == AssetBrowserPanel::AssetType::Texture)
            {
                texRelPath = ToRelative(droppedPath, assetsDir);
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }

    if (hasTex)
    {
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + (std::max)(ui::Px(60.0f), (std::min)(ui::Px(180.0f), ImGui::GetContentRegionAvail().x)));
        ImGui::TextWrapped("%s", texRelPath.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::SmallButton("x")) { texRelPath.clear(); changed = true; }
        ImGui::EndGroup();
    }

    if (ImGui::BeginPopup("MatEditTexPicker"))
    {
        ImGui::TextDisabled(theme::CurrentSpec().gg ? "テクスチャを選択 Select Texture" : "Select Texture");
        ImGui::Separator();
        if (ImGui::Selectable("(None)", !hasTex)) { texRelPath.clear(); changed = true; ImGui::CloseCurrentPopup(); }

        std::error_code ec;
        fs::path root(assetsDir);
        if (fs::exists(root, ec))
        {
            fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
            fs::recursive_directory_iterator end;
            for (; !ec && it != end; it.increment(ec))
            {
                std::error_code fec;
                if (!it->is_regular_file(fec) || fec) continue;
                std::string rowExt = it->path().extension().string();
                for (char& c : rowExt) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (AssetBrowserPanel::ClassifyExtension(rowExt) != AssetBrowserPanel::AssetType::Texture) continue;

                fs::path relPath = fs::relative(it->path(), root, fec);
                if (fec) continue;
                std::string relStr = relPath.generic_string();
                if (ImGui::Selectable(relStr.c_str(), texRelPath == relStr))
                {
                    texRelPath = relStr;
                    changed = true;
                    ImGui::CloseCurrentPopup();
                }
            }
        }
        ImGui::EndPopup();
    }

    ImGui::PopID();

    // テクスチャは離散的な割当操作なので、変更が確定した時点で即保存+Invalidate(SRV再構築)する。
    if (changed && !m_currentPath.empty())
        SaveAsset(assetsDir);
}

void MaterialEditorPanel::ImportFromImage(const std::string& assetsDir)
{
    // ワイド版ダイアログを使う。ANSI 版(GetOpenFileNameA)だと日本語ファイル名/フォルダ名が
    // CP932 で返り、UTF-8 前提のエンジン内パス(vfs::Exists / PathResolver::Utf8ToWide)と食い違って
    // 「コピーは成功するのにテクスチャ解決に失敗して白いまま」になる。
    // OFN_NOCHANGEDIR: ダイアログがプロセスのカレントディレクトリを選択先へ変えてしまう
    // Win32 の既定挙動を抑止(相対パス依存の処理を壊さないため)。
    wchar_t pathBuf[MAX_PATH] = L"";
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = nullptr;
    ofn.lpstrFilter = L"Images (*.png;*.jpg;*.jpeg)\0*.png;*.jpg;*.jpeg\0All Files\0*.*\0";
    ofn.lpstrFile   = pathBuf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    std::wstring initDir = PathResolver::Utf8ToWide(assetsDir);
    ofn.lpstrInitialDir = initDir.c_str();
    if (dx12e::guard::Blocked("画像選択ダイアログ") || !GetOpenFileNameW(&ofn))
        return;

    fs::path picked(pathBuf);
    std::wstring extW = picked.extension().wstring();
    for (wchar_t& c : extW) c = static_cast<wchar_t>(std::towlower(c));
    if (extW != L".png" && extW != L".jpg" && extW != L".jpeg")
        return;
    std::string extAscii;  // 上でASCII拡張子のみ通しているので1バイト化して安全
    for (wchar_t c : extW) extAscii += static_cast<char>(c);

    // コピー先ファイル名は ASCII へ正規化する。日本語等の非ASCII名のままだと、UTF-8/ACP の
    // 変換が混在する下流(vfs::Exists のナロー ifstream 等)で解決に失敗するため。
    std::string asciiStem;
    for (wchar_t wc : picked.stem().wstring())
    {
        if ((wc >= L'a' && wc <= L'z') || (wc >= L'A' && wc <= L'Z') || (wc >= L'0' && wc <= L'9'))
            asciiStem += static_cast<char>(std::tolower(static_cast<int>(wc)));
        else if (!asciiStem.empty() && asciiStem.back() != '_')
            asciiStem += '_';
    }
    while (!asciiStem.empty() && asciiStem.back() == '_') asciiStem.pop_back();
    if (asciiStem.empty()) asciiStem = "imported";

    // assets 配下かの判定もワイドパスで行う(大文字小文字/区切り文字を正規化して前方一致)。
    auto normalizeW = [](std::wstring s) {
        for (wchar_t& c : s) { if (c == L'\\') c = L'/'; c = static_cast<wchar_t>(std::towlower(c)); }
        return s;
    };
    const std::wstring absNorm  = normalizeW(picked.lexically_normal().wstring());
    const std::wstring baseNorm = normalizeW(fs::path(PathResolver::Utf8ToWide(assetsDir)).lexically_normal().wstring());

    std::string rel;
    if (!baseNorm.empty() && absNorm.rfind(baseNorm, 0) == 0)
    {
        // 既にプロジェクトassets配下 → コピーせずそのまま参照。相対部分が非ASCIIを含む場合は
        // 下流のパス解決が保証できないため、プロジェクト外と同じコピー経路へフォールバックする。
        std::wstring relW = absNorm.substr(baseNorm.size());
        while (!relW.empty() && relW.front() == L'/') relW.erase(relW.begin());
        bool asciiOnly = std::all_of(relW.begin(), relW.end(), [](wchar_t c) { return c < 128; });
        if (asciiOnly)
            for (wchar_t c : relW) rel += static_cast<char>(c);
    }

    if (rel.empty())
    {
        // プロジェクト外(「自分のPNG/JPG」) → assets/textures/imported/ へコピー(重複時は連番)。
        // ASSET_MANIFEST.md への記録は行わない(ユーザー自身の素材でライセンス記録の対象外)。
        std::error_code ec;
        fs::path destDir = fs::path(PathResolver::Utf8ToWide(assetsDir)) / L"textures" / L"imported";
        fs::create_directories(destDir, ec);
        std::string destName = asciiStem + extAscii;
        fs::path destPath = destDir / destName;
        int suffix = 1;
        while (fs::exists(destPath))
        {
            destName = asciiStem + "_" + std::to_string(suffix++) + extAscii;
            destPath = destDir / destName;
        }
        ec.clear();
        {
            const atomicfile::Result cr = atomicfile::CopyFileAtomic(picked, destPath, /*overwrite=*/false);
            if (!cr.ok) ec = std::make_error_code(std::errc::io_error);
        }
        if (ec)
        {
            Logger::Warn("画像のコピーに失敗しました: {}", ec.message());
            m_statusMsg = "\xe7\x94\xbb\xe5\x83\x8f\xe3\x81\xae\xe3\x82\xb3\xe3\x83\x94\xe3\x83\xbc\xe3\x81\xab\xe5\xa4\xb1\xe6\x95\x97\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f";  // 画像のコピーに失敗しました
            m_statusFlash = 3.0f;
            return;
        }
        rel = "textures/imported/" + destName;
    }

    // 「よくわからない普通の画像」への無難な既定値: 非金属・粗さ高め。
    m_current = MaterialAssetData{};
    m_current.name        = asciiStem;
    m_current.albedoPath  = rel;
    m_current.metallic    = 0.0f;
    m_current.roughness   = 0.8f;
    m_current.uvTilingU   = 1.0f;
    m_current.uvTilingV   = 1.0f;
    m_currentPath.clear();
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", m_current.name.c_str());

    m_statusMsg = "\xe7\x94\xbb\xe5\x83\x8f\xe3\x81\x8b\xe3\x82\x89\xe4\xbd\x9c\xe6\x88\x90\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f: " + m_current.name;  // 画像から作成しました:
    m_statusFlash = 2.0f;
}

void MaterialEditorPanel::RenderWindow(EditorContext& ctx, const std::string& assetsDir)
{
    if (!ctx.pendingOpenMaterialPath.empty())
    {
        std::string rel = ToRelative(ctx.pendingOpenMaterialPath, assetsDir);
        ctx.pendingOpenMaterialPath.clear();
        LoadAsset(rel, assetsDir);
        ctx.showMaterialEditor = true;
    }

    if (!ctx.showMaterialEditor) return;

    ImGui::SetNextWindowSize(ui::Px(1300.0f, 980.0f), ImGuiCond_FirstUseEver);
    if (ctx.materialEditorUndocked)   // ドックから戻した: 右カラムの細い大きさのまま浮かせず、既定の大きさ・位置へ
    {
        ctx.materialEditorUndocked = false;
        if (!ctx.materialEditorDocked)   // また右カラムへ置く指定なら触らない
        {
            ImGui::SetNextWindowSize(ui::Px(1300.0f, 980.0f), ImGuiCond_Always);
            ImGui::SetNextWindowPos(ui::Px(60.0f, 76.0f), ImGuiCond_Always);
        }
    }
    if (!ImGui::Begin("\xe3\x83\x9e\xe3\x83\x86\xe3\x83\xaa\xe3\x82\xa2\xe3\x83\xab\xe3\x82\xa8\xe3\x83\x87\xe3\x82\xa3\xe3\x82\xbf###MaterialEditorFloating",  // マテリアルエディタ
                      &ctx.showMaterialEditor, ctx.materialEditorDocked ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoDocking))
    {
        ImGui::End();
        return;
    }
    // このフローティング窓は3Dビューポートの上に重なって浮かぶことがある。ホバー中はシーンカメラの
    // ドラッグ/ホイール操作(HandleCameraNavigation)が同時に反応しないよう EditorContext 経由で伝える
    // (ThisFrame に書き、読む側は前フレームの確定値を見る=EditorContext のコメント参照)。
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows
                               | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem
                               | ImGuiHoveredFlags_AllowWhenBlockedByPopup))
        ctx.floatingToolWindowHoveredThisFrame = true;
    // 上のボタン行: 狭い列（ドックの右カラム）でも切れないよう、次のボタンが残りの幅に入らなければ次の行へ折り返す。
    // 1 つで行より長い場合は残りの幅に縮める。
    auto rowButton = [](const char* label, bool first) {
        const ImGuiStyle& st = ImGui::GetStyle();
        float w = ImGui::CalcTextSize(label, nullptr, true).x + st.FramePadding.x * 2.0f;
        if (!first)
        {
            if (ImGui::GetContentRegionAvail().x >= st.ItemSpacing.x + w) ImGui::SameLine();
        }
        w = (std::min)(w, (std::max)(ImGui::GetContentRegionAvail().x, ui::Px(40.0f)));
        return ui::v2::Button(label, ImVec2(w, 0.0f));
    };
    if (rowButton("\xe6\x96\xb0\xe8\xa6\x8f New", true)) NewAsset();  // 新規
    if (rowButton("\xe7\x94\xbb\xe5\x83\x8f\xe3\x81\x8b\xe3\x82\x89\xe4\xbd\x9c\xe6\x88\x90... Import Image", false))  // 画像から作成...
        ImportFromImage(assetsDir);
    // ノードで組むマテリアル（マテリアルグラフ窓。G3）への導線。既存の .dxmat の編集は従来どおりこの窓で行う。
    if (rowButton("マテリアルグラフ... Node Graph", false))
    {
        ctx.showMaterialGraph = true;
        ctx.pendingNewMatGraph = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("ノードを繋いでマテリアルを組む窓を開く（.dxmg）");
    // 保存先のパスは長いので、残りの幅で折り返す（切れない）
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", m_currentPath.empty() ? "(unsaved)" : m_currentPath.c_str());
    ImGui::PopStyleColor();

    ImGui::Separator();

    // 横に並べるのは、プレビュー（最大 512）と右の設定が両方入る幅があるときだけ。狭い列では設定をプレビューの下へ回す。
    const bool sideBySide = ImGui::GetContentRegionAvail().x >= ui::Px(static_cast<float>(MaterialPreviewRenderer::kPreviewSize) + 400.0f);

    // ---- 左: 3Dプレビュー(球体/平面、オービットドラッグ) ----
    ImGui::BeginGroup();
    {
        const char* shapeLabel = (m_previewShape == MaterialPreviewShape::Sphere)
            ? "\xe7\x90\x83\xe4\xbd\x93 Sphere" : "\xe5\xb9\xb3\xe9\x9d\xa2 Plane";  // 球体/平面
        if (ui::v2::Button(shapeLabel, ImVec2(ui::Px(140.0f), 0.0f)))
            m_previewShape = (m_previewShape == MaterialPreviewShape::Sphere)
                ? MaterialPreviewShape::Plane : MaterialPreviewShape::Sphere;

        if (m_preview.IsValid())
        {
            // ImGui::Image は「掴めない」アイテムのため、その上で左ドラッグを始めるとImGui標準の
            // ウィンドウ移動として扱われ、回転操作と一緒に窓ごと動いてしまう。InvisibleButton を
            // 敷いてドラッグをアイテムとして捕捉し(=アクティブアイテム化)、画像は DrawList で重ね描きする。
            // DPI: RT 解像度はそのまま、画面上の表示寸法だけ倍率に比例させる
            // 使える幅と高さに収まる正方形（最大は RT の 512）。高さは下の説明の 1 行ぶんを残す。
            const ImVec2 pvAvail = ImGui::GetContentRegionAvail();
            const float previewSize = (std::max)(ui::Px(48.0f), (std::min)({ui::Px(static_cast<float>(MaterialPreviewRenderer::kPreviewSize)),
                                                                             pvAvail.x, pvAvail.y - ImGui::GetTextLineHeightWithSpacing() - ImGui::GetStyle().ItemSpacing.y}));
            const ImVec2 imgPos = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##previewOrbit", ImVec2(previewSize, previewSize));
            ImGui::GetWindowDrawList()->AddImage(
                static_cast<ImTextureID>(m_preview.GetPreviewGpuHandle()),
                imgPos, ImVec2(imgPos.x + previewSize, imgPos.y + previewSize));

            ImGuiIO& io = ImGui::GetIO();
            // カーソル固定オービット(無限回転、Unrealのビューポート操作と同じ)。
            // ImGui のイベントキュー(io.MousePos/WantSetMousePos)経由はワープとイベント適用の
            // タイミングが噛み合わず回転量が出ないため、Win32 の物理カーソル位置を直接読み書きする:
            // GetCursorPos(即値) でアンカーからの移動量を取り、SetCursorPos で即座にアンカーへ戻す。
            // ワープ→読み取りが同期的なので相殺やフレーム遅延が原理的に起きない。
            // ★仮想入力モード(AI 操作)では OS のカーソルに触らない: GetCursorPos / SetCursorPos の
            //   アンカー方式は使わず、ImGui の MouseDelta（仮想ポインタの移動量）で回す。
            //   仮想ポインタはクライアント領域内に収まっていて画面端で止まらないので、アンカーも要らない。
            if (vinput::Enabled())
            {
                if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    m_camYaw   -= io.MouseDelta.x * 0.01f;
                    m_camPitch -= io.MouseDelta.y * 0.01f;
                    m_camPitch = std::clamp(m_camPitch, -1.5f, 1.5f);
                }
            }
            else
            {
            if (ImGui::IsItemActivated())
            {
                POINT p;
                ::GetCursorPos(&p);   // スクリーン座標(物理)。ImGui座標系とは独立に扱う
                m_orbitAnchorX = static_cast<f32>(p.x);
                m_orbitAnchorY = static_cast<f32>(p.y);
            }
            // IsItemActive: プレビュー上で押下開始したドラッグのみ回転(途中で画像外へ出ても継続)。
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                POINT p;
                ::GetCursorPos(&p);
                m_camYaw   -= (static_cast<f32>(p.x) - m_orbitAnchorX) * 0.01f;
                m_camPitch -= (static_cast<f32>(p.y) - m_orbitAnchorY) * 0.01f;
                m_camPitch = std::clamp(m_camPitch, -1.5f, 1.5f);

                ::SetCursorPos(static_cast<int>(m_orbitAnchorX), static_cast<int>(m_orbitAnchorY));
                ImGui::SetMouseCursor(ImGuiMouseCursor_None);   // ドラッグ中は非表示。離すとアンカー位置に再表示
            }
            }
            if (ImGui::IsItemHovered())
                m_camDist = std::clamp(m_camDist - io.MouseWheel * 0.3f, 1.5f, 12.0f);

            ImGui::TextDisabled("\xe3\x83\x89\xe3\x83\xa9\xe3\x83\x83\xe3\x82\xb0\xe3\x81\xa7\xe5\x9b\x9e\xe8\xbb\xa2"
                                 "\xe3\x83\xbb\xe3\x83\x9b\xe3\x82\xa4\xe3\x83\xab\xe3\x81\xa7\xe3\x82\xba\xe3\x83\xbc\xe3\x83\xa0");
                                 // ドラッグで回転・ホイールでズーム
        }
        else
        {
            ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnA),
                "\xe3\x83\x97\xe3\x83\xac\xe3\x83\x93\xe3\x83\xa5\xe3\x83\xbc\xe5\x88\x9d\xe6\x9c\x9f\xe5\x8c\x96\xe5\xa4\xb1\xe6\x95\x97");
                // プレビュー初期化失敗
        }
    }
    ImGui::EndGroup();

    if (sideBySide) ImGui::SameLine();
    ImGui::BeginGroup();

    // 名前の入力欄・ラベル・保存ボタンが 1 行に収まるよう、入力欄の幅を残りの幅から決める（入らなければ保存を次の行へ）。
    {
        const ImGuiStyle& st = ImGui::GetStyle();
        const char* nameLabel = "\xe5\x90\x8d\xe5\x89\x8d Name";   // 名前
        const char* saveLabel = "\xe4\xbf\x9d\xe5\xad\x98 Save";   // 保存
        const float labelW = ImGui::CalcTextSize(nameLabel, nullptr, true).x;
        const float saveW  = ImGui::CalcTextSize(saveLabel, nullptr, true).x + st.FramePadding.x * 2.0f;
        const float rowW   = ImGui::GetContentRegionAvail().x;
        const float fieldW = (std::min)(ui::Px(240.0f), rowW - labelW - saveW - st.ItemSpacing.x * 2.0f);
        const bool saveSameLine = fieldW >= ui::Px(60.0f);
        ImGui::SetNextItemWidth(saveSameLine ? fieldW : (std::max)(ui::Px(40.0f), (std::min)(ui::Px(240.0f), rowW - labelW - st.ItemSpacing.x)));
        ui::InputText(nameLabel, m_nameBuf, sizeof(m_nameBuf));
        if (saveSameLine) ImGui::SameLine();
        if (ui::v2::Button(saveLabel))
        {
            if (SaveAsset(assetsDir))
            {
                m_statusMsg = "\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f: " + m_current.name;  // 保存しました:
                m_statusFlash = 2.0f;
            }
        }
    }

    ImGui::Spacing();
    // 日英併記は Graphite だけ（旧テーマは従来の英語のまま = UI ゴールデンのビット一致を守る）
    const bool ggText = theme::CurrentSpec().gg;
    ImGui::TextDisabled(ggText ? "テクスチャ Textures" : "Textures");
    DrawTextureSlot(assetsDir, ggText ? "アルベド Albedo" : "Albedo", m_current.albedoPath);
    DrawTextureSlot(assetsDir, ggText ? "法線 Normal" : "Normal", m_current.normalPath);
    DrawTextureSlot(assetsDir, ggText ? "金属・粗さ MetalRoughness（ARM: G = 粗さ / B = 金属）" : "MetalRoughness (ARM: G=Rough/B=Metal)", m_current.metalRoughnessPath);
    DrawTextureSlot(assetsDir, ggText ? "高さ Height（POM の変位。白 = 高い）" : "Height (POM displacement, white=high)", m_current.heightPath);

    ImGui::Spacing();
    ImGui::TextDisabled("Scalars");

    // ドラッグ中は UpdateScalarsOnly で SRV を触らずキャッシュだけ更新、指を離した瞬間にディスクへ保存する。
    // ★即時プレビューに出るのは metallic/roughness だけ。uvTiling は描画側に読み手が無い（下の注記参照）。
    auto liveSlider = [&](const char* label, f32* v, f32 lo, f32 hi)
    {
        bool dragging = ui::SliderFloat(label, v, lo, hi, "%.3f");
        if (dragging && m_materialAssetManager && !m_currentPath.empty())
        {
            m_materialAssetManager->UpdateScalarsOnly(m_currentPath, m_current.metallic, m_current.roughness,
                                                       m_current.uvTilingU, m_current.uvTilingV);
        }
        if (ImGui::IsItemDeactivatedAfterEdit() && !m_currentPath.empty())
            SaveAsset(assetsDir);
    };
    liveSlider("\xe9\x87\x91\xe5\xb1\x9e\xe6\x84\x9f Metallic", &m_current.metallic, 0.0f, 1.0f);
    liveSlider("\xe7\xb2\x97\xe3\x81\x95 Roughness", &m_current.roughness, 0.0f, 1.0f);

    ImGui::Spacing();
    // ★metallic/roughness と違い、これは即時反映されない。
    //   ApplicationRender.cpp:578 が pbrParams.uvScale を無条件 1.0 で初期化しており、
    //   MaterialAssetData::uvTilingU/V を読む描画コードは存在しない。実際に使われるのは
    //   割り当て時のコピー（EditorLayer.cpp / InspectorPanel.cpp の D&D）1 回だけで、
    //   そこから先は MeshRenderer::uvScaleU/V → Mesh::ApplyUVScale で**頂点に焼く**。
    //   設計としてそう決まっている（InspectorPanel.cpp:2762）ので描画側は変えず、
    //   「動かしても何も起きない」に見える方を潰す。
    ImGui::TextDisabled("UV Tiling\xef\xbc\x88\xe5\x89\xb2\xe3\x82\x8a\xe5\xbd\x93\xe3\x81\xa6\xe6\x99\x82\xe3\x81\xae\xe5\x88\x9d\xe6\x9c\x9f\xe5\x80\xa4\xef\xbc\x89");
    liveSlider("U", &m_current.uvTilingU, 0.01f, 32.0f);
    liveSlider("V", &m_current.uvTilingV, 0.01f, 32.0f);
    ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnB), "%s",
        "\xe2\x80\xbb\xe3\x81\x93\xe3\x82\x8c\xe3\x81\x8b\xe3\x82\x89\xe5\x89\xb2\xe3\x82\x8a\xe5\xbd\x93\xe3\x81\xa6\xe3\x82\x8b\xe6\x99\x82\xe3\x81\xae\xe5\x88\x9d\xe6\x9c\x9f\xe5\x80\xa4\xe3\x81\xa7\xe3\x81\x99\xe3\x80\x82\xe6\x97\xa2\xe3\x81\xab\xe8\xb2\xbc\xe3\x81\xa3\xe3\x81\xa6\xe3\x81\x82\xe3\x82\x8b\xe3\x83\xa1\xe3\x83\x83\xe3\x82\xb7\xe3\x83\xa5\xe3\x81\xaf\xe5\xa4\x89\xe3\x82\x8f\xe3\x82\x8a\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93");
    ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnB), "%s",
        "\xef\xbc\x88UV \xe3\x81\xaf\xe9\xa0\x82\xe7\x82\xb9\xe3\x81\xab\xe7\x84\xbc\xe3\x81\x8d\xe8\xbe\xbc\xe3\x82\x80\xe3\x81\x9f\xe3\x82\x81\xef\xbc\x89\xe3\x80\x82Inspector > MeshRenderer > UVTiling \xe3\x81\xa7\xe5\xa4\x89\xe3\x81\x88\xe3\x81\xa6\xe3\x81\x8f\xe3\x81\xa0\xe3\x81\x95\xe3\x81\x84\xe3\x80\x82");

    // 視差オクルージョン（POM）。Height に画像を入れて Depth(cm) > 0 にすると有効。0 = 無効（既定）。
    // 不透明の材質のみ・深度は書き換えない（シルエットは平らなまま）。保存は離した瞬間。
    ImGui::Spacing();
    ImGui::TextDisabled("視差遮蔽 Parallax Occlusion（POM）");
    {
        f32 depthCm = m_current.parallaxScale * 100.0f;
        if (ui::SliderFloat("Depth (cm)", &depthCm, 0.0f, 25.0f, "%.2f"))
            m_current.parallaxScale = depthCm / 100.0f;
        if (ImGui::IsItemDeactivatedAfterEdit() && !m_currentPath.empty())
            SaveAsset(assetsDir);
        if (ui::SliderInt("Max steps", &m_current.parallaxSteps, 4, 64))
        {
            // 8/16/32/64 の段に丸められる（renderer/Material.h）
        }
        if (ImGui::IsItemDeactivatedAfterEdit() && !m_currentPath.empty())
            SaveAsset(assetsDir);
        if (m_current.heightPath.empty() && m_current.parallaxScale > 0.0f)
            ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnB), "%s", "高さテクスチャが未設定です。POM は効きません");
    }

    // 拡張シェーディング（クリアコート / 異方性 / シーン(布) / スペキュラ・IOR。glTF の KHR_materials_* と同じ意味）。
    // 既定値のままなら .dxmat にキーは書かれない。グラフ材質はピンで持つので出さない。保存は離した瞬間（POM と同じ）。
    if (!m_current.IsGraph())
    {
        ImGui::Spacing();
        ImGui::TextDisabled("拡張シェーディング");
        ShadingExt& sh = m_current.shading;
        auto saveOnRelease = [&]()
        {
            if (ImGui::IsItemDeactivatedAfterEdit() && !m_currentPath.empty())
                SaveAsset(assetsDir);
        };
        auto shSlider = [&](const char* label, f32* v, f32 lo, f32 hi, const char* fmt = "%.3f")
        {
            if (ui::SliderFloat(label, v, lo, hi, fmt)) ClampShadingExt(sh);
            saveOnRelease();
        };
        auto shColor = [&](const char* label, f32* c)
        {
            if (ui::ColorEdit3(label, c)) ClampShadingExt(sh);
            saveOnRelease();
        };
        if (ImGui::CollapsingHeader("クリアコート Clear Coat", sh.HasClearCoat() ? ImGuiTreeNodeFlags_DefaultOpen : 0))
        {
            shSlider("強さ##coat", &sh.clearCoat, 0.0f, 1.0f);
            shSlider("粗さ##coatR", &sh.clearCoatRoughness, 0.0f, 1.0f);
        }
        if (ImGui::CollapsingHeader("異方性 Anisotropy", sh.HasAnisotropy() ? ImGuiTreeNodeFlags_DefaultOpen : 0))
        {
            shSlider("強さ##an", &sh.anisotropy, -1.0f, 1.0f);
            f32 deg = sh.anisotropyRotation * 57.29577951f;
            if (ui::SliderFloat("向き (度)##anR", &deg, 0.0f, 360.0f, "%.1f"))
            {
                sh.anisotropyRotation = deg * 0.017453292519943295f;
                ClampShadingExt(sh);
            }
            saveOnRelease();
        }
        if (ImGui::CollapsingHeader("シーン（布の縁の光沢） Sheen", sh.HasSheen() ? ImGuiTreeNodeFlags_DefaultOpen : 0))
        {
            shColor("色##sh", sh.sheenColor);
            shSlider("粗さ##shR", &sh.sheenRoughness, 0.0f, 1.0f);
        }
        if (ImGui::CollapsingHeader("スペキュラ / IOR", sh.HasSpecular() ? ImGuiTreeNodeFlags_DefaultOpen : 0))
        {
            shSlider("強さ##sp", &sh.specularFactor, 0.0f, 1.0f);
            shColor("色##spC", sh.specularColor);
            shSlider("屈折率 IOR##ior", &sh.ior, 1.0f, 3.0f, "%.3f");
        }
        if (!sh.IsDefault() && ImGui::SmallButton("拡張を既定に戻す"))
        {
            sh = ShadingExt{};
            if (!m_currentPath.empty()) SaveAsset(assetsDir);
        }
    }

    if (m_currentPath.empty())
        ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnC),
            "\xe6\x9c\xaa\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\xae\xe6\x96\xb0\xe8\xa6\x8f\xe3\x83\x9e\xe3\x83\x86\xe3\x83\xaa\xe3\x82\xa2\xe3\x83\xab"
            "\xe3\x81\xa7\xe3\x81\x99\xe3\x80\x82\xe5\x90\x8d\xe5\x89\x8d\xe3\x82\x92\xe4\xbb\x98\xe3\x81\x91\xe3\x81\xa6\xe4\xbf\x9d\xe5\xad\x98\xe3\x81\x97\xe3\x81\xa6\xe3\x81\x8f\xe3\x81\xa0\xe3\x81\x95\xe3\x81\x84");
            // 未保存の新規マテリアルです。名前を付けて保存してください

    if (m_statusFlash > 0.0f)
    {
        ImGui::Separator();
        ImGui::TextColored(ui::tok::V(ui::tok::K::TextGoodC), "%s", m_statusMsg.c_str());
        m_statusFlash -= ImGui::GetIO().DeltaTime;
    }

    ImGui::EndGroup();

    ImGui::End();
}

} // namespace dx12e
