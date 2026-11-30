#pragma once
// ===========================================================================
// 選択マーク（GG §5.4。W2-A7）: エディタのシーンビューの 3D 選択に、外接矩形のトンボ・寸法線・札を重ねる。
//   輪郭そのもの（SelectionOutline）は W3 の RM-W2B3 で作り直すのでここでは描かない。
//   段（L / M / S / XS）・描くものの表・辺の選び方は SelectionMarksLogic.h（純関数）。ここは投影と描画の薄い層。
//   ★ゲームビュー（Play / 配布）には描かない: 呼び出し元（SceneViewPanel）がエディタの分岐でだけ呼ぶ。
//   ★外接矩形は AABB の 8 つの角の投影だけで作る（頂点を毎フレーム全部は回さない）。
// ===========================================================================
#include <entt/entt.hpp>

#include "core/Types.h"
#include "editor/viewport/SelectionMarksLogic.h"

namespace dx12e
{
class EditorContext;
class Camera;
} // namespace dx12e

namespace dx12e::selmarks
{

struct FrameParams
{
    f32  vpX = 0, vpY = 0, vpW = 1, vpH = 1;   // 3D ビューポート（物理 px）
    bool hideLabels = false;                   // カメラ操作中・太陽のドラッグ中・ブラシ中・ギズモのドラッグ中
    bool gameView = false;                     // true なら何も描かない（念のための引数。呼ぶ側はエディタの分岐でだけ呼ぶ）
};

// 背景の DrawList（メインビューポート）へ描く。何も描かないフレームでも内部の段の状態は更新する。
void Draw(entt::registry& reg, const EditorContext& ctx, const Camera& camera, const FrameParams& fp);

// SceneViewPanel から呼ぶ入口（エディタのシーンビューの分岐でだけ）。隠す条件（カメラ操作中 = 右 / 中ボタン・Alt + 左・キーボードフライ、
// 太陽のドラッグ中 = L キー、ギズモのドラッグ中、ブラシなどのビューポートツールが操作を取っている間 = toolActive）をここで見る。
void DrawInViewport(entt::registry& reg, const EditorContext& ctx, const Camera* camera, f32 vpX, f32 vpY, f32 vpW, f32 vpH, bool toolActive);

// 直近のフレームに「描くと決めた」数（UI テスト・MCP の検査用）。アニメーション中でも目標の数を返す。
// 2 フレームより古い（= 呼ばれていない: ゲームビュー・Play 中）ときは全部 0。
struct Stats
{
    int   tombo = 0;          // トンボの本数（0 または 4）
    int   dimLines = 0;       // 寸法線の本数（0 または 1）
    int   dimLabels = 0;      // 寸法の札
    int   nameLabels = 0;     // 主の名前の札（複数選択）
    int   countLabels = 0;    // 「×N」の札
    int   selected = 0;       // 選択の数
    Tier  tier = Tier::XS;
    float shortSideLogical = 0.0f;   // 外接矩形（複数選択は合成）の短辺（論理 px）
    float dimLengthMeters = 0.0f;    // 寸法線に出した辺の長さ（m）。0 = 寸法線なし
    int   frame = -1;
};
Stats LastStats();

// 段の状態を捨てる（シーンを開き直したとき・テスト）。
void ResetState();

} // namespace dx12e::selmarks
