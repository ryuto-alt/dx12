#pragma once
// ===========================================================================
// VgState（R4 段 3）: 仮想ジオメトリ（Nanite 風）の Application 側の状態。実装は core/ApplicationVg.cpp。
//   旧 Application のメンバ m_vg / m_vgHiZ / m_vgUnavailable ほか m_vg* 18 個（対応表は docs/REFACTOR_MAP.md の R4 段 3）。
//   使う側はこのヘッダだけを include して `Sub<VgState>()` を呼ぶ。
//   ★GPU リソース（vg / hiZ）を持つ。Application::ShutdownVirtualGeometry()（Shutdown の表 #9）が元の位置で Shutdown + reset する。
//     それ以外のメンバは CPU だけの値で、m_sub の破棄まで生きていてよい。
// ===========================================================================
#include "core/Types.h"
#include "renderer/HiZPass.h"                  // unique_ptr<HiZPass> のデストラクタに完全型が要る
#include "renderer/vg/VirtualGeometrySystem.h" // 同上（VgInstanceInput もここから来る）

#include <DirectXMath.h>

#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dx12e
{
struct VgState
{
    std::unique_ptr<vg::VirtualGeometrySystem> vg;
    std::unique_ptr<HiZPass>                   hiZ;             // 二相 HZB（前フレームの深度 → 二相目で今フレームの深度から作り直す）
    bool                                       unavailable = false;   // 初期化に失敗した（GPU 非対応など）。以後は試さない
    bool                                       hiZHistory  = false;   // hiZ に前フレームの深度が入っている
    DirectX::XMFLOAT4X4                        prevViewProj{};        // 前フレームの（ジッタ付き）VP
    std::unordered_map<u32, DirectX::XMFLOAT4X4> prevWorld;           // entity → 前フレームの world（HZB 一相目の再投影用）

    std::unordered_set<u32> hiddenEntities;
    bool skipProxies = false;    // 主ビューの深度プリパス〜フォワードの間だけ true（影 / TLAS / ピッキングは常にプロキシを見る）

    // 影（2026-11-10）: 太陽の CSM へ VG のクラスタを深度だけで描く。true の間（CSM パスの間だけ）は CSM がプロキシを描かない。
    bool shadowSkipProxies = false;
    bool shadowActiveThisFrame = false;
    f32 shadowCasterCap[4] = {1e9f, 1e9f, 1e9f, 1e9f};   // カスケードごとに VG で描く物の数の上限（三角形の目安から毎フレーム見直す）
    u32 shadowCasters[4] = {};                          // 統計: このフレーム VG で描く物の数（カスケードごと）
    std::vector<vg::VgInstanceInput> shadowInst;        // このフレームの CSM で VG を描くインスタンス（PrepareVirtualGeometryShadow が作る）
    std::unordered_map<u32, u32> shadowSkip;            // エンティティ → 「VG を描かないカスケード」のビット
    u32 shadowSlice = 0;
    u32 shadowVgViews = 0;   // 統計: VG が 1 体以上を描くカスケードのビット

    // 自動 cook（MeshRenderer::vgAutoPath）のエンティティがシーンにある。シーンの VG 設定が OFF でもそれらだけは VG で描く
    // （「置くだけで VG」。VirtualGeometryCollectProxyHide が毎フレーム数え直す）。
    bool autoPresent = false;

    u32  lodHeight = 0;      // τ を測った画面の高さ（出力解像度。vg_stats.lodPixelHeight）
};
}
