#pragma once

// 旧 ecs/Components.h の 1796-1809 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// 反射プローブ（UE の Box Reflection Capture 相当）。屋内の金属・光沢床に「部屋の中身」を映すための
// 局所的な環境キューブ。Transform の位置から 6 面を描いて GGX プリフィルタし、影響範囲の箱の中の
// 画素の鏡面 IBL（空キューブ / DDGI の埋め）を置き換える（箱の縁は blendDistance でなじませる）。
// 焼きはシーン読み込み後と明示操作（MCP reflection_capture / Inspector のボタン）だけ。毎フレームは描かない。
// 実体（キューブ・スロット・焼き時刻）は ReflectionProbeSystem が持つ＝コンポーネントは設定だけ
// （InspectorPanel の EndEdit が memcmp 比較なので std::string 等は持たせない）。
struct ReflectionProbe
{
    DirectX::XMFLOAT3 halfExtents{6.0f, 3.0f, 6.0f};  // 影響範囲の箱の半径（ワールド軸平行。中心は Transform の位置）
    f32  blendDistance = 1.0f;     // 箱の縁から内側へ向かう、隣のプローブ / 既存経路へのなじませ幅 [m]
    bool boxProjection = true;     // 視差補正（反射ベクトルを箱と交差させて撮影点からの方向に直す）
    f32  intensity     = 1.0f;     // 強さ（鏡面の寄与への倍率）
    int  priority      = 0;        // 大きいほど優先（重なる箱で先に重みを取る。同値は体積の小さい方）
};

} // namespace dx12e
