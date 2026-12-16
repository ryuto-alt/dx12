#pragma once
// ===== UI v2 R2: 大アイコン（色つき PNG。assets/editor/icons_v2/large/）の読み込みと表示 =====
// ID（例 "launcher.new"）と大きさ（32/48/64/128 のうち描く大きさに近いもの）から PNG を引き、ImGui のテクスチャとして描く。
//   ・画像のテクスチャ化はホスト（Application）が SetLoader で渡す関数が行う（ランチャーの loadImage と同じ道具）。
//   ・同じ ID・大きさは 1 回だけ読む（失敗も覚える。以後は何もしない = 描かない）。
//   ・ui.v2 が OFF のときは呼ばれない前提（呼び出し側が v2e::On() で分岐する）。
// ImGui の描画は dl->AddImage（頂点の形式は変えない）。

#include <imgui.h>

#include <functional>
#include <string>

namespace dx12e::ui::v2::icons
{

struct LargeTex
{
    unsigned long long id = 0;   // ImTextureID。0 = 読めなかった
    int w = 0, h = 0;
};

// 絶対パス（UTF-8）の PNG を GPU へ上げる関数と、icons_v2 フォルダ（末尾 '/'）。毎フレーム呼んでよい（同じ値なら何もしない）。
using LargeLoader = std::function<LargeTex(const std::string& absPath)>;
void SetLargeLoader(const LargeLoader& fn, const std::string& iconsDir);

// 描く大きさ（物理 px）に近い PNG の大きさ（32/48/64/128）。
int LargeSizeFor(float px);

// id の大アイコン。loader が無い・ファイルが無いときは id == 0。
LargeTex LoadLarge(const char* id, float px);

// 中心 center・一辺 px（物理）で描く。描けたら true。tint は ImU32（白 = そのまま）。
bool DrawLarge(ImDrawList* dl, const char* id, ImVec2 center, float px, ImU32 tint = 0xFFFFFFFFu);

// テスト用: キャッシュを捨てる。
void ClearLargeCache();

} // namespace dx12e::ui::v2::icons
