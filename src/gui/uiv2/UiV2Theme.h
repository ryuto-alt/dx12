#pragma once
// ===== UI v2: エディタのテーマ上書き（R1）=====
// ui.v2 が ON のとき、EditorTheme.h の可変トークン（th::Bg0 等）と基準 ImGuiStyle を A+ のトークン（GraphiteTokensV2.h）へ寄せる。
// OFF のときは何も呼ばれない（既定の見た目は 1 画素も変わらない）。
//   Active()      : v2 の形の層が使える（ShapeStore が有効）。ウィジェットはこれで分岐する。
//   Dense()       : 詰め密度（標準 / 詰め。設定 ui.v2.dense か起動引数 --ui-v2-dense）。
//   PatchTheme()  : th:: の可変グローバルを A+ の値にする（SetVariant の後に呼ぶ）。
//   PatchStyle()  : 100% の基準スタイルを A+ の色・寸法にする（ImGuiManager が BaseStyle に対して呼ぶ）。
//   Metrics()     : 現在の密度の論理 px 寸法（行・部品・見出し・タブ・ツールバー）。

#include <imgui.h>

#include "gui/uiv2/GraphiteTokensV2.h"

namespace dx12e::ui::v2
{

struct DensityMetrics
{
    float rowH;       // リスト行（ヒエラルキー等）
    float controlH;   // ボタン・入力欄・ドロップダウン（ImGui のフレーム高）
    float headerH;    // インスペクターの部品見出し
    float tabH;       // ドックのタブ
    float toolbarH;   // ツールバーの 2 段目
    float titleBarH;  // タイトルバー（メニュー行）
    float statusBarH; // ステータスバー
};

bool Active();
bool Dense();
void SetDense(bool on);
const DensityMetrics& Metrics();

inline ImVec4 V4(tok::Rgba c)
{
    return ImVec4(static_cast<float>((c >> 24) & 0xFF) / 255.0f, static_cast<float>((c >> 16) & 0xFF) / 255.0f,
                  static_cast<float>((c >> 8) & 0xFF) / 255.0f, static_cast<float>(c & 0xFF) / 255.0f);
}
inline ImU32 U32(tok::Rgba c) { return tok::ToImU32(c); }
inline ImU32 U32A(tok::Rgba c, float a)
{
    const float k = a < 0.0f ? 0.0f : (a > 1.0f ? 1.0f : a);
    return tok::ToImU32(tok::WithAlpha(c, static_cast<uint32_t>(static_cast<float>(c & 0xFF) * k + 0.5f)));
}

void PatchTheme();
void PatchStyle(ImGuiStyle& style);

} // namespace dx12e::ui::v2
