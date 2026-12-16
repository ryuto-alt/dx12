// インスペクターの節: Sprite2D, SpriteAnimator（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/SpriteAnimator.h"
#include "ecs/components/UIImage.h"
#include "editor/UiTokens.h"

namespace dx12e
{

// Sprite2D（ワールド/HUD スプライト）
void InspectorPanel::SecSprite2D(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<Sprite2D>(reg, ctx))
    {
        // コンソールのエラー行から飛んできたら、このコンポーネントと下の Shader 節を開く
        const bool revealSprite =
            RevealMatches(reg.get<Sprite2D>(ctx.selectedEntity).shaderPath);
        if (revealSprite) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Sprite2D");
        if (revealSprite) ImGui::SetScrollHereY(0.15f);
        bool removed = ComponentRemoveMenu<Sprite2D>(reg, ctx, ctx.selectedEntity, "Sprite2D");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_spriteEdit);
            auto& sp = reg.get<Sprite2D>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("Sprite2D"))
            {
                char buf[256] = {};
                size_t n = sp.texturePath.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                if (pg::InputText("テクスチャ Texture", buf, sizeof(buf), 0, &active))
                { sp.texturePath = buf; changed = true; }

                changed |= pg::Int("描画順 Layer", &sp.layer, 1.0f, -1000, 1000, &active);
                changed |= pg::Float2("サイズ Size", &sp.size.x, 0.01f, 0.0f, 100.0f, "%.2f", &active);
                changed |= pg::Float2("UV Min", &sp.uvMin.x, 0.005f, 0.0f, 1.0f, "%.3f", &active);
                changed |= pg::Float2("UV Max", &sp.uvMax.x, 0.005f, 0.0f, 1.0f, "%.3f", &active);
                // ★同じ注記が「アニメ」グループの下(animFrames の子項目の後)にもあるが、
                //   UV Min/Max を触っている人はそこまでスクロールしない。効かない値の
                //   すぐ隣に出す（ApplicationRender.cpp:854 が uvMin/uvMax を丸ごと上書きする）。
                if (sp.animFrames > 0)
                    WarnRow("animFrames>0 のため UV Min/Max は無視されます"
                            "（下の連番設定が UV を決めます）");
                changed |= pg::Color4("色 Color", &sp.color.x);

                pg::Group("配置");
                changed |= pg::Checkbox("ワールド空間 World Space", &sp.worldSpace,
                    "OFF: HUD 表示（画面固定）。位置は Transform の値をピクセル扱い");
                if (sp.worldSpace)
                {
                    changed |= pg::Checkbox("常にカメラを向く Billboard", &sp.billboard,
                        "OFF: Transform の回転どおりに固定表示（ギズモの R で回転可）\n"
                        "ON : 常にアクティブカメラの方を向く（回転は無視される）");
                }

                // フリップブック（スプライトシート）/ UVスクロール。エディタ中もプレビュー再生される
                // ※ ここでテーブルを閉じないこと。閉じた状態で pg::Group() を呼ぶと
                //   ImGui::TableNextRow() が null テーブルを触って即クラッシュする
                //   （Sprite2D を選ぶだけでエディタが落ちていた。超詳細診断以前の UI 自動テストで発覚）。
                pg::Group("アニメ");
                changed |= pg::Int("フレーム数 animFrames", &sp.animFrames, 1.0f, 0, 1024, &active);
                if (sp.animFrames > 0)
                {
                    changed |= pg::Float("速度 animFps", &sp.animFps, 0.1f, 0.0f, 120.0f, "%.1f", &active);
                    changed |= pg::Int("列数 animCols", &sp.animCols, 1.0f, 0, 1024, &active);
                    changed |= pg::Int("開始行 animRow", &sp.animRow, 1.0f, 0, 1024, &active);
                    changed |= pg::Int("総行数 animRows", &sp.animRows, 1.0f, 0, 1024, &active);
                    {
                        static const char* animModes[] = {"ループ", "単発(最後で停止)", "往復(ピンポン)"};
                        changed |= pg::Combo("再生モード animMode", &sp.animMode, animModes,
                            IM_ARRAYSIZE(animModes),
                            "単発=爆発/被弾など1回きりの演出。往復=0→末尾→0 の呼吸アニメ");
                    }
                    WarnRow("UV Min/Max は無視され、上の連番設定から自動で決まります");
                }
                else
                {
                    changed |= pg::Float("スクロールU scrollU", &sp.scrollU, 0.01f, -100.0f, 100.0f, "%.2f", &active);
                    changed |= pg::Float("スクロールV scrollV", &sp.scrollV, 0.01f, -100.0f, 100.0f, "%.2f", &active);
                }
                pg::End();
            }

            // カスタムシェーダー割当（worldSpace のスプライトのみ有効。MeshRendererの仕組みを踏襲するが
            // ルートシグネチャ/頂点フォーマットが異なるので互換性は無い＝別キャッシュ）。
            if (revealSprite) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
            if (IconHeader(nullptr, 0, "Shader##Sprite2D") && pg::Begin("Sprite2DShader"))
            {
                namespace fs = std::filesystem;
                std::string currentLabel = sp.shaderPath.empty() ? "既定 (Sprite)" : sp.shaderPath;
                pg::Label("シェーダー");
                if (ui::BeginCombo("##sprShader", currentLabel.c_str()))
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

                    if (ImGui::Selectable("既定 (Sprite)", sp.shaderPath.empty()))
                    { sp.shaderPath.clear(); changed = true; }
                    for (const auto& opt : options)
                    {
                        if (ImGui::Selectable(opt.c_str(), sp.shaderPath == opt))
                        { sp.shaderPath = opt; changed = true; }
                    }
                    if (options.empty())
                        ImGui::TextDisabled("(assets/shaders/ に自作シェーダーなし)");
                    ImGui::EndCombo();
                }
                {   // アセットブラウザから .hlsl を直接ドロップして割り当てる
                    std::string dropped;
                    if (assetdrop::AcceptShader(dropped, m_assetsDir + "shaders/"))
                    { sp.shaderPath = dropped; changed = true; }
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(".hlsl をここへドロップでも割り当てられます");
                if (!sp.shaderPath.empty())
                {
                    changed |= pg::Checkbox("アルファブレンド有効", &sp.shaderAlphaBlend,
                        "ON: シェーダーの alpha 出力を SrcAlpha/InvSrcAlpha でブレンド(DepthWrite OFF)。"
                        "OFF(既定): 不透明固定で alpha は無視される");
                    changed |= pg::Float("エフェクト値 effectValue", &sp.effectValue, 0.005f, 0.0f, 1.0f, "%.3f", &active,
                        "シェーダーへ渡す汎用の進捗/強度値(意味はシェーダー依存)。"
                        "Luaの scene:setSpriteEffect(e, value) で実行時にも変更可");
                    changed |= pg::Float4("パラメーター shaderParams", &sp.shaderParams.x, 0.01f, 0.0f, 0.0f, "%.3f", &active,
                        "シェーダーへ渡す汎用パラメーター4つ(意味はシェーダー依存)。HLSL側は VSIn/PSIn に "
                        "float4 params : TEXCOORD2; を足して読む。Luaの scene:setSpriteParams(e, x,y,z,w) でも変更可");
                }
                pg::End();
                ShaderIssueBox(sp.shaderPath, dx12e::shaderdiag::kIdSprite, "Sprite2D");
                if (!sp.worldSpace && !sp.shaderPath.empty())
                    WarnText("HUD スプライトはカスタムシェーダー未対応(worldSpaceのみ)");
            }

            EndEdit(reg, ctx, ctx.selectedEntity, m_spriteEdit, changed, active, "Sprite2D");
        }
    }
}
INSPECTOR_LEGACY_DRAW(Sprite2D)

// SpriteAnimator（.spranim シートの連番アニメ。Sprite2D / UIImage の UV を駆動する）
void InspectorPanel::SecSpriteAnimator(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<SpriteAnimator>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "SpriteAnimator");
        bool removed = ComponentRemoveMenu<SpriteAnimator>(reg, ctx, ctx.selectedEntity,
                                                           "SpriteAnimator");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_spriteAnimatorEdit);
            auto& sa = reg.get<SpriteAnimator>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("SpriteAnimator"))
            {
                changed |= pg::InputTextStr("シート Sheet", sa.sheetPath, &active,
                    "assets 相対の .spranim パス（例 spriteanim/player.spranim）");
                changed |= AcceptAssetPathDrop(sa.sheetPath, ".spranim", m_assetsDir);
                changed |= pg::InputTextStr("シーケンス Sequence", sa.currentSeq, &active,
                    "再生するシーケンス名（空 = シートの先頭）。Lua は entity:playSprite(\"run\")");
                changed |= pg::Checkbox("開始時に再生 Play On Start", &sa.playOnStart);
                changed |= pg::Float("速度 Speed", &sa.speed, 0.01f, 0.0f, 8.0f, "%.2f", &active);
                changed |= pg::Checkbox("テクスチャも反映 Apply Texture", &sa.applyTexture,
                    "ON: シートの texture を Sprite2D/UIImage の texturePath へも書き込む");
                pg::End();
            }
            if (!reg.any_of<Sprite2D, UIImage>(ctx.selectedEntity))
                ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnA),
                                   "Sprite2D か UIImage が無いと何も表示されません");
            if (ui::v2::Button("スプライトシートを開く"))
            {
                ctx.showSpriteSheetEditor = true;   // ↑と同じ理由でパスも渡す
                if (!sa.sheetPath.empty())
                    ctx.pendingOpenSpriteSheetPath = m_assetsDir + sa.sheetPath;
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_spriteAnimatorEdit, changed, active,
                    "SpriteAnimator");
        }
    }
}
INSPECTOR_LEGACY_DRAW(SpriteAnimator)

} // namespace dx12e
