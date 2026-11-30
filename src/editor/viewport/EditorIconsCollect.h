#pragma once
// ===========================================================================
// ビューポートのアイコンと補助線の「何を描くか」の集め方（W2-A6）。レジストリと選択から、アイコンのインスタンスと
// 補助線の線分を作る（GPU に依存しない。tests/editor_icons_math_test.cpp が直接呼ぶ）。
//   アイコン … ライト（ポイント / スポット / 平行光源）・カメラ・音源・パーティクル・トリガー・デカール・反射プローブ。
//   補助線   … 選択中のものだけ（光の範囲 = 真下の地面へ投影した円 + 垂線、スポットの錐、平行光源の矢印、カメラの錐台、
//               トリガーの範囲、デカールの投影箱、音源の範囲、反射プローブの影響箱、選択メッシュの AABB（showBounds））。
// 旧の EditorIconRenderer::CollectFromRegistry（LINELIST の 1px の線）の置き換え。
// ===========================================================================
#include <DirectXMath.h>
#include <entt/entt.hpp>

#include <vector>

#include "editor/viewport/EditorIconsDraw.h"

namespace dx12e
{
class EditorContext;
}

namespace dx12e::editoricons
{

struct CollectView
{
    DirectX::XMFLOAT4X4 viewProj{};   // ジッタ無し（Camera::GetViewProjMatrix と同じ並び）
    DirectX::XMFLOAT3   camPos{};
    float vpLeft = 0, vpTop = 0, vpW = 1, vpH = 1;   // バックバッファ上のビューポート（物理 px）
    float dpi = 1.0f;
    bool  hasMouse = false;           // マウスがビューポートの上にあり、ホバーを出してよい
    float mouseX = 0, mouseY = 0;     // バックバッファ上の位置（物理 px）
    float groundY = 0.0f;             // 範囲の円を投影する「地面」の高さ（GridPlane があればその高さ、無ければ 0）
};

struct CollectStats
{
    int cameraIcons = 0;    // カメラのアイコンの数（回帰テスト用）
    int frustums = 0;       // 視錐台の枠の数
    int icons = 0;
    int lineSegments = 0;
    entt::entity hovered = entt::null;   // ホバー中のアイコンのエンティティ
};

// viewThroughCamera: いまビューがその視点・向きで描かれているカメラ（そのカメラ自身の枠とアイコンは描かない）。
void CollectIconsAndLines(entt::registry& reg, const EditorContext& ctx, entt::entity viewThroughCamera, const CollectView& view,
                          std::vector<IconInstance>& icons, std::vector<LineInstance>& lines, CollectStats& stats);

// 画面上の位置 → アイコンの中心までの距離の 2 乗（px²）。カメラの後ろは負。ホバーの判定とテストの共有。
float ScreenDist2(const CollectView& view, const DirectX::XMFLOAT3& worldPos, float sx, float sy);

} // namespace dx12e::editoricons
