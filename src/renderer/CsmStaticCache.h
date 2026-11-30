#pragma once
// CsmStaticCache.h — W2-C5 LS-04: CSM の静的層（スクロールするキャッシュ）。
//   静的な物（120 フレーム動いていない不透明）の深度を、D16 × 3 カスケードのトロイダルな層へ貯める。
//   ★この層へ書くのはこのクラスが決めた「片（Piece）」だけ。描く中身（RenderDepthOnlyScene）は Application 側が呼ぶ
//   （C の AppAccess::CsmStaticCacheRecord）。このクラスは D3D12 のリソースと、どこを描き直すかの計画だけを持つ。
//   純関数は renderer/CsmCacheLogic.h（tests/csm_cache_test.cpp が固定）。
//
//   用途（staticCacheMode）: 1 = Epic（1024、フォグ / 水 / 半透明 / ローカル光が読む。AUD-03）/ 2 = High（4096。C6 が主の影で読む）。

#include "core/Types.h"
#include "renderer/CsmCacheLogic.h"
#include "renderer/RenderStageHooks.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <DirectXMath.h>

#include <unordered_map>
#include <vector>

namespace dx12e
{
class DescriptorHeap;

class CsmStaticCache
{
public:
    // 深度パス（RenderDepthOnlyScene）への指示。Application 側がパスの前後で書く（静的層の描画 / 動的 CSM の除外）。
    struct PassOverride
    {
        enum class Filter : u8 { All, StaticOnly, ExcludeStatic };
        Filter filter = Filter::All;
        bool   hasCull = false;
        DirectX::XMFLOAT4X4 cullViewProj{};   // 片の外の caster を落とす錐台（非転置）
    };

    // 1 フレームの描き直しの 1 件。
    struct Work
    {
        u32 cascade = 0;
        bool full = false;                    // カスケードの全面の描き直しの一部
        csmcache::Piece piece;
        DirectX::XMFLOAT4X4 viewProj{};       // この片へ描く行列（shift = k*res）
        DirectX::XMFLOAT4X4 cullViewProj{};   // 片の矩形で絞った錐台用
        f32 texel = 0.0f;                     // 1 テクセルが何 m か（LOD 落とし用）
    };

    // 描画物 1 件の入力（Application が m_drawItems から作る）。
    struct ItemIn
    {
        u64 key = 0;
        u64 worldHash = 0;
        DirectX::XMFLOAT3 center{};
        f32 radius = 0.0f;
        bool eligible = false;   // 静的になれる種類（静的な不透明・スキンドでない・影を落とす）
    };

    struct Stats
    {
        u64 fullRedraws = 0;        // カスケードの全面の描き直し
        u64 stripUpdates = 0;       // スクロールの帯の描き直し（片の数）
        u64 dirtyUpdates = 0;       // 物の出入りによる矩形の描き直し（片の数）
        u64 bandTexels = 0;         // 帯・矩形で描き直した画素の累計
        u64 invalidations[static_cast<size_t>(csmcache::Invalidate::Count)] = {};
        csmcache::Invalidate lastInvalidate = csmcache::Invalidate::None;
        u32 staticItems = 0;        // いま静的層にいる物
        u32 eligibleItems = 0;
        u32 lastFramePieces = 0;
        u64 lastFrameTexels = 0;
        u64 rollingRefreshes = 0;       // Epic の走る太陽: 全面の更新（古い内容を有効のまま）の開始回数
        u32 lastFrameStaticDraws = 0;   // 静的層の描画で積んだドロー数（Application が書く）
    };

    CsmStaticCache() = default;
    ~CsmStaticCache() = default;
    CsmStaticCache(const CsmStaticCache&) = delete;
    CsmStaticCache& operator=(const CsmStaticCache&) = delete;

    // リソースの確保 / 解放（GPU が使っていないとき＝呼び出し側が WaitIdle の後に）。
    bool Create(ID3D12Device* device, DescriptorHeap* srvHeap, u32 mode, u32 res);
    void Release(DescriptorHeap* srvHeap);
    bool Created() const { return m_resource != nullptr; }
    u32  Mode() const { return m_mode; }
    u32  Res() const { return m_res; }
    ID3D12Resource* Resource() const { return m_resource.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE Dsv(u32 c) const;
    u32  SrvIndex() const { return m_srvIndex; }
    u64  Bytes() const { return csmcache::LayerBytes(m_res); }

    // ---- 毎フレームの計画（Application が cascade の値を渡す）----
    // 光の方向と状態の確認。無効化したら理由を返す（全カスケードを描き直す状態にする）。cameraPos は基準点 O の決定に使う。
    csmcache::Invalidate BeginFrame(u32 frame, int sceneGen, const DirectX::XMFLOAT3& lightDir, bool sunContinuous,
                                    const DirectX::XMFLOAT3& cameraPos, bool freeze);
    // カスケード c の動的な球（中心 / 半径）。窓の原点を追従させ、帯の描き直しを計画する。radius <= 0 は無効。
    void SetCascade(u32 c, const DirectX::XMFLOAT3& centerWorld, f32 radius);
    // 描画物。静的か否かの判定（120 フレーム）と、出入りの矩形の汚しを行う。outStatic[i] = items[i] が静的層にいるか。
    void UpdateItems(u32 frame, const std::vector<ItemIn>& items, std::vector<u8>& outStatic, bool groupsHashChanged);
    // GPU インスタンス群。moved が true / false を行き来する群（描画より遅い更新）でも静的層へ混ざらないよう、
    // 個々の物と同じ 120 フレームのヒステリシスを通す。outStatic[i] = groups[i] が静的層にいるか。
    // 戻り値 = 静的な群の集合（鍵 + 内容のハッシュ）が前フレームから変わったか（UpdateItems の groupsHashChanged へ渡す）。
    struct GroupIn { u64 key = 0; u64 contentHash = 0; bool moved = false; };
    bool UpdateGroups(u32 frame, const std::vector<GroupIn>& groups, std::vector<u8>& outStatic);
    const std::vector<u8>& StaticGroupFlags() const { return m_groupFlags; }
    // このフレームに描き直す片を集める（全面は 1 フレームに 1 カスケード）。集めた分は描いたものとして状態を進める。
    void CollectWork(u32 frame, std::vector<Work>& out);

    // 読む側へ渡す視点。ready でなければ nullptr。
    const CsmStaticView* View() const { return m_viewValid ? &m_view : nullptr; }
    // 毎フレーム CollectWork の後に呼ぶ。1 本でも有効なカスケードがあれば視点を有効にする。
    void RefreshView(D3D12_GPU_DESCRIPTOR_HANDLE srvGpu);
    bool CascadeValid(u32 c) const { return c < csmcache::kCascades && m_cas[c].valid; }
    u32  ValidMask() const;
    // 読む側用（RenderStageHooks.h の形を変えないため、validMask と窓のオフセットはここから取る）。cascades 本。xy = 窓の相対 UV に足して frac する量。
    const DirectX::XMFLOAT4* WrapOffsets() const { return m_wrap; }

    PassOverride& Override() { return m_override; }
    const PassOverride& Override() const { return m_override; }
    // 動的 CSM から静的層にいる物を外すか（C6 が読む側を結んだら true にする。C5 は常に false）。
    void SetDynamicSkipsStatic(bool v) { m_dynamicSkips = v; }
    bool DynamicSkipsStatic() const { return m_dynamicSkips && ValidMask() == ((1u << csmcache::kCascades) - 1u); }
    const std::vector<u8>& StaticFlags() const { return m_staticFlags; }
    Stats& MutableStats() { return m_stats; }
    const Stats& GetStats() const { return m_stats; }
    bool Frozen() const { return m_frozen; }

    // 静的層の奥行きの長さ [m]（固定した Z の範囲。W2-C6: 読む側が深度をメートルへ換算する）。未確定なら 0。
    f32 ZSpan() const { return m_haveZ ? (m_z.zMax - m_z.zMin) : 0.0f; }

    // テスト / 診断用の読み出し
    csmcache::Int2 Origin(u32 c) const { return m_cas[c].origin; }
    f32 Texel(u32 c) const { return m_cas[c].texel; }
    const DirectX::XMFLOAT4X4& SampleViewProj(u32 c) const { return m_cas[c].viewProj; }

private:
    struct Cascade
    {
        bool valid = false;           // 全面を描き終えた（読んでよい）
        bool pendingFull = true;
        bool havePlace = false;       // 原点を一度決めた
        f32  radius = 0.0f, texel = 0.0f;
        csmcache::Int2 origin;
        DirectX::XMFLOAT4X4 viewProj{};   // サンプル用（shift = origin）
        // Epic の走る太陽: 全面の更新を待つ間も、古い内容（valid のまま）を古い行列 / 原点で読ませる
        bool refreshing = false;
        DirectX::XMFLOAT4X4 sampleViewProj{};
        csmcache::Int2 sampleOrigin;
        std::vector<csmcache::Piece> pieces;       // スクロールの帯の待ち
        std::vector<csmcache::Piece> dirtyPieces;  // 物の出入りの矩形の待ち
        std::vector<csmcache::RectI> dirty;    // 汚れた矩形（ライト空間テクセル）
        u64 pendingTexels = 0;
    };
    struct Entry
    {
        u64 worldHash = 0;
        i64 lastChange = 0;
        u32 seen = 0;
        bool inStatic = false;
        DirectX::XMFLOAT3 center{};
        f32 radius = 0.0f;
    };

    void ResetAll(u32 frame);
    void StartRollingRefresh(u32 frame, const DirectX::XMFLOAT3& newLightDir);
    u32  m_lastRefreshFrame = 0;
    void RebuildMatrix(u32 c);
    csmcache::RectI SphereRect(u32 c, const DirectX::XMFLOAT3& center, f32 radius) const;
    void MarkDirty(const DirectX::XMFLOAT3& center, f32 radius);
    void FlushDirty(u32 c);

    Microsoft::WRL::ComPtr<ID3D12Resource>       m_resource;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    u32 m_dsvInc = 0;
    u32 m_srvIndex = 0xFFFFFFFFu;
    u32 m_mode = 0, m_res = 0;

    bool m_haveState = false;
    int  m_sceneGen = 0;
    u32  m_modePrev = 0, m_resPrev = 0;
    DirectX::XMFLOAT3 m_lightDir{0, -1, 0};
    DirectX::XMFLOAT3 m_origin{0, 0, 0};     // 基準点 O
    csmcache::Basis   m_basis{};
    csmcache::ZRange  m_z{};
    bool m_haveZ = false;
    bool m_initialScan = true;
    bool m_frozen = false;
    bool m_dynamicSkips = false;
    Cascade m_cas[csmcache::kCascades];
    std::unordered_map<u64, Entry> m_entries;
    std::vector<u8> m_staticFlags;
    struct GroupEntry { u64 contentHash = 0; i64 lastChange = 0; u32 seen = 0; };
    std::unordered_map<u64, GroupEntry> m_groups;
    std::vector<u8> m_groupFlags;
    u64 m_groupSetHash = 0;
    PassOverride m_override;
    Stats m_stats;
    // 読む側の視点（RefreshView が値を詰める。viewProj / wrapOffset は m_matrices / m_wrap を指す）
    DirectX::XMFLOAT4X4 m_matrices[csmcache::kCascades]{};
    DirectX::XMFLOAT4   m_wrap[csmcache::kCascades]{};
    CsmStaticView       m_view{};
    bool                m_viewValid = false;
};
} // namespace dx12e
