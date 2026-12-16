#include "editor/UiWidgets.h"
#include "editor/UiTokens.h"
#include "editor/PropertyGrid.h"   // フェーズ 1b: シーケンスのプロパティを pg:: 2 カラムへ
#include "editor/panels/SpriteSheetEditorPanel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include <imgui.h>

#include "core/PathResolver.h"
#include "core/AtomicFileJson.h"
#include "ecs/components/SpriteAnimator.h"
#include <entt/entt.hpp>
#include "editor/EditorContext.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/Texture.h"
#include "resource/ResourceManager.h"
#include "ui/UiAnimRuntime.h"

namespace fs = std::filesystem;

namespace dx12e
{
namespace
{

// 黄（accent）の縁を引く入口。名前を Needle で始め、UiTokenLint が数える「黄の線」の入口を一本化する（本体は数えない）。
void NeedleRect(ImDrawList* dl, ImVec2 mn, ImVec2 mx, ImU32 col, float rounding, float thickness)
{
    dl->AddRect(mn, mx, col, rounding, 0, thickness);
}

// テクスチャを ImTextureID へ解決する（UISystem と同じ経路。パスキーでキャッシュされる）。
ImTextureID ResolveTexture(const std::string& assetsDir, const std::string& relPath,
                           ResourceManager* resources, DescriptorHeap* srvHeap,
                           ID3D12GraphicsCommandList* cmdList, f32& outW, f32& outH)
{
    outW = outH = 0.0f;
    if (relPath.empty() || !resources || !srvHeap || !cmdList) return 0;
    Texture* tex = resources->GetOrLoadTexture(PathResolver::Utf8ToWide(assetsDir + relPath),
                                               cmdList, true);
    if (!tex) return 0;
    outW = static_cast<f32>(tex->GetWidth());
    outH = static_cast<f32>(tex->GetHeight());
    return static_cast<ImTextureID>(srvHeap->GetGpuHandle(tex->GetSrvIndex()).ptr);
}

const char* const kModeNames[] = {"ループ", "単発", "往復"};

} // namespace

// ---------------------------------------------------------------------------
// アセット IO
// ---------------------------------------------------------------------------
void SpriteSheetEditorPanel::RefreshAssetList(const std::string& assetsDir)
{
    m_assetNames.clear();
    const std::string dir = assetsDir + "spriteanim/";
    std::error_code ec;
    if (fs::exists(dir, ec))
    {
        for (auto& entry : fs::directory_iterator(dir, ec))
        {
            if (!entry.is_regular_file()) continue;
            if (entry.path().extension() != ".spranim") continue;
            m_assetNames.push_back(entry.path().stem().string());
        }
        std::sort(m_assetNames.begin(), m_assetNames.end());
    }
    m_assetListLoaded = true;
}

void SpriteSheetEditorPanel::NewAsset()
{
    m_sheet = SpriteAnimSheet{};
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "NewSheet");
    m_selSeq = -1;
    m_previewTime = 0.0f;
    m_doc.Reset(std::string(), Snapshot());
}

std::string SpriteSheetEditorPanel::Snapshot() const
{
    return SerializeSpriteAnimSheet(m_sheet) + "\n" + m_nameBuf;
}

bool SpriteSheetEditorPanel::LoadAsset(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return false;
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                      std::istreambuf_iterator<char>());
    SpriteAnimSheet sheet;
    if (!ParseSpriteAnimSheet(bytes, sheet)) return false;

    m_sheet = std::move(sheet);
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", fs::path(path).stem().string().c_str());
    m_selSeq = m_sheet.seqs.empty() ? -1 : 0;
    m_previewTime = 0.0f;
    m_doc.Reset(path, Snapshot());
    return true;
}

bool SpriteSheetEditorPanel::SaveAsset(const std::string& path, UiAnimRuntime* runtime)
{
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    // 一時ファイル→flush→検証→置き換え（途中で落ちても元のシートは無傷）
    if (!dx12e::atomicfile::WriteFile(fs::path(path), SerializeSpriteAnimSheet(m_sheet), dx12e::atomicfile::JsonVerifier()))
        return false;

    if (runtime) runtime->Invalidate("spriteanim/" + fs::path(path).filename().string());
    m_doc.Reset(path, Snapshot());   // 保存した状態が「未保存でない」基準
    return true;
}

std::string SpriteSheetEditorPanel::UnsavedLabel() const
{
    if (!m_doc.DirtyNow([this] { return Snapshot(); })) return {};
    return "スプライトシート（" + m_doc.FileLabel() + "）";
}

bool SpriteSheetEditorPanel::SaveForClose(std::string* why)
{
    if (!m_doc.HasPath())
    {
        if (why) *why = "スプライトシートは、先に名前を付けて保存してください";
        return false;
    }
    if (!SaveAsset(m_doc.Path(), nullptr))
    {
        if (why) *why = "スプライトシートを保存できませんでした: " + m_doc.FileLabel();
        return false;
    }
    return true;
}

void SpriteSheetEditorPanel::OnProjectChanged(bool discardContent)
{
    m_assetNames.clear();
    m_assetListLoaded = false;   // 次に描くとき、新しいプロジェクトの一覧を読み直す
    if (discardContent || !m_doc.DirtyNow([this] { return Snapshot(); })) NewAsset();
    else m_doc.ClearPath();      // 未保存の編集は残す。前のプロジェクトのファイルへ書かないよう、パスだけ外す
}

// ---------------------------------------------------------------------------
// ウィンドウ本体
// ---------------------------------------------------------------------------
void SpriteSheetEditorPanel::RenderWindow(entt::registry& reg, EditorContext& ctx,
                                          const std::string& assetsDir, ResourceManager* resources,
                                          DescriptorHeap* srvHeap,
                                          ID3D12GraphicsCommandList* cmdList, UiAnimRuntime* runtime)
{
    if (!m_doc.Initialized()) m_doc.Reset(std::string(), Snapshot());   // 初期状態を「未保存でない」基準にする
    if (!ctx.pendingOpenSpriteSheetPath.empty())
    {
        const std::string path = ctx.pendingOpenSpriteSheetPath;
        ctx.pendingOpenSpriteSheetPath.clear();
        ctx.showSpriteSheetEditor = true;
        // 未保存の変更があれば、読み込む前に確認する（窓が開いたあとの RenderModals が出す）
        m_doc.RequestDiscardThen(m_doc.DirtyThisFrame([this] { return Snapshot(); }), [this, path, &ctx] {
            if (!LoadAsset(path)) ctx.Notify(ui::ToastKind::Error, "読み込めませんでした: " + path);
        });
    }
    if (!ctx.showSpriteSheetEditor) return;
    if (!m_assetListLoaded) RefreshAssetList(assetsDir);

    ImGui::SetNextWindowSize(ui::Px(1080.0f, 640.0f), ImGuiCond_FirstUseEver);
    const bool dirty = m_doc.DirtyThisFrame([this] { return Snapshot(); });
    const std::string winTitle = std::string(dirty ? "スプライトシート *" : "スプライトシート") + "###SpriteSheetEditorPanelFloating";
    if (!ImGui::Begin(winTitle.c_str(), &ctx.showSpriteSheetEditor, ImGuiWindowFlags_NoDocking))
    {
        ImGui::End();
        return;
    }
    m_doc.RenderModals(ctx);
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows
                               | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem
                               | ImGuiHoveredFlags_AllowWhenBlockedByPopup))
        ctx.floatingToolWindowHoveredThisFrame = true;

    DrawToolbar(ctx, assetsDir, runtime);
    ImGui::Separator();

    ImGui::BeginChild("##SprLeft", ImVec2(ui::Px(190.0f), 0.0f), true);
    DrawSeqList();
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("##SprGrid", ImVec2(-ui::Px(380.0f), 0.0f), true);
    DrawSheetGrid(assetsDir, resources, srvHeap, cmdList);
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("##SprSeq", ImVec2(0.0f, 0.0f), true);
    DrawSeqEditor(reg, ctx, assetsDir, resources, srvHeap, cmdList);
    ImGui::EndChild();

    if (m_previewPlaying) m_previewTime += ImGui::GetIO().DeltaTime;
    if (m_statusFlash > 0.0f) m_statusFlash -= ImGui::GetIO().DeltaTime;

    ImGui::End();
}

void SpriteSheetEditorPanel::DrawToolbar(EditorContext& ctx, const std::string& assetsDir,
                                         UiAnimRuntime* runtime)
{
    const bool dirty = m_doc.DirtyThisFrame([this] { return Snapshot(); });
    // 「新規」「開く」は、未保存の変更があれば確認してから（共通部品 ToolDocSession）。
    if (ui::v2::Button("＋ 新規"))
        m_doc.RequestDiscardThen(dirty, [this] { NewAsset(); });
    ImGui::SameLine();
    if (ui::v2::Button("開く ▾")) ImGui::OpenPopup("##SprOpen");
    if (ImGui::BeginPopup("##SprOpen"))
    {
        if (ImGui::MenuItem("一覧を更新")) RefreshAssetList(assetsDir);
        ImGui::Separator();
        if (m_assetNames.empty()) ImGui::TextDisabled("(assets/spriteanim/ が空)");
        for (const auto& nm : m_assetNames)
            if (ImGui::MenuItem(nm.c_str()))
            {
                const std::string path = assetsDir + "spriteanim/" + nm + ".spranim";
                m_doc.RequestDiscardThen(dirty, [this, path, &ctx] {
                    if (!LoadAsset(path)) ctx.Notify(ui::ToastKind::Error, "読み込めませんでした: " + path);
                });
            }
        ImGui::EndPopup();
    }

    // 保存 / 名前を付けて保存: ファイル名の検証・上書きの確認・失敗のトーストは共通部品が行う。
    ImGui::SameLine();
    auto doSave  = [this, runtime](const std::string& path) { return SaveAsset(path, runtime); };
    auto onSaved = [this, assetsDir](const std::string&) { RefreshAssetList(assetsDir); };
    if (ui::v2::Button("保存"))
        m_doc.RequestSave(ctx, assetsDir + "spriteanim/", m_nameBuf, /*saveAs=*/false, doSave, onSaved);
    ImGui::SameLine();
    if (ui::v2::Button("名前を付けて保存"))
        m_doc.RequestSave(ctx, assetsDir + "spriteanim/", m_nameBuf, /*saveAs=*/true, doSave, onSaved);

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::Px(140.0f));
    ui::InputText("##SprName", m_nameBuf, sizeof(m_nameBuf));

    // テクスチャは assets 相対で持つ。アセットブラウザからの D&D も受ける。
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::Px(240.0f));
    char texBuf[260];
    std::snprintf(texBuf, sizeof(texBuf), "%s", m_sheet.texturePath.c_str());
    if (ui::InputText("テクスチャ", texBuf, sizeof(texBuf))) m_sheet.texturePath = texBuf;
    if (ImGui::BeginDragDropTarget())
    {
        // AssetBrowser の payload は絶対パス。assets ルートからの相対へ直して保存する
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PATH"))
        {
            const std::string abs(static_cast<const char*>(p->Data), p->DataSize ? p->DataSize - 1 : 0);
            std::error_code ec;
            const fs::path rel = fs::relative(fs::path(abs), fs::path(assetsDir), ec);
            m_sheet.texturePath = ec ? abs : rel.generic_string();
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("アセットブラウザから画像をここへドラッグしてもかまいません");

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::Px(60.0f));
    if (ui::DragInt("列", &m_sheet.cols, 0.2f, 1, 64)) m_sheet.cols = (std::max)(1, m_sheet.cols);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::Px(60.0f));
    if (ui::DragInt("行", &m_sheet.rows, 0.2f, 1, 64)) m_sheet.rows = (std::max)(1, m_sheet.rows);

    if (m_statusFlash > 0.0f)
    {
        ImGui::SameLine();
        ImGui::TextColored(theme::Good, "%s", m_statusMsg.c_str());
    }
}

void SpriteSheetEditorPanel::DrawSeqList()
{
    ImGui::TextDisabled("シーケンス");
    ImGui::Separator();
    ImGui::SetNextItemWidth(-1.0f);
    ui::InputText("##NewSeqName", m_seqNameBuf, sizeof(m_seqNameBuf));
    if (ui::v2::Button("＋ 追加", ImVec2(-1.0f, 0.0f)) && m_seqNameBuf[0] != '\0')
    {
        SpriteAnimSeq s;
        s.name = m_seqNameBuf;
        m_sheet.seqs.push_back(std::move(s));
        m_selSeq = static_cast<int>(m_sheet.seqs.size()) - 1;
        m_previewTime = 0.0f;
    }
    ImGui::Separator();

    for (size_t i = 0; i < m_sheet.seqs.size(); ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        const auto& s = m_sheet.seqs[i];
        char label[96];
        std::snprintf(label, sizeof(label), "%s (%d)",
                      s.name.empty() ? "(無名)" : s.name.c_str(), static_cast<int>(s.frames.size()));
        if (ImGui::Selectable(label, m_selSeq == static_cast<int>(i)))
        {
            m_selSeq = static_cast<int>(i);
            m_previewTime = 0.0f;
        }
        if (ImGui::BeginPopupContextItem("##SeqCtx"))
        {
            if (ImGui::MenuItem("複製"))
            {
                SpriteAnimSeq copy = s;
                copy.name += "_copy";
                m_sheet.seqs.push_back(std::move(copy));
            }
            if (ImGui::MenuItem("削除"))
            {
                m_sheet.seqs.erase(m_sheet.seqs.begin() + static_cast<ptrdiff_t>(i));
                m_selSeq = -1;
                ImGui::EndPopup();
                ImGui::PopID();
                break;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (m_sheet.seqs.empty()) ImGui::TextDisabled("(なし)");
}

void SpriteSheetEditorPanel::DrawSheetGrid(const std::string& assetsDir, ResourceManager* resources,
                                           DescriptorHeap* srvHeap,
                                           ID3D12GraphicsCommandList* cmdList)
{
    f32 texW = 0.0f, texH = 0.0f;
    const ImTextureID texId = ResolveTexture(assetsDir, m_sheet.texturePath, resources, srvHeap,
                                             cmdList, texW, texH);
    ImGui::SetNextItemWidth(ui::Px(120.0f));
    ui::SliderFloat("拡大", &m_gridZoom, 0.25f, 4.0f, "%.2fx");
    ImGui::SameLine();
    ui::Checkbox("番号", &m_showCellIndex);
    ImGui::SameLine();
    if (ui::v2::Button("行×列を推定") && texW > 0.0f && texH > 0.0f)
    {
        // 正方形セルを仮定して縦横比から推定する。等分割シートなら大抵これで当たる。
        // 外れた時に手で直せるよう、あくまで初期値の当てずっぽうという位置づけ。
        const f32 ratio = texW / texH;
        int bestC = m_sheet.cols, bestR = m_sheet.rows;
        f32 bestErr = 1e9f;
        for (int r = 1; r <= 16; ++r)
        {
            const int c = static_cast<int>(std::lround(ratio * static_cast<f32>(r)));
            if (c < 1 || c > 64) continue;
            const f32 err = std::fabs(ratio - static_cast<f32>(c) / static_cast<f32>(r));
            if (err < bestErr) { bestErr = err; bestC = c; bestR = r; }
        }
        m_sheet.cols = bestC;
        m_sheet.rows = bestR;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("セルが正方形だと仮定して縦横比から行列数を当てる。外したら手で直してください");
    ImGui::Separator();

    if (texId == 0)
    {
        ImGui::TextDisabled("テクスチャが未設定、または読み込めません。\n上の欄に assets 相対パスを入れるか、\nアセットブラウザからドラッグしてください。");
        return;
    }

    const int cols = (std::max)(1, m_sheet.cols);
    const int rows = (std::max)(1, m_sheet.rows);

    // 表示サイズ: 窓幅に収めた上で拡大率を掛ける
    const f32 availW = (std::max)(ui::Px(80.0f), ImGui::GetContentRegionAvail().x - ui::Px(8.0f));
    const f32 baseW  = (std::min)(availW, texW);
    const f32 dispW  = baseW * m_gridZoom;
    const f32 dispH  = dispW * (texH / (std::max)(1.0f, texW));

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Image(texId, ImVec2(dispW, dispH));
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 cw = dispW / static_cast<f32>(cols);
    const f32 ch = dispH / static_cast<f32>(rows);

    // 選択中シーケンスに入っているコマを強調する
    const SpriteAnimSeq* seq = (m_selSeq >= 0 && m_selSeq < static_cast<int>(m_sheet.seqs.size()))
        ? &m_sheet.seqs[static_cast<size_t>(m_selSeq)] : nullptr;

    for (int r = 0; r < rows; ++r)
    {
        for (int c = 0; c < cols; ++c)
        {
            const int cell = r * cols + c;
            const ImVec2 a(p0.x + cw * static_cast<f32>(c), p0.y + ch * static_cast<f32>(r));
            const ImVec2 b(a.x + cw, a.y + ch);

            int useCount = 0;
            if (seq)
                for (i32 f : seq->frames) if (f == cell) ++useCount;

            if (useCount > 0)
            {
                dl->AddRectFilled(a, b, ImGui::GetColorU32(theme::WithAlpha(theme::Accent, 0.25f)));
                NeedleRect(dl, a, b, ImGui::GetColorU32(theme::AccentHover), 0.0f, ui::PxF(2.0f));
            }
            else
            {
                dl->AddRect(a, b, ui::tok::U(ui::tok::K::HiWhite, 55));
            }
            if (m_showCellIndex && cw > ui::Px(18.0f) && ch > ui::Px(14.0f))
            {
                char buf[24];
                if (useCount > 1) std::snprintf(buf, sizeof(buf), "%d x%d", cell, useCount);
                else              std::snprintf(buf, sizeof(buf), "%d", cell);
                dl->AddText(ImVec2(a.x + ui::Px(2.0f), a.y + ui::Px(1.0f)), ui::tok::U(ui::tok::K::HiWhite, 200), buf);
            }
        }
    }

    // クリックでコマを操作: 左=末尾に追加 / Ctrl+左=そのコマを全部除去
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && seq)
    {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const int c = static_cast<int>((m.x - p0.x) / cw);
        const int r = static_cast<int>((m.y - p0.y) / ch);
        if (c >= 0 && c < cols && r >= 0 && r < rows)
        {
            const int cell = r * cols + c;
            auto& frames = m_sheet.seqs[static_cast<size_t>(m_selSeq)].frames;
            auto& holds  = m_sheet.seqs[static_cast<size_t>(m_selSeq)].holds;
            if (ImGui::GetIO().KeyCtrl)
            {
                // holds は frames と長さを合わせておかないと評価側に丸ごと無視される
                for (size_t i = frames.size(); i-- > 0;)
                {
                    if (frames[i] != cell) continue;
                    frames.erase(frames.begin() + static_cast<ptrdiff_t>(i));
                    if (i < holds.size()) holds.erase(holds.begin() + static_cast<ptrdiff_t>(i));
                }
            }
            else
            {
                frames.push_back(cell);
                if (!holds.empty()) holds.push_back(1.0f);
            }
            m_previewTime = 0.0f;
        }
    }
    if (!seq)
        ImGui::TextDisabled("左でシーケンスを選ぶとコマを拾える（左クリック=追加 / Ctrl+左=除去）");
}

void SpriteSheetEditorPanel::DrawSeqEditor(entt::registry& reg, EditorContext& ctx,
                                           const std::string& assetsDir, ResourceManager* resources,
                                           DescriptorHeap* srvHeap,
                                           ID3D12GraphicsCommandList* cmdList)
{
    if (m_selSeq < 0 || m_selSeq >= static_cast<int>(m_sheet.seqs.size()))
    {
        ImGui::TextDisabled("シーケンスを選んでください。");
        return;
    }
    auto& seq = m_sheet.seqs[static_cast<size_t>(m_selSeq)];

    // ★フェーズ 1b: シーケンスのプロパティはインスペクタと同じ pg:: の 2 カラム
    if (pg::Begin("##SprSeqProps"))
    {
        char nameBuf[64];
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", seq.name.c_str());
        if (pg::InputText("名前", nameBuf, sizeof(nameBuf))) seq.name = nameBuf;

        pg::Float("fps", &seq.fps, 0.5f, 1.0f, 120.0f, "%.1f");
        pg::Combo("再生", &seq.mode, kModeNames, IM_ARRAYSIZE(kModeNames));

        char evBuf[96];
        std::snprintf(evBuf, sizeof(evBuf), "%s", seq.finishEvent.c_str());
        if (pg::InputText("完了イベント", evBuf, sizeof(evBuf), 0, nullptr, "単発再生の完了時に送るイベント名。空=なし"))
            seq.finishEvent = evBuf;
        pg::End();
    }

    ImGui::Separator();
    ImGui::Text("フレーム列 (%d)", static_cast<int>(seq.frames.size()));
    ImGui::SameLine();
    if (ImGui::SmallButton("全消し")) { seq.frames.clear(); seq.holds.clear(); }
    ImGui::SameLine();
    const bool hasHolds = seq.holds.size() == seq.frames.size() && !seq.frames.empty();
    if (ImGui::SmallButton(hasHolds ? "尺を均一に" : "コマ別の尺"))
    {
        if (hasHolds) seq.holds.clear();
        else          seq.holds.assign(seq.frames.size(), 1.0f);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("コマごとに表示時間の倍率を持たせる（溜めのある攻撃モーション用）");

    ImGui::BeginChild("##FrameList", ImVec2(0.0f, ui::Px(170.0f)), true);
    for (size_t i = 0; i < seq.frames.size(); ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        ImGui::Text("%2d:", static_cast<int>(i));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ui::Px(60.0f));
        int cell = seq.frames[i];
        if (ui::DragInt("##cell", &cell, 0.2f, 0, m_sheet.cols * m_sheet.rows - 1))
            seq.frames[i] = cell;
        if (seq.holds.size() == seq.frames.size())
        {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::Px(60.0f));
            ui::DragFloat("尺", &seq.holds[i], 0.05f, 0.0f, 20.0f, "%.2f");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("↑") && i > 0)
        {
            std::swap(seq.frames[i], seq.frames[i - 1]);
            if (seq.holds.size() == seq.frames.size()) std::swap(seq.holds[i], seq.holds[i - 1]);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("↓") && i + 1 < seq.frames.size())
        {
            std::swap(seq.frames[i], seq.frames[i + 1]);
            if (seq.holds.size() == seq.frames.size()) std::swap(seq.holds[i], seq.holds[i + 1]);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("×"))
        {
            seq.frames.erase(seq.frames.begin() + static_cast<ptrdiff_t>(i));
            if (i < seq.holds.size()) seq.holds.erase(seq.holds.begin() + static_cast<ptrdiff_t>(i));
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }
    if (seq.frames.empty()) ImGui::TextDisabled("(中央のシートをクリックしてコマを拾う)");
    ImGui::EndChild();

    // ---- プレビュー ----
    ImGui::Separator();
    ui::Checkbox("再生", &m_previewPlaying);
    ImGui::SameLine();
    if (ui::v2::Button("頭出し")) m_previewTime = 0.0f;
    ImGui::SameLine();
    ImGui::Text("尺 %.2fs", SpriteSeqDuration(seq));

    f32 texW = 0.0f, texH = 0.0f;
    const ImTextureID texId = ResolveTexture(assetsDir, m_sheet.texturePath, resources, srvHeap,
                                             cmdList, texW, texH);
    if (texId != 0 && !seq.frames.empty())
    {
        const SpriteUvRect uv = SpriteSeqUvAt(m_sheet, seq, m_previewTime);
        const f32 side = (std::min)(ui::Px(150.0f), (std::max)(ui::Px(60.0f), ImGui::GetContentRegionAvail().x - ui::Px(8.0f)));
        ImGui::Image(texId, ImVec2(side, side), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
        const i32 idx = SpriteSeqIndexAt(seq, m_previewTime);
        if (idx >= 0)
            ImGui::Text("コマ %d / %d (セル %d)", idx + 1, static_cast<int>(seq.frames.size()),
                        seq.frames[static_cast<size_t>(idx)]);
    }

    // ---- 選択エンティティへ適用 ----
    ImGui::Separator();
    const bool hasSel = ctx.selectedEntity != entt::null && reg.valid(ctx.selectedEntity);
    if (!hasSel || !m_doc.HasPath()) ImGui::BeginDisabled();
    if (ui::v2::Button("選択中のエンティティに割り当て", ImVec2(-1.0f, 0.0f)))
    {
        auto& sa = reg.get_or_emplace<SpriteAnimator>(ctx.selectedEntity);
        sa.sheetPath  = "spriteanim/" + fs::path(m_doc.Path()).filename().string();
        sa.currentSeq = seq.name;
        sa._time = 0.0f;
        sa._finished = false;
        m_statusMsg = "割り当てた: " + sa.currentSeq;
        m_statusFlash = 2.0f;
    }
    if (!hasSel || !m_doc.HasPath()) ImGui::EndDisabled();
    if (!m_doc.HasPath())
        ImGui::TextDisabled("※ 先に保存してからでないと割り当てられません");
}

} // namespace dx12e
