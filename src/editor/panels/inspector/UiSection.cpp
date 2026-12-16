// インスペクターの節: UICanvas, UIRect, UIImage, UIText, UIButton, UISlider, UIScrollView, UILayout, UIToggle, UIAnimator, UIAnimPlayer（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "ecs/components/UIAnimPlayer.h"
#include "ecs/components/UIAnimator.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UILayout.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"

namespace dx12e
{

// UICanvas（ゲーム内UIのルート。子孫の UIRect ツリーを Play 中に描画する）
void InspectorPanel::SecUICanvas(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UICanvas>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "UICanvas");
        bool removed = ComponentRemoveMenu<UICanvas>(reg, ctx, ctx.selectedEntity, "UICanvas");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiCanvasEdit);
            auto& cv = reg.get<UICanvas>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UICanvas"))
            {
                changed |= pg::Float("基準幅 Ref Width", &cv.refWidth, 1.0f, 1.0f, 16384.0f, "%.0f", &active,
                    "レイアウトの基準解像度。UI はこの解像度で設計し、実行時に画面へ合わせる");
                changed |= pg::Float("基準高さ Ref Height", &cv.refHeight, 1.0f, 1.0f, 16384.0f, "%.0f", &active);
                static const char* scaleModes[] = {
                    "等比スケール（中央寄せレターボックス）",
                    "実ピクセル（左上原点・等倍）",
                    "引き伸ばし（画面全体・余白なし）",
                };
                changed |= pg::Combo("スケールモード Scale Mode", &cv.scaleMode, scaleModes, 3,
                    "等比スケール: 基準解像度をアスペクト比を保って画面に収める（縦横比が違う画面では余白ができる）\n"
                    "実ピクセル: スケールせず左上原点の実ピクセルで配置する\n"
                    "引き伸ばし: 縦横を個別に伸縮して画面いっぱいに敷き詰める（余白ゼロ。HUD向け）");
                changed |= pg::Int("描画順 Sort Order", &cv.sortOrder, 1.0f, -100, 100, &active,
                    "キャンバス間の描画順（小さいほど奥）");
                changed |= pg::Checkbox("表示 Visible", &cv.visible,
                    "OFF: このキャンバス配下の UI をすべて描画しない");
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiCanvasEdit, changed, active, "UICanvas");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UICanvas)

// UIRect（UI レイアウトノード。アンカー＋オフセットで親矩形に追従する）
void InspectorPanel::SecUIRect(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIRect>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "UIRect");
        bool removed = ComponentRemoveMenu<UIRect>(reg, ctx, ctx.selectedEntity, "UIRect");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiRectEdit);
            auto& ur = reg.get<UIRect>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIRect"))
            {
                // ── アンカープリセット（Unity 風 4x4 = 9方位＋ストレッチ）──
                // 選択時は解決済み矩形（見た目の位置）を維持するよう offset を補正してから
                // anchorMin/Max を差し替える。親矩形サイズはキャンバス基準解像度で解決する。
                pg::Label("アンカー Anchor",
                    "親矩形のどこに追従するか。プリセット選択時は見た目の位置を保ったまま\n"
                    "アンカーとオフセットを再計算する。最下行/最右列はストレッチ");
                {
                    // 軸ごとの候補: {anchorMin, anchorMax}。0=左/上 0.5=中央 1=右/下 {0,1}=ストレッチ
                    static const float kAxis[4][2] = {
                        {0.0f, 0.0f}, {0.5f, 0.5f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
                    static const char* kColName[4] = {"左", "中央", "右", "横ストレッチ"};
                    static const char* kRowName[4] = {"上", "中央", "下", "縦ストレッチ"};

                    DirectX::XMFLOAT2 pMin{0.0f, 0.0f};
                    DirectX::XMFLOAT2 pMax{1920.0f, 1080.0f};   // UI ツリー外は既定値で近似
                    uiedit::ResolveUiParentRectPx(reg, ctx.selectedEntity, pMin, pMax);
                    const float pw = pMax.x - pMin.x;
                    const float ph = pMax.y - pMin.y;

                    ImGui::PushID("AnchorPreset");
                    auto* dl = ImGui::GetWindowDrawList();
                    const float cell = ImGui::GetFrameHeight();
                    for (int row = 0; row < 4; ++row)
                    {
                        for (int col = 0; col < 4; ++col)
                        {
                            if (col) ImGui::SameLine(0.0f, ui::Px(3.0f));
                            ImGui::PushID(row * 4 + col);
                            const bool current =
                                std::fabs(ur.anchorMin.x - kAxis[col][0]) < 1e-4f &&
                                std::fabs(ur.anchorMax.x - kAxis[col][1]) < 1e-4f &&
                                std::fabs(ur.anchorMin.y - kAxis[row][0]) < 1e-4f &&
                                std::fabs(ur.anchorMax.y - kAxis[row][1]) < 1e-4f;
                            if (ui::v2::Button("##anchor", ImVec2(cell, cell)))
                            {
                                // 見た目の位置を維持: 新旧アンカー差 × 親サイズぶん offset を補正
                                ur.offsetMin.x += pw * (ur.anchorMin.x - kAxis[col][0]);
                                ur.offsetMax.x += pw * (ur.anchorMax.x - kAxis[col][1]);
                                ur.offsetMin.y += ph * (ur.anchorMin.y - kAxis[row][0]);
                                ur.offsetMax.y += ph * (ur.anchorMax.y - kAxis[row][1]);
                                ur.anchorMin = {kAxis[col][0], kAxis[row][0]};
                                ur.anchorMax = {kAxis[col][1], kAxis[row][1]};
                                changed = true;
                            }
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("%s・%s", kRowName[row], kColName[col]);

                            // ミニ図: 外枠=親矩形、塗り=アンカーの位置/範囲
                            const ImVec2 bmin = ImGui::GetItemRectMin();
                            const ImVec2 bmax = ImGui::GetItemRectMax();
                            dl->AddRect(ImVec2(bmin.x + ui::Px(2.0f), bmin.y + ui::Px(2.0f)),
                                        ImVec2(bmax.x - ui::Px(2.0f), bmax.y - ui::Px(2.0f)),
                                        ImGui::GetColorU32(ImGuiCol_TextDisabled));
                            const float innerW = bmax.x - bmin.x - ui::Px(6.0f);
                            const float innerH = bmax.y - bmin.y - ui::Px(6.0f);
                            float x0 = bmin.x + ui::Px(3.0f) + innerW * kAxis[col][0];
                            float x1 = bmin.x + ui::Px(3.0f) + innerW * kAxis[col][1];
                            float y0 = bmin.y + ui::Px(3.0f) + innerH * kAxis[row][0];
                            float y1 = bmin.y + ui::Px(3.0f) + innerH * kAxis[row][1];
                            const float dot = ui::Px(2.0f);   // 点アンカーの最低表示幅（半分）
                            if (x1 - x0 < dot * 2.0f) { const float c = (x0 + x1) * 0.5f; x0 = c - dot; x1 = c + dot; }
                            if (y1 - y0 < dot * 2.0f) { const float c = (y0 + y1) * 0.5f; y0 = c - dot; y1 = c + dot; }
                            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1),
                                ImGui::GetColorU32(current ? theme::Accent
                                                           : ImGui::GetStyleColorVec4(ImGuiCol_Text)));
                            ImGui::PopID();
                        }
                    }
                    ImGui::PopID();
                }

                // ── 配置テンプレ（9 方位）: アンカー + 位置を同時スナップ ──
                // アンカープリセットが「アンカーだけ変える（見た目は保つ）」のに対し、こちらは
                // 要素そのものを親矩形のその方位へピッタリ寄せる（Unity の Alt+プリセット相当）。
                pg::Label("配置 Placement",
                    "要素を親矩形の 9 方位へスナップ配置する。アンカーも同時に設定されるので\n"
                    "解像度が変わってもその方位に追従する（サイズは維持）");
                {
                    static const char* kPlaceLabels[3][3] = {
                        {"\xe2\x86\x96", "\xe2\x86\x91", "\xe2\x86\x97"},   // ↖ ↑ ↗
                        {"\xe2\x86\x90", "\xe2\x97\x8f", "\xe2\x86\x92"},   // ← ● →
                        {"\xe2\x86\x99", "\xe2\x86\x93", "\xe2\x86\x98"},   // ↙ ↓ ↘
                    };
                    static const char* kPlaceNames[3][3] = {
                        {"左上", "上", "右上"},
                        {"左",   "中央", "右"},
                        {"左下", "下", "右下"},
                    };
                    ImGui::PushID("UiPlacement");
                    const float cell = ImGui::GetFrameHeight() + ui::Px(4.0f);
                    for (int row = 0; row < 3; ++row)
                    {
                        for (int col = 0; col < 3; ++col)
                        {
                            if (col) ImGui::SameLine(0.0f, ui::Px(3.0f));
                            ImGui::PushID(row * 3 + col);
                            if (ui::v2::Button(kPlaceLabels[row][col], ImVec2(cell, cell)))
                            {
                                if (uiedit::ApplyUiPlacement(reg, ctx.selectedEntity, col, row))
                                    changed = true;
                            }
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("%s に配置", kPlaceNames[row][col]);
                            ImGui::PopID();
                        }
                    }
                    ImGui::PopID();
                }

                changed |= pg::Float2("アンカー Min", &ur.anchorMin.x, 0.005f, 0.0f, 1.0f, "%.3f", &active,
                    "親矩形内の正規化位置（0=左/上 1=右/下）。直接編集では位置補正しない");
                changed |= pg::Float2("アンカー Max", &ur.anchorMax.x, 0.005f, 0.0f, 1.0f, "%.3f", &active);
                changed |= pg::Float2("ピボット Pivot", &ur.pivot.x, 0.005f, 0.0f, 1.0f, "%.3f", &active,
                    "位置 Position が指す自分の基準点（0.5,0.5=中心）");

                const bool anchorsMatch =
                    std::fabs(ur.anchorMax.x - ur.anchorMin.x) < 1e-4f &&
                    std::fabs(ur.anchorMax.y - ur.anchorMin.y) < 1e-4f;
                if (anchorsMatch)
                {
                    // アンカー一致: 位置(px)＋サイズ(px)で編集（offset へ換算して保持）
                    DirectX::XMFLOAT2 size{ur.offsetMax.x - ur.offsetMin.x,
                                           ur.offsetMax.y - ur.offsetMin.y};
                    DirectX::XMFLOAT2 pos{ur.offsetMin.x + size.x * ur.pivot.x,
                                          ur.offsetMin.y + size.y * ur.pivot.y};
                    bool rectCh = false;
                    rectCh |= pg::Float2("位置 Position", &pos.x, 1.0f, 0.0f, 0.0f, "%.0f", &active,
                        "アンカー点からのピボット位置(px)");
                    rectCh |= pg::Float2("サイズ Size", &size.x, 1.0f, 0.0f, 32768.0f, "%.0f", &active);
                    if (rectCh)
                    {
                        ur.offsetMin = {pos.x - size.x * ur.pivot.x,
                                        pos.y - size.y * ur.pivot.y};
                        ur.offsetMax = {pos.x + size.x * (1.0f - ur.pivot.x),
                                        pos.y + size.y * (1.0f - ur.pivot.y)};
                        changed = true;
                    }
                }
                else
                {
                    // ストレッチ: アンカー辺からのオフセット(px)を直接編集
                    changed |= pg::Float2("オフセット Min", &ur.offsetMin.x, 1.0f, 0.0f, 0.0f, "%.0f", &active,
                        "アンカー Min 点からのオフセット(px)");
                    changed |= pg::Float2("オフセット Max", &ur.offsetMax.x, 1.0f, 0.0f, 0.0f, "%.0f", &active,
                        "アンカー Max 点からのオフセット(px)");
                }

                changed |= pg::Checkbox("表示 Visible", &ur.visible,
                    "OFF: 自分と子孫を描画しない（ボタンも反応しない）");
                changed |= pg::Float("回転 Rotation", &ur.rotation, 0.5f, -360.0f, 360.0f,
                    "%.1f", &active,
                    "視覚回転（度・時計回り）。ピボット点回りに掛かり、子孫も一緒に回る。\n"
                    "レイアウトは軸平行のまま（回転中はリサイズ/アンカーハンドル非表示）。\n"
                    "UIScrollView ノード自身では無視される");
                changed |= pg::Float("スキュー Skew X", &ur.skewX, 0.5f, -85.0f, 85.0f,
                    "%.1f", &active,
                    "横方向の傾き（度）。平行四辺形のバナー/ボタンに（ペルソナ風の斜めUI）");
                changed |= pg::Checkbox("子をマスク Clip Children", &ur.clipChildren,
                    "ON: 子ツリーをこの矩形でクリップ（はみ出しを隠す）。ワイプ公開・\n"
                    "マーキー・ゲージ内スクロール用。このノード自身の回転/スキューは無効になる");

                pg::Label("視覚変形 Visual",
                    "レイアウト矩形は変えずに見た目だけ変える。回転/スキューと同じ扱いで、\n"
                    "UIAnimator や tween の実行時アニメとは掛け算で合流する");
                changed |= pg::Float("スケール X", &ur.scaleX, 0.005f, 0.0f, 10.0f, "%.3f", &active,
                    "ピボット点回りの拡縮。ピボット(0,0) なら左上を固定して伸びる（ゲージ向き）");
                changed |= pg::Float("スケール Y", &ur.scaleY, 0.005f, 0.0f, 10.0f, "%.3f", &active);
                changed |= pg::Float("アルファ Alpha", &ur.alpha, 0.005f, 0.0f, 1.0f, "%.3f", &active,
                    "自分と子孫にまとめて掛かるグループ透過。UIImage/UIText の色アルファとは別枠");
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiRectEdit, changed, active, "UIRect");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIRect)

// UIImage（UI の画像/単色矩形。UIButton があれば状態色が乗算される）
void InspectorPanel::SecUIImage(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIImage>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "UIImage");
        bool removed = ComponentRemoveMenu<UIImage>(reg, ctx, ctx.selectedEntity, "UIImage");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiImageEdit);
            auto& img = reg.get<UIImage>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIImage"))
            {
                char buf[256] = {};
                size_t n = img.texturePath.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                if (pg::InputText("テクスチャ Texture", buf, sizeof(buf), 0, &active,
                    "assets 相対パス。空なら単色塗り矩形。アセットブラウザから D&D で割当可。\n"
                    "ロードに失敗した場合は単色矩形で代替表示される"))
                { img.texturePath = buf; changed = true; }

                // アセットブラウザからの D&D（テクスチャのみ受理、assets 相対パスへ変換）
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
                            img.texturePath = (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;
                            changed = true;
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                changed |= pg::Color4("色 Color", &img.color.x);
                {
                    static const char* shapes[] = {"矩形", "楕円", "リング(枠円)", "ダイヤ",
                                                   "六角形", "三角形(上向き)"};
                    changed |= pg::Combo("形状 Shape", &img.shape, shapes, IM_ARRAYSIZE(shapes),
                        "矩形以外は角丸/9スライス無効。テクスチャは形で切り抜かれる\n"
                        "（丸アイコン等）。リングは単色専用の帯円（円形ゲージ向き）");
                }
                if (img.shape == 2)
                    changed |= pg::Float("リング太さ Ring Thickness", &img.ringThickness,
                        0.25f, 1.0f, 512.0f, "%.1f", &active, "帯の太さ（キャンバスpx）");
                changed |= pg::Float2("UV Min", &img.uvMin.x, 0.005f, -64.0f, 64.0f, "%.3f", &active);
                changed |= pg::Float2("UV Max", &img.uvMax.x, 0.005f, -64.0f, 64.0f, "%.3f", &active,
                    "1 を超えるとタイル繰り返し（パターン背景。ストライプ/ドット等）");
                changed |= pg::Float2("UVスクロール UV Scroll", &img.uvScroll.x, 0.01f,
                    -32.0f, 32.0f, "%.2f", &active,
                    "uv/秒。タイル(UV Max>1)と併用で流れるパターンに\n"
                    "（警告帯/コンベア/背景ストライプ）。9スライスでは無効");
                // ★UISystem.cpp:1050 の分岐をそのまま画面に出す。
                //   これまで注記は animFrames のツールチップにしか無く、
                //   UV を触っている人は animFrames にホバーしない。
                {
                    const bool nineSlice = img.sliceBorder.x > 0.0f || img.sliceBorder.y > 0.0f
                                        || img.sliceBorder.z > 0.0f || img.sliceBorder.w > 0.0f;
                    const bool flipbookLive = img.animFrames > 0 && !nineSlice && img.shape == 0;
                    if (flipbookLive)
                        WarnRow("連番アニメ中のため UV Min/Max・UVスクロールは無視されます");
                    else if (img.animFrames > 0)
                        WarnRow("連番アニメは %s では動きません（UV はそのまま使われます）",
                                nineSlice ? "9スライス有効中" : "矩形以外の形状");
                    else if (nineSlice && (img.uvScroll.x != 0.0f || img.uvScroll.y != 0.0f))
                        WarnRow("9スライス有効中は UVスクロールが効きません");
                }
                // 連番アニメ（スプライトシート）。エディタ中もプレビュー再生される
                changed |= pg::Int("連番フレーム数 animFrames", &img.animFrames, 1.0f, 0, 1024, &active,
                    "0=なし。1以上でテクスチャをコマ送り再生（爆発/ローディング/アイコン点滅）。\n"
                    "有効中は UV Min/Max と UVスクロールは無視される。9スライス/矩形以外の形状では無効");
                if (img.animFrames > 0)
                {
                    changed |= pg::Float("速度 animFps", &img.animFps, 0.1f, 0.0f, 120.0f, "%.1f", &active);
                    changed |= pg::Int("列数 animCols", &img.animCols, 1.0f, 0, 1024, &active,
                        "0=animFrames と同じ（横1行ストリップ）");
                    changed |= pg::Int("開始行 animRow", &img.animRow, 1.0f, 0, 1024, &active);
                    changed |= pg::Int("総行数 animRows", &img.animRows, 1.0f, 0, 1024, &active,
                        "0=自動（開始行 + ceil(animFrames/animCols)）");
                    static const char* uiAnimModes[] = {"ループ", "単発(最後で停止)", "往復(ピンポン)"};
                    changed |= pg::Combo("再生モード animMode", &img.animMode, uiAnimModes,
                        IM_ARRAYSIZE(uiAnimModes),
                        "単発=1回きりの演出。往復=0→末尾→0 の呼吸アニメ");
                }
                changed |= pg::FloatN("9スライス境界 Slice Border", &img.sliceBorder.x, 4, 0.5f,
                    0.0f, 4096.0f, "%.0f", &active,
                    "元テクスチャ上の境界px（左,上,右,下）。全0で無効。\n"
                    "角は固定サイズのまま、辺と中央だけ引き伸ばして描画する");
                changed |= pg::Float("角丸半径 Corner Radius", &img.cornerRadius, 0.5f, 0.0f, 1024.0f,
                    "%.0f", &active, "単色矩形（テクスチャ未指定）のときのみ有効");
                changed |= pg::Checkbox("クリックを遮る Raycast Block", &img.raycastBlock,
                    "ON: この画像が背後にあるボタンへのクリック/ホバーを遮る（Unity の raycastTarget 相当）。\n"
                    "OFF: クリックを素通しする（装飾用オーバーレイ向け）");
                changed |= pg::Float("表示割合 Fill Amount", &img.fillAmount, 0.005f, 0.0f, 1.0f,
                    "%.3f", &active,
                    "0〜1 の割合だけ表示する（HPバー/ゲージ用）。1=全表示、0=非表示。\n"
                    "Lua からは scene:setUiFill(entity, amount) で更新できる");
                {
                    static const char* fillDirs[] = {"左から", "右から", "下から", "上から",
                                                     "放射(時計回り)", "放射(反時計回り)"};
                    changed |= pg::Combo("Fill 方向 Fill Dir", &img.fillDir, fillDirs, IM_ARRAYSIZE(fillDirs),
                        "Fill Amount が増えるとき、どの端から現れていくか。\n"
                        "放射=中心からの角度掃引（クールダウン円。矩形にも効く）");
                }
                if (img.fillDir >= 4 || img.shape == 2)
                    changed |= pg::Float("Fill 開始角 Fill Origin", &img.fillOrigin, 1.0f,
                        -360.0f, 360.0f, "%.0f", &active,
                        "放射 fill の開始角（度）。0=真上、時計回り正");
                if (img.shape == 0 && img.fillDir <= 3)
                {
                    changed |= pg::Int("分割数 Segments", &img.segments, 0.1f, 0, 64, &active,
                        "0以外で fill 軸と直交する区切り線を重ねて「n分割チャンクゲージ」に\n"
                        "（スタミナ/弾数）。矩形+線形 fill 専用");
                    if (img.segments > 1)
                    {
                        changed |= pg::Float("区切り太さ Segment Gap", &img.segmentGap,
                            0.25f, 0.5f, 64.0f, "%.1f", &active, "キャンバスpx");
                        changed |= pg::Color4("区切り色 Segment Color", &img.segmentColor.x);
                    }
                }

                pg::Label("グラデーション Gradient",
                    "色 Color → 終端色 の線形グラデーション。テクスチャ/9スライス/角丸にも掛かる");
                {
                    static const char* gradDirs[] = {"なし", "横(左→右)", "縦(上→下)",
                                                     "斜め(左上→右下)", "放射(中心→外)"};
                    changed |= pg::Combo("方向 Gradient Dir", &img.gradientDir,
                                         gradDirs, IM_ARRAYSIZE(gradDirs));
                }
                if (img.gradientDir > 0)
                {
                    changed |= pg::Color4("終端色 Gradient Color 2", &img.gradientColor2.x);
                    if (img.gradientDir != 4)
                        changed |= pg::Float("グロス速度 Scroll Speed", &img.gradientScrollSpeed,
                            0.05f, -10.0f, 10.0f, "%.2f", &active,
                            "0以外で静的グラデの代わりに終端色の光帯がグラデ方向へ流れる\n"
                            "（ガチャボタンの光沢流し）。周回数/秒。負値で逆方向、0 で静的グラデ");
                }

                pg::Label("縁取り Outline", "枠線。角丸にも追従する");
                changed |= pg::Float("太さ Outline Width", &img.outlineWidth, 0.25f, 0.0f, 64.0f,
                    "%.1f", &active, "キャンバスpx。0 で無効");
                if (img.outlineWidth > 0.0f)
                {
                    changed |= pg::Color4("縁取り色 Outline Color", &img.outlineColor.x);
                    if (img.shape == 0)
                    {
                        static const char* olStyles[] = {"実線", "破線",
                                                         "コーナーブラケット(四隅)"};
                        changed |= pg::Combo("スタイル Outline Style", &img.outlineStyle,
                            olStyles, IM_ARRAYSIZE(olStyles),
                            "破線/ブラケットは矩形専用・角丸無視。ブラケットは SF/照準 HUD の定番");
                        if (img.outlineStyle != 0)
                            changed |= pg::Float("破線長/腕長 Dash", &img.outlineDash,
                                0.5f, 2.0f, 256.0f, "%.0f", &active,
                                "破線=1区切りの長さ / ブラケット=腕の長さ（キャンバスpx）");
                    }
                }

                pg::Label("影 Drop Shadow",
                    "矩形近似のドロップシャドウ（テクスチャの形は反映しない）。色のαが 0 で無効");
                changed |= pg::Color4("影色 Shadow Color", &img.shadowColor.x);
                if (img.shadowColor.w > 0.0f)
                {
                    changed |= pg::Float2("影オフセット Shadow Offset", &img.shadowOffset.x,
                                          0.25f, 0.0f, 0.0f, "%.1f", &active, "キャンバスpx");
                    changed |= pg::Float("影ぼかし Shadow Softness", &img.shadowSoftness,
                                         0.25f, 0.0f, 64.0f, "%.1f", &active,
                                         "外へ広がるぼかし量(px)。0 でシャープな影");
                }
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiImageEdit, changed, active, "UIImage");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIImage)

// UIText（UI テキスト。ImGui 共有フォントのスケール描画）
void InspectorPanel::SecUIText(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIText>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "UIText");
        bool removed = ComponentRemoveMenu<UIText>(reg, ctx, ctx.selectedEntity, "UIText");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiTextEdit);
            auto& txt = reg.get<UIText>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIText"))
            {
                char buf[1024] = {};
                size_t n = txt.text.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                pg::Label("テキスト Text");
                if (ImGui::InputTextMultiline("##uiTextValue", buf, sizeof(buf),
                                              ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 4.0f)))
                { txt.text = buf; changed = true; }
                active |= ImGui::IsItemActive();

                changed |= pg::Float("フォントサイズ Font Size", &txt.fontSize, 0.5f, 4.0f, 512.0f,
                                     "%.0f", &active, "キャンバス基準解像度でのpx。実行時にスケールされる");
                changed |= pg::Color4("色 Color", &txt.color.x);
                static const char* alignHItems[] = {"左", "中央", "右"};
                static const char* alignVItems[] = {"上", "中央", "下"};
                changed |= pg::Combo("水平整列 Align H", &txt.alignH, alignHItems, 3);
                changed |= pg::Combo("垂直整列 Align V", &txt.alignV, alignVItems, 3);
                changed |= pg::Checkbox("折り返し Wrap", &txt.wrap, "ON: UIRect の幅で折り返す");

                // カスタムフォント（assets 相対 .ttf/.otf。アセットブラウザから D&D 可）
                {
                    char fbuf[256] = {};
                    size_t fn = txt.fontPath.copy(fbuf, sizeof(fbuf) - 1);
                    fbuf[fn] = '\0';
                    if (pg::InputText("フォント Font", fbuf, sizeof(fbuf), 0, &active,
                        "assets 相対の .ttf/.otf。空なら既定フォント（Yu Gothic）。\n"
                        "アセットブラウザから D&D で割当可。ロード失敗は既定フォントで表示"))
                    { txt.fontPath = fbuf; changed = true; }
                    if (ImGui::BeginDragDropTarget())
                    {
                        if (const ImGuiPayload* payload =
                                ImGui::AcceptDragDropPayload(AssetBrowserPanel::kDragDropPayloadType))
                        {
                            const char* droppedPath = static_cast<const char*>(payload->Data);
                            namespace fs = std::filesystem;
                            std::string ext = fs::path(droppedPath).extension().string();
                            for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                            if (ext == ".ttf" || ext == ".otf")
                            {
                                std::string abs = fs::path(droppedPath).lexically_normal().string();
                                std::string base = fs::path(m_assetsDir).lexically_normal().string();
                                std::replace(abs.begin(), abs.end(), '\\', '/');
                                std::replace(base.begin(), base.end(), '\\', '/');
                                txt.fontPath = (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;
                                changed = true;
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                }

                pg::Label("縁取り Outline", "8方位の重ね描き。ゲームUIの可読性の要");
                changed |= pg::Float("太さ Outline Width", &txt.outlineWidth, 0.25f, 0.0f, 16.0f,
                    "%.1f", &active, "キャンバスpx。0 で無効");
                if (txt.outlineWidth > 0.0f)
                    changed |= pg::Color4("縁取り色 Outline Color", &txt.outlineColor.x);

                pg::Label("影 Shadow", "1オフセットの落ち影。色のαが 0 で無効");
                changed |= pg::Color4("影色 Shadow Color", &txt.shadowColor.x);
                if (txt.shadowColor.w > 0.0f)
                    changed |= pg::Float2("影オフセット Shadow Offset", &txt.shadowOffset.x,
                                          0.25f, 0.0f, 0.0f, "%.1f", &active, "キャンバスpx");

                changed |= pg::Float("タイプライター Typewriter", &txt.typewriterSpeed,
                    0.5f, 0.0f, 200.0f, "%.0f", &active,
                    "文字/秒。0 で無効(即全表示)。Play 中に1文字ずつ現れる(日本語も1文字ずつ)。\n"
                    "Lua: scene:setUiText で文字列を変えると先頭から再生し直す。\n"
                    "scene:setUiTypewriter(e,速度) / scene:isUiTypewriterDone(e) も使える");

                changed |= pg::Float("字間 Letter Spacing", &txt.letterSpacing, 0.1f,
                    -32.0f, 64.0f, "%.1f", &active,
                    "文字の間隔(px)。負で詰める。0以外で1文字ずつ描くモードに\n"
                    "（折り返し Wrap とは非両立 = Wrap 優先）。タイトルの字間広げに");
                {
                    static const char* charAnims[] = {"なし", "ウェーブ(上下うねり)",
                                                      "ジッター(ガタガタ)", "レインボー(色相回転)"};
                    changed |= pg::Combo("文字アニメ Char Anim", &txt.charAnim,
                        charAnims, IM_ARRAYSIZE(charAnims),
                        "1文字ずつ動く/色が変わる にぎやかしテキスト。Wrap とは非両立");
                }
                if (txt.charAnim == 1 || txt.charAnim == 2)
                    changed |= pg::Float("アニメ振幅 Amount", &txt.charAnimAmount, 0.1f,
                        0.0f, 64.0f, "%.1f", &active, "上下/ガタつきの振幅(px)");
                if (txt.charAnim != 0)
                    changed |= pg::Float("アニメ速度 Speed", &txt.charAnimSpeed, 0.05f,
                        0.0f, 20.0f, "%.2f", &active, "周波数(Hz)");
                {
                    static const char* tGradDirs[] = {"なし", "横(左→右)", "縦(上→下)"};
                    changed |= pg::Combo("グラデ Text Gradient", &txt.gradientDir,
                        tGradDirs, IM_ARRAYSIZE(tGradDirs),
                        "本体のみの2色グラデ（縁取り/影には掛からない）。金色タイトル等");
                }
                if (txt.gradientDir > 0)
                    changed |= pg::Color4("グラデ終端色 Gradient Color 2", &txt.gradientColor2.x);

                changed |= pg::Checkbox("リッチテキスト Rich", &txt.rich,
                    "ON: テキスト内のタグをスパン装飾として解釈（入れ子なし。閉じ忘れは文末まで）:\n"
                    "  [c=RRGGBB]色[/c]  [wave]うねり[/wave]  [shake]震え[/shake]  [rainbow]虹[/rainbow]\n"
                    "アニメの振幅/速度は上の Char Anim 設定を流用。不正・未知のタグはそのまま表示。\n"
                    "Wrap とは非両立（Wrap 優先で無効）。テキストグラデは rich では無効");
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiTextEdit, changed, active, "UIText");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIText)

// UIButton（クリックで events へ emit。同一エンティティの UIImage を状態色でティント）
void InspectorPanel::SecUIButton(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIButton>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "UIButton");
        bool removed = ComponentRemoveMenu<UIButton>(reg, ctx, ctx.selectedEntity, "UIButton");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiButtonEdit);
            auto& btn = reg.get<UIButton>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIButton"))
            {
                char buf[128] = {};
                size_t n = btn.onClickEvent.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                if (pg::InputText("クリックイベント名 On Click", buf, sizeof(buf), 0, &active,
                    "クリック確定時に events へ emit するイベント名。空なら発火しない。\n"
                    "Lua 側は events:on(\"イベント名\", function(e) ... end) で受ける"))
                { btn.onClickEvent = buf; changed = true; }

                changed |= pg::Color4("通常色 Normal", &btn.normalColor.x);
                changed |= pg::Color4("ホバー色 Hover", &btn.hoverColor.x);
                changed |= pg::Color4("押下色 Pressed", &btn.pressedColor.x);
                changed |= pg::Checkbox("操作可能 Interactable", &btn.interactable,
                    "OFF: 入力を受け付けず通常色で固定");

                pg::Group("効果音");
                {
                    char sbuf[256] = {};
                    size_t sn = btn.hoverSound.copy(sbuf, sizeof(sbuf) - 1);
                    sbuf[sn] = '\0';
                    if (pg::InputText("ホバー音 Hover SFX", sbuf, sizeof(sbuf), 0, &active,
                        "カーソル/フォーカスが乗った瞬間に 1 回鳴らす wav\n"
                        "(AudioSource のクリップと同じ assets 相対パス。空=鳴らさない)"))
                    { btn.hoverSound = sbuf; changed = true; }
                    sn = btn.clickSound.copy(sbuf, sizeof(sbuf) - 1);
                    sbuf[sn] = '\0';
                    if (pg::InputText("クリック音 Click SFX", sbuf, sizeof(sbuf), 0, &active,
                        "クリック確定(ボタン上で離した)時に 1 回鳴らす wav"))
                    { btn.clickSound = sbuf; changed = true; }
                }
                pg::End();
            }
            if (!reg.all_of<UIImage>(ctx.selectedEntity))
                WarnText("状態色の反映には同一エンティティの UIImage が必要");
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiButtonEdit, changed, active, "UIButton");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIButton)

// UISlider（トラック+つまみを自前描画。値変更で onChangeEvent を emit）
void InspectorPanel::SecUISlider(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UISlider>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entUi : 0, "UISlider");
        bool removed = ComponentRemoveMenu<UISlider>(reg, ctx, ctx.selectedEntity, "UISlider");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiSliderEdit);
            auto& sld = reg.get<UISlider>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UISlider"))
            {
                changed |= pg::Float("値 Value", &sld.value, 0.005f,
                                     std::min(sld.minValue, sld.maxValue),
                                     std::max(sld.minValue, sld.maxValue), "%.3f", &active,
                    "現在値(実値)。Play 中はドラッグ操作で変わる。\n"
                    "Lua: scene:getUiSlider(e) / scene:setUiSlider(e, v)");
                changed |= pg::Float("最小 Min", &sld.minValue, 0.01f, 0.0f, 0.0f, "%.3f", &active);
                changed |= pg::Float("最大 Max", &sld.maxValue, 0.01f, 0.0f, 0.0f, "%.3f", &active);
                changed |= pg::Float("刻み Step", &sld.step, 0.01f, 0.0f, 0.0f, "%.3f", &active,
                    "0 = 連続。0.1 なら 0.1 刻みにスナップ");

                char buf[128] = {};
                size_t n = sld.onChangeEvent.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                if (pg::InputText("変更イベント名 On Change", buf, sizeof(buf), 0, &active,
                    "値が変わった時に events へ emit するイベント名(空なら発火しない)。\n"
                    "Lua 側: events:on(\"名前\", function(e) e.value が実値 end)"))
                { sld.onChangeEvent = buf; changed = true; }

                changed |= pg::Color4("トラック色 Track", &sld.trackColor.x);
                changed |= pg::Color4("塗り色 Fill", &sld.fillColor.x);
                changed |= pg::Color4("つまみ色 Knob", &sld.knobColor.x);
                changed |= pg::Checkbox("操作可能 Interactable", &sld.interactable);
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiSliderEdit, changed, active, "UISlider");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UISlider)

// UIScrollView（子をクリップ + ホイール/ドラッグスクロール。子は階層ツリーでぶら下げる）
void InspectorPanel::SecUIScrollView(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIScrollView>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entUi : 0, "UIScrollView");
        bool removed = ComponentRemoveMenu<UIScrollView>(reg, ctx, ctx.selectedEntity, "UIScrollView");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiScrollEdit);
            auto& sv = reg.get<UIScrollView>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIScrollView"))
            {
                changed |= pg::Checkbox("縦スクロール Vertical", &sv.vertical);
                changed |= pg::Checkbox("横スクロール Horizontal", &sv.horizontal);
                changed |= pg::Float("位置 Y Scroll", &sv.scrollY, 1.0f, 0.0f, 100000.0f, "%.0f", &active,
                    "現在のスクロール量(px)。Play 中はホイールで変わる。\n"
                    "コンテンツ量に合わせて自動でクランプされる");
                if (sv.horizontal)
                    changed |= pg::Float("位置 X Scroll", &sv.scrollX, 1.0f, 0.0f, 100000.0f, "%.0f", &active);
                changed |= pg::Float("ホイール速度 Wheel", &sv.wheelSpeed, 1.0f, 4.0f, 400.0f, "%.0f", &active,
                    "ホイール1ノッチで進む量(px)");
                changed |= pg::Checkbox("ドラッグ操作 Drag Scroll", &sv.dragScroll,
                    "ON: ドラッグ/フリック(慣性)でもスクロールできる(タッチUI風)。\n"
                    "6px 超えてドラッグするとリスト内ボタンの押下はキャンセルされ、\n"
                    "スクロールしてもクリック誤発火しない");
                changed |= pg::Float("慣性減衰 Flick Decay", &sv.flickDecay, 0.1f, 0.0f, 20.0f, "%.1f", &active,
                    "フリック慣性の指数減衰率(/秒)。大きいほどすぐ止まる。\n"
                    "0 = 慣性なし(離した瞬間停止)");
                changed |= pg::Checkbox("バー表示 Show Bar", &sv.showBar);
                changed |= pg::Color4("バー色 Bar Color", &sv.barColor.x);
                pg::End();
            }
            ImGui::TextDisabled("コンテンツ実測: %.0f x %.0f px", sv._contentW, sv._contentH);
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiScrollEdit, changed, active, "UIScrollView");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIScrollView)

// UILayout（自動レイアウト: 直下の子へセル矩形を順に配る）
void InspectorPanel::SecUILayout(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UILayout>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entUi : 0, "UILayout");
        bool removed = ComponentRemoveMenu<UILayout>(reg, ctx, ctx.selectedEntity, "UILayout");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiLayoutEdit);
            auto& lay = reg.get<UILayout>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UILayout"))
            {
                static const char* modes[] = {"縦積み VBox", "横並び HBox", "グリッド Grid"};
                changed |= pg::Combo("モード Mode", &lay.mode, modes, IM_ARRAYSIZE(modes),
                    "直下の子(UIRect 持ち)へセル矩形を順番に配る。手動 offset 計算なしで\n"
                    "メニュー列/ツールバー/インベントリが組める。子はセル内でアンカー解決\n"
                    "（全面ストレッチの子はセルいっぱいに広がる）");
                changed |= pg::Float("セル幅 Cell W", &lay.cellW, 1.0f, 0.0f, 4096.0f,
                    "%.0f", &active, "px。縦積み(VBox)では 0 = 親の内側いっぱい");
                changed |= pg::Float("セル高 Cell H", &lay.cellH, 1.0f, 0.0f, 4096.0f,
                    "%.0f", &active, "px。横並び(HBox)では 0 = 親の内側いっぱい");
                changed |= pg::Float("間隔 Spacing", &lay.spacing, 0.5f, 0.0f, 512.0f,
                    "%.0f", &active, "セル間の隙間(px)");
                changed |= pg::FloatN("余白 Padding", &lay.padding.x, 4, 0.5f, 0.0f, 512.0f,
                    "%.0f", &active, "内側余白(左,上,右,下 px)");
                if (lay.mode == 2)
                    changed |= pg::Int("列数 Grid Cols", &lay.gridCols, 0.1f, 1, 64, &active,
                        "グリッドの列数（行優先で左上から埋まる）");
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiLayoutEdit, changed, active, "UILayout");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UILayout)

// UIToggle（チェックボックス。クリックで isOn 反転 + onChangeEvent を emit）
void InspectorPanel::SecUIToggle(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIToggle>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entUi : 0, "UIToggle");
        bool removed = ComponentRemoveMenu<UIToggle>(reg, ctx, ctx.selectedEntity, "UIToggle");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiToggleEdit);
            auto& tgl = reg.get<UIToggle>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIToggle"))
            {
                changed |= pg::Checkbox("オン Is On", &tgl.isOn,
                    "現在の状態。Lua: scene:getUiToggle(e) / scene:setUiToggle(e, on)");

                char buf[128] = {};
                size_t n = tgl.onChangeEvent.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                if (pg::InputText("変更イベント名 On Change", buf, sizeof(buf), 0, &active,
                    "切替時に events へ emit するイベント名(空なら発火しない)。\n"
                    "Lua 側: events:on(\"名前\", function(e) e.value が 1/0 end)"))
                { tgl.onChangeEvent = buf; changed = true; }

                changed |= pg::Color4("箱色 Box", &tgl.boxColor.x);
                changed |= pg::Color4("チェック色 Check", &tgl.checkColor.x);
                changed |= pg::Checkbox("操作可能 Interactable", &tgl.interactable);
                pg::End();
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiToggleEdit, changed, active, "UIToggle");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIToggle)

// UIAnimator（UI の出現/ホバー/ループアニメ。Play 中のみ再生。効果は自分と子孫に掛かる）
void InspectorPanel::SecUIAnimator(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIAnimator>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entUi : 0, "UIAnimator");
        bool removed = ComponentRemoveMenu<UIAnimator>(reg, ctx, ctx.selectedEntity, "UIAnimator");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiAnimatorEdit);
            auto& an = reg.get<UIAnimator>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIAnimator"))
            {
                static const char* showAnims[] = {"なし", "フェード", "ポップ(拡大)",
                                                  "左から", "右から", "上から", "下から",
                                                  "スピン(回転入場)", "バウンド落下",
                                                  "フリップ(縦)", "シェイク入場",
                                                  "フリップ(横=扉/カード)"};
                static const char* easings[] = {"リニア", "イーズイン", "イーズアウト",
                                                "イン/アウト", "バック(勢い)", "バウンス", "弾性",
                                                "エクスポ(鋭い減速)", "インバック(溜め)",
                                                "イン/アウトバック", "クイント(強い減速)",
                                                "サイン(ゆったり)"};
                static const char* loops[] = {"なし", "浮遊(上下)", "パルス(拡縮)", "点滅",
                                              "スピン(連続回転)", "スウィング(揺れ)"};

                pg::Label("出現 Show",
                    "Play 開始時と Lua scene:showUi() で再生される出現アニメ。\n"
                    "scene:hideUi() は逆再生で消す");
                changed |= pg::Combo("出現アニメ Show Anim", &an.showAnim,
                                     showAnims, IM_ARRAYSIZE(showAnims));
                changed |= pg::Float("時間 Duration", &an.showDuration, 0.01f, 0.05f, 5.0f,
                                     "%.2f", &active);
                changed |= pg::Float("遅延 Delay", &an.showDelay, 0.01f, 0.0f, 10.0f, "%.2f", &active,
                    "再生開始までの秒。複数の UI をずらして順番に出すのに使う");
                changed |= pg::Combo("イージング Easing", &an.showEasing,
                                     easings, IM_ARRAYSIZE(easings));
                changed |= pg::Float("スライド距離 Slide", &an.slideOffset, 1.0f, 0.0f, 2000.0f,
                                     "%.0f", &active,
                                     "「〜から」系の移動距離 / バウンド落下の落下距離 / "
                                     "シェイク入場の振幅基準(px)");

                pg::Label("ホバー/押下 Hover",
                    "同一エンティティに UIButton がある時だけ効く（ボタンの気持ちよさ用）");
                changed |= pg::Float("ホバー拡大 Hover Scale", &an.hoverScale, 0.005f, 0.5f, 2.0f,
                                     "%.2f", &active);
                changed |= pg::Float("押下縮小 Press Scale", &an.pressScale, 0.005f, 0.5f, 2.0f,
                                     "%.2f", &active);
                changed |= pg::Float("追従速度 Speed", &an.hoverSpeed, 0.1f, 1.0f, 40.0f,
                                     "%.0f", &active, "大きいほどキビキビ反応する");

                pg::Label("ループ Loop", "常時再生されるループアニメ（注目させたい UI に）");
                changed |= pg::Combo("ループアニメ Loop Anim", &an.loopAnim,
                                     loops, IM_ARRAYSIZE(loops));
                changed |= pg::Float("速さ Speed (Hz)", &an.loopSpeed, 0.01f, 0.05f, 10.0f,
                                     "%.2f", &active);
                changed |= pg::Float("量 Amount", &an.loopAmount, 0.1f, 0.0f, 200.0f,
                                     "%.2f", &active, "浮遊=px / パルス・点滅=割合(0.05 = ±5%)");
                pg::End();
            }
            ImGui::TextDisabled("アニメは Play 中に再生されます（エディタ上は最終ポーズ）");
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiAnimatorEdit, changed, active, "UIAnimator");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIAnimator)

// UIAnimPlayer（タイムラインで作った .uianim クリップの再生器）
void InspectorPanel::SecUIAnimPlayer(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<UIAnimPlayer>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entUi : 0, "UIAnimPlayer");
        bool removed = ComponentRemoveMenu<UIAnimPlayer>(reg, ctx, ctx.selectedEntity, "UIAnimPlayer");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_uiAnimPlayerEdit);
            auto& pl = reg.get<UIAnimPlayer>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("UIAnimPlayer"))
            {
                changed |= pg::InputTextStr("クリップ Clip", pl.clipPath, &active,
                    "assets 相対の .uianim パス（例 uianim/menu_open.uianim）。\n"
                    "アセットブラウザからドラッグしてもかまいません");
                changed |= AcceptAssetPathDrop(pl.clipPath, ".uianim", m_assetsDir);
                changed |= pg::Checkbox("開始時に再生 Play On Start", &pl.playOnStart);
                changed |= pg::Checkbox("ループ Loop", &pl.loop,
                    "ON: クリップ側の設定に関わらずループする");
                changed |= pg::Float("速度 Speed", &pl.speed, 0.01f, -8.0f, 8.0f, "%.2f", &active,
                    "負の値で逆再生、0 で一時停止");
                changed |= pg::InputTextStr("完了イベント Finish Event", pl.finishEvent, &active,
                    "再生完了時に EventBus へ発火するイベント名（空=発火しない）");
                pg::End();
            }
            if (ui::v2::Button("UIアニメーションを開く"))
            {
                // ★フラグだけ立てると「前回開いていたクリップ」が出たままになる。
                //   気づかず編集して保存すると**無関係な .uianim を上書きする**。
                //   同じファイルの Material の Edit ボタン(:2844 付近)は
                //   pendingOpenMaterialPath を正しく渡しているので、これは設計ではなく漏れ。
                ctx.showAnimEditor = true;
                if (!pl.clipPath.empty())
                    ctx.pendingOpenUiAnimPath = m_assetsDir + pl.clipPath;
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_uiAnimPlayerEdit, changed, active,
                    "UIAnimPlayer");
        }
    }
}
INSPECTOR_LEGACY_DRAW(UIAnimPlayer)

} // namespace dx12e
