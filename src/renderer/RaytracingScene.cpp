#include "renderer/RaytracingScene.h"

#include "graphics/DeferredRelease.h"
#include "graphics/GraphicsDevice.h"
#include "renderer/Mesh.h"
#include "renderer/SkinningCompute.h"   // kOutStride（変形後頂点のストライド）
#include "core/Logger.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace dx12e
{
using namespace DirectX;
using Microsoft::WRL::ComPtr;

bool RaytracingScene::Initialize(GraphicsDevice& device)
{
    Shutdown();

    // Gate 1/2 は GraphicsDevice が集約している（Tier 1.1 かつ SM 6.5）。
    if (!device.SupportsInlineRaytracing()) return false;
    // Gate 3: ID3D12Device5。このリポジトリは最初から Device5 を作っているので実質常に成功するが、
    //         将来デバイス生成を触った人が黙って壊さないように明示的に見る。
    if (device.GetDevice() == nullptr) return false;

    // Gate 6: 加速構造バッファが確保できるか。
    // ★D3D12MA が初期状態 D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE を
    //   取れるかは計画09 §12 の未確認項目 7。ここで実物を 1 本作って確認する。
    {
        RtBuffer probe;
        if (!probe.Initialize(device, kAsAlignment, RtBuffer::Kind::AccelStruct, L"RT AS probe"))
        {
            Logger::Warn("加速構造バッファを確保できませんでした。レイトレーシングは無効のままにします");
            return false;
        }
        probe.Release();
    }

    m_initialized = true;
    m_writeSlot   = 0;
    m_pending.reserve(4096);
    Logger::Info("RaytracingScene initialized (BLAS=LOD0固定 / TLAS=変化時のみ再構築 / 上限 {} インスタンス)",
                 kMaxRtInstances);
    return true;
}

void RaytracingScene::Shutdown()
{
    m_blas.clear();
    m_skinnedBlas.clear();
    m_blasScratch.Release();
    m_compactSizeGpu.Release();
    m_compactSizeRb.Release();
    m_compactFreeSlots.clear();
    m_compactBatches.clear();   // 送出済みのコールバックは shared_ptr を持っているので、シーンが先に消えても安全
    m_compactOpen = CompactBatch{};
    m_compactBuffersFailed = false;
    m_tlas.Release();
    m_tlasScratch.Release();
    for (auto& b : m_instanceDescs) b.Release();
    m_pending.clear();
    m_pending.shrink_to_fit();
    m_tlasValid   = false;
    m_cacheable   = false;
    m_staticValid = false;
    m_staticDescs.clear(); m_staticDescs.shrink_to_fit();
    m_staticGeos.clear();  m_staticGeos.shrink_to_fit();
    m_initialized = false;
    m_stats = Stats{};
}

void RaytracingScene::RemoveBlas(const Mesh* mesh)
{
    // 不透明 / 非不透明（MASK）どちらの BLAS も捨てる（RT2: キーは (Mesh*, フラグ)）。
    const size_t erased = m_blas.erase(BlasKey(mesh, false)) + m_blas.erase(BlasKey(mesh, true));
    if (erased > 0)
    {
        m_tlasValid = false;   // 次フレームで TLAS を組み直す
        m_staticValid = false; // 静的キャッシュも消した BLAS のアドレスを持つ
        m_cacheable = false;   // 消した BLAS を指したままの TLAS を使い回してはいけない
    }
}

void RaytracingScene::Invalidate()
{
    m_blas.clear();
    m_skinnedBlas.clear();   // エンティティ id が再利用されるので必ず捨てる（N30 と同じ理由）
    m_staticValid = false;   // 静的キャッシュの BLAS アドレスも死んだ
    m_tlasValid = false;
    m_cacheable = false;     // 全 BLAS を捨てたので前フレームの TLAS は壊れたアドレスを指している
    m_stats.blasBytes        = 0;
    m_stats.blasTriangles    = 0;
    m_stats.blasCount        = 0;
    m_stats.skinnedBlasBytes = 0;
    m_stats.skinnedTriangles = 0;
    m_stats.compactedBlasCount  = 0;
    m_stats.compactPendingCount = 0;
    m_stats.compactSavedBytes   = 0;
    // 読み戻し待ちの job は m_blas に居なければ読み捨てる（スロットだけ返す）。送出前の job も同じ扱い。
}

void RaytracingScene::BeginFrame(const XMFLOAT3& cameraPos, u32 skippedSkinned, u32 skippedTransparent,
                                 u32 skippedAlphaTest)
{
    m_pending.clear();
    m_cameraPos = cameraPos;
    m_tlasValid = false;
    m_stats.instances          = 0;
    m_stats.blasBuiltThisFrame = 0;
    m_stats.droppedOverLimit   = 0;
    m_stats.skippedSkinned     = skippedSkinned;
    m_stats.skippedTransparent = skippedTransparent;
    m_stats.skippedAlphaTest   = skippedAlphaTest;
    m_stats.alphaTestInstances = 0;
    m_stats.skinnedInstances   = 0;
    m_stats.skinnedRebuilds    = 0;
    m_stats.skinnedStale       = 0;
    m_stats.geoInfoWritten     = 0;
    m_stats.geoInfoWithAlbedo  = 0;
    m_stats.geoInfoWithTexture = 0;
    m_stats.geoInfoWithTint    = 0;
    m_stats.geoInfoWithEmissive = 0;
    m_stats.tlasReuseFrames    = 0;   // BeginFrame まで来た＝このフレームは組み直す
    m_blasDeferred             = 0;
}

// W2-CF6: 読めるようになった COMPACTED_SIZE があるか（先頭の送出済みバッチのフェンスが完了している）。
bool RaytracingScene::HasCompactionReady() const
{
    return !m_compactBatches.empty() && m_compactBatches.front().done
        && m_compactBatches.front().done->load(std::memory_order_acquire);
}

bool RaytracingScene::CanReuseStatic(u64 staticHash) const
{
    // コンパクションを積むフレームは静的も作り直す（BLAS のアドレスが変わるので、キャッシュのインスタンス記述は使えない）。
    return m_initialized && staticHash != 0 && m_staticValid && staticHash == m_staticHash
        && !m_staticDescs.empty() && m_staticDescs.size() == m_staticGeos.size()
        && !HasCompactionReady();
}

// 前フレームの TLAS をそのまま使う。ヘッダのコメント参照。
bool RaytracingScene::ReuseLastFrame()
{
    // まだ 1 度も建っていない / 前フレームの構築が中途半端（BLAS 予算切れ・上限間引き・
    // スキンド）なら使い回せない。
    if (!m_initialized || !m_cacheable || !m_tlasValid || m_stats.instances == 0) return false;
    if (!m_tlas.IsValid() || m_geoInfoAddress == 0) return false;
    // W2-CF6: コンパクションのコピーを積む番。Build を通す（中でコピーして、新しいアドレスで TLAS を建て直す）。
    if (HasCompactionReady()) return false;

    // ★フレームカウンタは進める。BLAS の lastUsedFrame（未使用 BLAS の掃除）が
    //   「使われ続けている」と正しく認識できるようにするため。
    ++m_frameCounter;
    ++m_stats.tlasReuseFrames;
    // m_tlasValid / m_geoInfoAddress / m_tlas は前フレームのまま据え置く（＝何も書かない）。
    return true;
}

void RaytracingScene::AddInstance(const Mesh* mesh, const XMMATRIX& world, const XMFLOAT3& center,
                                  const GeometryInfo& geo, bool dynamic)
{
    if (!mesh || !m_initialized) return;
    PendingInstance p;
    p.mesh = mesh;
    p.dynamic = dynamic;
    p.geo  = geo;
    p.nonOpaque = (geo.flags & kGeomFlagAlphaTest) != 0u;
    XMStoreFloat4x4(&p.world, world);
    const XMVECTOR c = XMLoadFloat3(&center);
    p.distSq = XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(c, XMLoadFloat3(&m_cameraPos))));
    m_pending.push_back(p);
}

void RaytracingScene::AddSkinnedInstance(u64 key, const Mesh* mesh,
                                         D3D12_GPU_VIRTUAL_ADDRESS deformedVb, u32 vertexCount,
                                         u64 poseHash,
                                         const XMMATRIX& world, const XMFLOAT3& center,
                                         const GeometryInfo& geo)
{
    if (!mesh || !m_initialized || key == 0 || deformedVb == 0 || vertexCount == 0) return;
    PendingInstance p;
    p.mesh        = mesh;
    p.geo         = geo;
    p.nonOpaque   = (geo.flags & kGeomFlagAlphaTest) != 0u;
    p.geo.flags  |= kGeomFlagSkinned;
    p.skinnedKey  = key;
    p.deformedVb  = deformedVb;
    p.vertexCount = vertexCount;
    p.poseHash    = poseHash;
    XMStoreFloat4x4(&p.world, world);
    const XMVECTOR c = XMLoadFloat3(&center);
    p.distSq = XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(c, XMLoadFloat3(&m_cameraPos))));
    m_pending.push_back(p);
}

// スキンド BLAS。変形後頂点が毎フレーム変わるので毎フレーム同じ AS バッファへ再構築する。
// ★コンパクションは使わない: ALLOW_UPDATE と併用すると効果が大幅に減るうえ、
//   コンパクション後サイズの CPU 読み戻しが毎フレームには成立しない（NVIDIA / DXR 仕様）。
// ★動的 BLAS は 60〜80 B/三角形（静的コンパクション済みの約 3 倍）。VRAM 見積もりに注意。
const RaytracingScene::BlasEntry* RaytracingScene::EnsureSkinnedBlas(
    GraphicsDevice& device, ID3D12GraphicsCommandList4* cmd, u64 key, const Mesh* mesh,
    D3D12_GPU_VIRTUAL_ADDRESS deformedVb, u32 vertexCount, u64 poseHash, bool nonOpaque,
    u32& triangleBudget)
{
    const auto& ibView = mesh->GetIndexBufferLod(0).GetView();   // ★静的と同じく LOD0 固定
    const u32   indexCount = mesh->GetIndexCountLod(0);
    if (ibView.BufferLocation == 0 || indexCount < 3)
        return nullptr;

    const u32 triangles = indexCount / 3;

    auto it = m_skinnedBlas.find(key);
    const bool haveUsable = (it != m_skinnedBlas.end())
                         && it->second.indexCount == indexCount
                         && it->second.vbAddress  == deformedVb
                         && it->second.nonOpaque  == nonOpaque;   // 材質を MASK に切り替えたら建て直す

    // ポーズが前フレームと同じなら変形後頂点も同じ＝BLAS は再構築不要。
    // （SkinningCompute 側でスキニング自体も省いている）
    if (haveUsable && it->second.poseHash == poseHash && poseHash != 0)
    {
        it->second.lastUsedFrame = m_frameCounter;
        return &it->second;
    }

    // 予算切れ: 既にある BLAS をそのまま使う（＝ポーズが 1 フレーム古くなるだけ）。
    // 無いなら今フレームは諦める（次フレームで作られる）。
    if (triangleBudget < triangles)
    {
        if (haveUsable)
        {
            it->second.lastUsedFrame = m_frameCounter;
            ++m_stats.skinnedStale;
            return &it->second;
        }
        return nullptr;
    }

    D3D12_RAYTRACING_GEOMETRY_DESC geom{};
    geom.Type  = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geom.Flags = nonOpaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geom.Triangles.Transform3x4               = 0;
    geom.Triangles.IndexFormat                = DXGI_FORMAT_R32_UINT;
    geom.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
    geom.Triangles.IndexCount                 = indexCount;
    geom.Triangles.VertexCount                = vertexCount;
    geom.Triangles.IndexBuffer                = ibView.BufferLocation;
    // 変形後バッファは「位置だけを詰めた float3 配列」。インデックスは元メッシュのものを共有する
    // （compute は LOD0 の全頂点を書くので、インデックスの並びは変わらない）。
    geom.Triangles.VertexBuffer.StartAddress  = deformedVb;
    geom.Triangles.VertexBuffer.StrideInBytes = SkinningCompute::kOutStride;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
    // 毎フレーム完全再構築なので ALLOW_UPDATE は付けない（付けるとサイズが増えるだけ損）。
    inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    inputs.NumDescs       = 1;
    inputs.pGeometryDescs = &geom;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    device.GetDevice()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    if (info.ResultDataMaxSizeInBytes == 0) return nullptr;

    BlasEntry& entry = m_skinnedBlas[key];
    // AS バッファは形状が変わらない限り使い回す（毎フレーム作り直すと当然もたない）。
    if (entry.sizeInBytes != info.ResultDataMaxSizeInBytes)
    {
        if (entry.sizeInBytes != 0)
            m_stats.skinnedBlasBytes -= (std::min)(m_stats.skinnedBlasBytes, entry.sizeInBytes);
        if (!entry.as.Initialize(device, info.ResultDataMaxSizeInBytes,
                                 RtBuffer::Kind::AccelStruct, L"Skinned BLAS"))
        {
            m_skinnedBlas.erase(key);
            return nullptr;
        }
        entry.sizeInBytes = info.ResultDataMaxSizeInBytes;
        m_stats.skinnedBlasBytes += entry.sizeInBytes;
    }
    if (!m_blasScratch.EnsureCapacity(device, info.ScratchDataSizeInBytes,
                                      RtBuffer::Kind::Scratch, L"BLAS scratch"))
        return nullptr;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs                           = inputs;
    build.DestAccelerationStructureData    = entry.as.GetGpuAddress();
    build.ScratchAccelerationStructureData = m_blasScratch.GetGpuAddress();
    cmd->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    // 静的と同じく、同じスクラッチを次の BLAS が使うので直列化する。
    // ponytail: スキンドが増えるとここが GPU 直列化のボトルネックになる。
    //   スクラッチをリング化するか、まとめて 1 回の Build に入れる方向で解くこと。
    RtUavBarrier(cmd);

    entry.vbAddress     = deformedVb;
    entry.ibAddress     = ibView.BufferLocation;
    entry.indexCount    = indexCount;
    entry.triangles     = triangles;
    entry.lastUsedFrame = m_frameCounter;
    entry.poseHash      = poseHash;
    entry.nonOpaque     = nonOpaque;

    triangleBudget -= triangles;
    ++m_stats.skinnedRebuilds;
    return &entry;
}

const RaytracingScene::BlasEntry* RaytracingScene::EnsureBlas(
    GraphicsDevice& device, ID3D12GraphicsCommandList4* cmd, const Mesh* mesh, bool nonOpaque, u32& budget)
{
    const auto& vbView = mesh->GetVertexBuffer().GetView();
    const auto& ibView = mesh->GetIndexBufferLod(0).GetView();   // ★LOD0 固定
    const u32   indexCount = mesh->GetIndexCountLod(0);

    if (vbView.BufferLocation == 0 || ibView.BufferLocation == 0
        || indexCount < 3 || vbView.StrideInBytes == 0)
        return nullptr;

    // ★RT2: キーは (Mesh*, 非不透明か)。同じ Mesh が alphaModeOverride で MASK にも不透明にもなり得る。
    const uintptr_t key = BlasKey(mesh, nonOpaque);
    auto it = m_blas.find(key);
    if (it != m_blas.end())
    {
        BlasEntry& e = it->second;
        const bool stale = e.geometryVersion != mesh->GetGeometryVersion()
                        || e.vbAddress  != vbView.BufferLocation
                        || e.ibAddress  != ibView.BufferLocation
                        || e.indexCount != indexCount;
        if (!stale)
        {
            e.lastUsedFrame = m_frameCounter;
            return &e;
        }
        // 頂点バッファが作り直された（地形/スカルプトのブラシ・UV スケール・頂点カラー）。
        // 古い BLAS は壊れたアドレスを指しているので捨てて作り直す（計画09 R2）。
        m_stats.blasBytes     -= (std::min)(m_stats.blasBytes, e.sizeInBytes);
        m_stats.blasTriangles -= (std::min)(m_stats.blasTriangles, static_cast<u64>(e.triangles));
        m_blas.erase(it);
    }

    if (budget == 0)
    {
        // 今フレームの構築予算切れ。次フレームで作る。
        // ★数えておく。「まだ全部の BLAS が建っていない TLAS」を次フレームで
        //   使い回すと、建ち終わるまで永久にそのインスタンスが欠けたままになる。
        ++m_blasDeferred;
        return nullptr;
    }

    D3D12_RAYTRACING_GEOMETRY_DESC geom{};
    geom.Type  = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    // ★不透明材質は OPAQUE を必ず立てる（NVIDIA: "Mark geometry as OPAQUE whenever possible"）。
    //   固定機能のトラバースだけで済み、従来と同じ経路になる。
    //   RT2: アルファテスト(MASK)の材質だけ外す。RayQuery が候補三角形ごとに Proceed() で止まり、
    //   シェーダ側（RT_PROCEED_WITH_ALPHA）が baseColor の α を見て確定 / 素通しを決める。
    geom.Flags = nonOpaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geom.Triangles.Transform3x4               = 0;
    geom.Triangles.IndexFormat                = DXGI_FORMAT_R32_UINT;   // IndexBuffer は u32 固定
    geom.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
    geom.Triangles.IndexCount                 = indexCount;
    geom.Triangles.VertexCount                = vbView.SizeInBytes / vbView.StrideInBytes;
    geom.Triangles.IndexBuffer                = ibView.BufferLocation;
    geom.Triangles.VertexBuffer.StartAddress  = vbView.BufferLocation;  // Vertex::position はオフセット 0
    geom.Triangles.VertexBuffer.StrideInBytes = vbView.StrideInBytes;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
    // 静的ジオメトリなので FAST_TRACE。W2-CF6: 建てた後に小さくするので ALLOW_COMPACTION を付ける
    // （フェンス完了を知る手段＝DeferredRelease が有効なときだけ。無効なら従来どおり）。
    // 環境変数 DX12E_RT_COMPACT=0 でコンパクションを切れる（A/B の比較用。既定は ON）。
    static const bool s_compactEnabled = []()
    {
        char* v = nullptr; size_t n = 0;
        const bool off = (_dupenv_s(&v, &n, "DX12E_RT_COMPACT") == 0 && v && v[0] == '0');
        std::free(v);
        return !off;
    }();
    const bool compact = s_compactEnabled && DeferredRelease::IsEnabled()
                      && EnsureCompactionBuffers(device) && !m_compactFreeSlots.empty();
    inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE
                          | (compact ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION
                                     : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE);
    inputs.NumDescs       = 1;
    inputs.pGeometryDescs = &geom;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    device.GetDevice()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    if (info.ResultDataMaxSizeInBytes == 0) return nullptr;

    // ★BlasEntry は RtBuffer（GpuResource 派生 = コピーもムーブも不可）を持つので、
    //   ローカルに作って map へ move することはできない。必ずマップ側で既定構築してから埋める。
    BlasEntry& entry = m_blas[key];
    if (!entry.as.Initialize(device, info.ResultDataMaxSizeInBytes,
                             RtBuffer::Kind::AccelStruct, L"BLAS"))
    {
        m_blas.erase(key);
        return nullptr;
    }
    if (!m_blasScratch.EnsureCapacity(device, info.ScratchDataSizeInBytes,
                                      RtBuffer::Kind::Scratch, L"BLAS scratch"))
    {
        m_blas.erase(key);
        return nullptr;
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs                           = inputs;
    build.DestAccelerationStructureData    = entry.as.GetGpuAddress();
    build.ScratchAccelerationStructureData = m_blasScratch.GetGpuAddress();
    // ★VB/IB は Buffer.cpp の RecordBufferUpload が GENERIC_READ で置いていくので、
    //   AS ビルド入力のための遷移バリアは要らない（GENERIC_READ は NON_PIXEL_SHADER_RESOURCE を含む）。
    // W2-CF6: COMPACTED_SIZE をスロットへ書かせる（読み戻しは Build の終わり FlushCompactionReadback）。
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC post{};
    u32 slot = 0xFFFFFFFFu;
    if (compact)
    {
        slot = m_compactFreeSlots.back();
        m_compactFreeSlots.pop_back();
        post.DestBuffer = m_compactSizeGpu.GetGpuAddress() + static_cast<u64>(slot) * sizeof(u64);
        post.InfoType   = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
    }
    cmd->BuildRaytracingAccelerationStructure(&build, compact ? 1u : 0u, compact ? &post : nullptr);
    // 同じスクラッチを次の BLAS でも使うので、必ずここで直列化する（計画09 R8）。
    RtUavBarrier(cmd);

    entry.serial        = ++m_blasSerial;
    entry.compactSlot   = slot;
    entry.compactSaved  = 0;
    if (compact) m_compactOpen.jobs.push_back({key, entry.serial, slot});
    entry.geometryVersion = mesh->GetGeometryVersion();
    entry.vbAddress     = vbView.BufferLocation;
    entry.ibAddress     = ibView.BufferLocation;
    entry.indexCount    = indexCount;
    entry.triangles     = indexCount / 3;
    entry.sizeInBytes   = info.ResultDataMaxSizeInBytes;
    entry.lastUsedFrame = m_frameCounter;
    entry.nonOpaque     = nonOpaque;

    m_stats.blasBytes     += entry.sizeInBytes;
    m_stats.blasTriangles += entry.triangles;
    ++m_stats.blasBuiltThisFrame;
    --budget;
    return &entry;
}

// ---------------------------------------------------------------------------
//  W2-CF6: 静的 BLAS のコンパクション
// ---------------------------------------------------------------------------
namespace
{
// DeferredRelease のコールバック: 「このコールバックを積んだフレームのフェンスが完了した」を立てる。
// 引数 a は new した shared_ptr<atomic<bool>>*（コールバックが delete する）。
void OnCompactBatchDone(u64 a, u32, u32)
{
    auto* h = reinterpret_cast<std::shared_ptr<std::atomic<bool>>*>(a);
    if (h)
    {
        if (*h) (*h)->store(true, std::memory_order_release);
        delete h;
    }
}
} // namespace

bool RaytracingScene::EnsureCompactionBuffers(GraphicsDevice& device)
{
    if (m_compactSizeGpu.IsValid() && m_compactSizeRb.IsValid()) return true;
    if (m_compactBuffersFailed) return false;
    const u64 bytes = static_cast<u64>(kCompactSlots) * sizeof(u64);
    if (!m_compactSizeGpu.Initialize(device, bytes, RtBuffer::Kind::Scratch,  L"BLAS compact sizes (GPU)")
     || !m_compactSizeRb.Initialize (device, bytes, RtBuffer::Kind::Readback, L"BLAS compact sizes (readback)")
     || !m_compactSizeRb.GetMappedPtr())
    {
        m_compactSizeGpu.Release();
        m_compactSizeRb.Release();
        m_compactBuffersFailed = true;   // 以後は従来どおり（コンパクション無し）
        return false;
    }
    m_compactFreeSlots.clear();
    m_compactFreeSlots.reserve(kCompactSlots);
    for (u32 i = kCompactSlots; i > 0; --i) m_compactFreeSlots.push_back(i - 1);   // back() = 0 から使う
    return true;
}

// 今フレームで建てた BLAS の COMPACTED_SIZE（UAV）を、スロットごとに読み戻しバッファへ写す。
// 写し終えたあと、このフレームのフェンス完了で done が立つようにコールバックを積む。
void RaytracingScene::FlushCompactionReadback(ID3D12GraphicsCommandList4* cmd)
{
    if (m_compactOpen.jobs.empty() || !cmd) return;
    ID3D12Resource* gpu = m_compactSizeGpu.GetResource();
    ID3D12Resource* rb  = m_compactSizeRb.GetResource();
    if (!gpu || !rb)
    {
        for (const CompactJob& j : m_compactOpen.jobs) m_compactFreeSlots.push_back(j.slot);
        m_compactOpen = CompactBatch{};
        return;
    }

    // postbuild info の書き込み（ビルドの一部）→ コピー元読み。
    RtUavBarrier(cmd);
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = gpu;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    cmd->ResourceBarrier(1, &b);
    for (const CompactJob& j : m_compactOpen.jobs)   // 1 スロット 8 バイトずつ（他のスロットの読み戻しを上書きしない）
        cmd->CopyBufferRegion(rb, static_cast<u64>(j.slot) * sizeof(u64), gpu, static_cast<u64>(j.slot) * sizeof(u64), sizeof(u64));
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    cmd->ResourceBarrier(1, &b);

    m_compactOpen.done = std::make_shared<std::atomic<bool>>(false);
    DeferredRelease::Defer(&OnCompactBatchDone,
                           reinterpret_cast<u64>(new std::shared_ptr<std::atomic<bool>>(m_compactOpen.done)), 0, 0);
    m_compactBatches.push_back(std::move(m_compactOpen));
    m_compactOpen = CompactBatch{};
}

// フェンスが完了したバッチの COMPACTED_SIZE を読み、小さいバッファへ COMPACT コピーして差し替える。
// ★差し替え前のバッファは GpuResource::ReleaseResource → DeferredRelease（このフレームの送出フェンスまで生きる）。
//   途中のフレーム（元の BLAS を TLAS 越しに読んでいる in-flight フレーム）は、すべてこのフレーム以前＝より小さいフェンス値なので、
//   それらが終わるまで元のバッファは解放されない。このフレームの TLAS は新しいバッファを指す。
void RaytracingScene::ProcessCompaction(GraphicsDevice& device, ID3D12GraphicsCommandList4* cmd)
{
    m_stats.compactedThisFrame = 0;
    const u64* sizes = static_cast<const u64*>(m_compactSizeRb.GetMappedPtr());
    u32 copies = 0;
    while (sizes && !m_compactBatches.empty() && copies < kCompactMaxPerFrame)
    {
        CompactBatch& bat = m_compactBatches.front();
        if (!bat.done || !bat.done->load(std::memory_order_acquire)) break;
        while (bat.next < bat.jobs.size() && copies < kCompactMaxPerFrame)
        {
            const CompactJob job = bat.jobs[bat.next++];
            const u64 compactedSize = sizes[job.slot];
            m_compactFreeSlots.push_back(job.slot);   // 読んだので返す
            auto it = m_blas.find(job.key);
            if (it == m_blas.end()) continue;          // その間に捨てられた / 作り直された
            BlasEntry& e = it->second;
            if (e.serial != job.serial || e.compactSlot != job.slot) continue;
            e.compactSlot = 0xFFFFFFFFu;
            const u64 oldBytes = e.as.GetSizeInBytes();
            if (compactedSize == 0 || ((compactedSize + kAsAlignment - 1) & ~(kAsAlignment - 1)) >= oldBytes)
                continue;   // 縮まない（小さい BLAS）。そのまま使う
            if (!e.asCompact.Initialize(device, compactedSize, RtBuffer::Kind::AccelStruct, L"BLAS (compacted)"))
                continue;   // VRAM 不足など: 元のまま
            cmd->CopyRaytracingAccelerationStructure(
                e.asCompact.GetGpuAddress(), e.as.GetGpuAddress(),
                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
            e.as.SwapWith(e.asCompact);   // as = 小さい方、asCompact = 元
            e.asCompact.Release();        // 元のバッファ: DeferredRelease へ（上の注意のとおり）
            const u64 newBytes = e.as.GetSizeInBytes();
            e.sizeInBytes   = newBytes;
            e.compactSaved  = oldBytes - newBytes;
            m_stats.blasBytes -= (std::min)(m_stats.blasBytes, oldBytes - newBytes);
            ++copies;
        }
        if (bat.next >= bat.jobs.size()) m_compactBatches.pop_front();
        else break;
    }
    if (copies > 0)
    {
        RtUavBarrier(cmd);   // コピー → 以後の TLAS ビルド / RayQuery
        m_stats.compactedThisFrame = copies;
        // インスタンス記述に入っている BLAS のアドレスが変わった＝静的キャッシュも TLAS の使い回しも捨てる。
        m_staticValid = false;
        m_cacheable   = false;
        m_tlasValid   = false;
    }
}

bool RaytracingScene::Build(GraphicsDevice& device, ID3D12GraphicsCommandList* cmd, const BuildDesc& d)
{
    m_tlasValid = false;
    m_cacheable = false;   // 途中で return した TLAS は使い回さない（最後まで通ったら立てる）
    if (!m_initialized || m_cmdList4Failed || !cmd) return false;

    // Gate 4: ID3D12GraphicsCommandList4。BuildRaytracingAccelerationStructure は List4 のメソッド。
    ComPtr<ID3D12GraphicsCommandList4> cmd4;
    if (FAILED(cmd->QueryInterface(IID_PPV_ARGS(&cmd4))))
    {
        m_cmdList4Failed = true;
        Logger::Warn("ID3D12GraphicsCommandList4 を取得できませんでした。レイトレーシングを無効にします");
        return false;
    }

    ++m_frameCounter;
    m_stats.blasCount = static_cast<u32>(m_blas.size());

    // W2-CF6: このフレームで建てた BLAS の COMPACTED_SIZE を読み戻しバッファへ写す（途中で return しても必ず積む）。
    struct CompactFlushGuard
    {
        RaytracingScene* self; ID3D12GraphicsCommandList4* c;
        ~CompactFlushGuard() { self->FlushCompactionReadback(c); }
    } compactFlushGuard{this, cmd4.Get()};

    const u32 limit = (std::min)((d.maxInstances > 0) ? d.maxInstances : kMaxRtInstances,
                                 kMaxRtInstances);

    // ---- 静的部分のキャッシュ（スキンドだけ毎フレーム変わるシーン向け）----
    //  cacheMode   : 呼び出し元が静的ハッシュを渡した＝静的を先頭・スキンドを後ろに並べる（InstanceID も同じ並び）。
    //  reuseStatic : 静的は前回の CPU 側コピーを memcpy する。m_pending にはスキンドしか入っていない
    //                （Feed が静的の詰め込みを飛ばした）。判定は呼び出し元が CanReuseStatic で先に済ませている。
    const bool cacheMode   = (d.staticHash != 0);
    const bool reuseStatic = cacheMode && d.reuseStatic;
    // CanReuseStatic はコンパクション待ちのとき false を返す（呼び出し元が組み直す側へ来る）。ここは中身だけを見る。
    if (reuseStatic && !(m_staticValid && d.staticHash == m_staticHash
                         && !m_staticDescs.empty() && m_staticDescs.size() == m_staticGeos.size()))
    {
        // Feed と食い違った（起きないはず）。静的が欠けた TLAS を建てないよう、このフレームは諦める。
        m_staticValid = false;
        return false;
    }
    if (reuseStatic)
    {
        // 念のため: 静的が混じっていても使わない（キャッシュ側が正）。
        m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(),
                        [](const PendingInstance& p) { return !p.dynamic && p.skinnedKey == 0; }), m_pending.end());
    }
    // W2-CF6: 建て終えた BLAS を小さいバッファへ差し替える。静的キャッシュを使うフレームでは来ない
    // （CanReuseStatic がコンパクション待ちのとき false を返すので、呼び出し元は静的も詰め直す）。
    if (!reuseStatic)
        ProcessCompaction(device, cmd4.Get());
    const u32 staticCached = reuseStatic ? static_cast<u32>(m_staticDescs.size()) : 0u;
    const u32 pendLimit    = (limit > staticCached) ? (limit - staticCached) : 0u;

    if (m_pending.size() > pendLimit)
    {
        // 上限超過。カメラに近い順で残す（遠景を落としても影 / AO への寄与は小さい）。
        std::nth_element(m_pending.begin(), m_pending.begin() + pendLimit, m_pending.end(),
            [](const PendingInstance& a, const PendingInstance& b) { return a.distSq < b.distSq; });
        m_stats.droppedOverLimit = static_cast<u32>(m_pending.size()) - pendLimit;
        m_pending.resize(pendLimit);
    }
    const u32 totalInstances = staticCached + static_cast<u32>(m_pending.size());
    if (totalInstances == 0) return false;

    // ---- インスタンス記述を書く（BLAS は必要になった時点で遅延構築）----
    // ★リング添字は d.frameIndex ではなく「実際に書いた回数」(m_writeSlot)。理由はヘッダ参照。
    const u32 slot = m_writeSlot % FrameResources::kFrameCount;
    RtBuffer& descBuf = m_instanceDescs[slot];
    const u64 needBytes = static_cast<u64>(totalInstances) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
    if (!descBuf.EnsureCapacity(device, needBytes, RtBuffer::Kind::Upload, L"TLAS instance descs"))
        return false;

    auto* descs = static_cast<D3D12_RAYTRACING_INSTANCE_DESC*>(descBuf.GetMappedPtr());
    if (!descs) return false;

    // GeometryInfo テーブル（ヒット点で頂点属性 / アルベドを引くため）。
    // ★インスタンス記述とまったく同じ添字で書く。下のループの count が両方の添字になる。
    RtBuffer& geoBuf = m_geoInfos[slot];
    GeometryInfo* geos = nullptr;
    if (geoBuf.EnsureCapacity(device, static_cast<u64>(totalInstances) * sizeof(GeometryInfo),
                              RtBuffer::Kind::Upload, L"RT geometry info"))
        geos = static_cast<GeometryInfo*>(geoBuf.GetMappedPtr());
    m_geoInfoAddress = geos ? geoBuf.GetGpuAddress() : 0;
    // ここまで来たらこのスロットへ書く＝次の構築は次のスロットを使う。
    m_writeSlot = (m_writeSlot + 1) % FrameResources::kFrameCount;

    u32 budget      = d.maxBlasBuildsPerFrame;
    u32 skinBudget  = d.maxSkinnedTrianglesPerFrame;
    u32 count       = 0;
    // 近いものから処理する＝予算が切れたときに古いポーズで残るのは遠くのキャラになる。
    // （Metro Exodus の「見えている/近いものを優先」と同じ考え方の、最小の実装）
    auto byDist = [](const PendingInstance& a, const PendingInstance& b) { return a.distSq < b.distSq; };
    auto staticEnd = m_pending.begin();   // [begin, staticEnd) = 静的（cacheMode && !reuseStatic のときだけ非空）
    if (cacheMode && !reuseStatic)
    {
        staticEnd = std::partition(m_pending.begin(), m_pending.end(),
                                   [](const PendingInstance& p) { return !p.dynamic && p.skinnedKey == 0; });
        std::sort(m_pending.begin(), staticEnd, byDist);
        std::sort(staticEnd, m_pending.end(), byDist);
    }
    else
        std::sort(m_pending.begin(), m_pending.end(), byDist);
    m_stats.skinnedTriangles = 0;

    // GeometryInfo の統計（書いた 1 件ぶん）
    auto noteGeo = [&](const GeometryInfo& g)
    {
        if (g.vbSrvIndex != 0xFFFFFFFFu) ++m_stats.geoInfoWritten;
        const bool tex  = (g.baseColorSrvIndex != 0xFFFFFFFFu);
        const bool tint = (g.tint[0] != 1.0f || g.tint[1] != 1.0f || g.tint[2] != 1.0f);
        if (tex)  ++m_stats.geoInfoWithTexture;
        if (tint) ++m_stats.geoInfoWithTint;
        if (tex || tint) ++m_stats.geoInfoWithAlbedo;
        if (g.emissive[0] > 0.0f || g.emissive[1] > 0.0f || g.emissive[2] > 0.0f)
            ++m_stats.geoInfoWithEmissive;
    };
    // インスタンス記述 1 件を埋める（InstanceID = idx）。
    auto fillDesc = [](const PendingInstance& p, const BlasEntry* blas, u32 idx,
                       D3D12_RAYTRACING_INSTANCE_DESC& dst)
    {
        // ★Transform[3][4] は row-major 3x4（平行移動が 4 列目）。
        //   DirectXMath の行ベクトル規約のワールド行列 W に対して、これは
        //   transpose(W) の先頭 3 行そのもの。XMStoreFloat3x4 がまさに転置して書くので
        //   自前で並べ替えるコードは要らない（バイト一致。計画09 §4.3）。
        XMFLOAT3X4 t;
        XMStoreFloat3x4(&t, XMLoadFloat4x4(&p.world));
        static_assert(sizeof(t.m) == sizeof(dst.Transform), "3x4 transform layout mismatch");
        std::memcpy(dst.Transform, t.m, sizeof(dst.Transform));
        // ★GeometryInfo テーブルの添字。24bit なので kMaxRtInstances(32768) には十分。
        //   m_pending の添字ではなく「実際に書き出した順」であることが重要
        //   （距離順にソートしたうえ、BLAS が建っていないものは continue で飛んでいる）。
        dst.InstanceID                          = idx;
        dst.InstanceMask                        = 0xFF;
        dst.InstanceContributionToHitGroupIndex = 0;
        dst.Flags                               = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        dst.AccelerationStructure               = blas->as.GetGpuAddress();
    };

    if (reuseStatic)
    {
        // 静的は前回の CPU 側コピーをそのまま写す（アップロードヒープは読み戻さない）。
        std::memcpy(descs, m_staticDescs.data(), staticCached * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
        if (geos) std::memcpy(geos, m_staticGeos.data(), staticCached * sizeof(GeometryInfo));
        count = staticCached;
        if (geos)
        {
            m_stats.geoInfoWritten      += m_staticStat.geoWritten;
            m_stats.geoInfoWithAlbedo   += m_staticStat.albedo;
            m_stats.geoInfoWithTexture  += m_staticStat.texture;
            m_stats.geoInfoWithTint     += m_staticStat.tint;
            m_stats.geoInfoWithEmissive += m_staticStat.emissive;
        }
        m_stats.alphaTestInstances += m_staticStat.alphaTest;
        m_stats.tlasStaticReuseFrames = ++m_staticStreak;
    }
    else
    {
        m_staticStreak = 0;
        m_stats.tlasStaticReuseFrames = 0;
        if (cacheMode)
        {
            // 静的を CPU 側の std::vector に組み、キャッシュとして残してから GPU へ写す。
            m_staticValid = false;
            m_staticDescs.clear();
            m_staticGeos.clear();
            m_staticDescs.reserve(static_cast<size_t>(staticEnd - m_pending.begin()));
            m_staticGeos.reserve(m_staticDescs.capacity());
            const Stats before = m_stats;
            for (auto it = m_pending.begin(); it != staticEnd; ++it)
            {
                const BlasEntry* blas = EnsureBlas(device, cmd4.Get(), it->mesh, it->nonOpaque, budget);
                if (!blas) continue;   // まだ建っていない → m_blasDeferred が立ちキャッシュしない
                if (it->nonOpaque) ++m_stats.alphaTestInstances;
                D3D12_RAYTRACING_INSTANCE_DESC dd{};
                fillDesc(*it, blas, count, dd);
                m_staticDescs.push_back(dd);
                m_staticGeos.push_back(it->geo);
                if (geos) noteGeo(it->geo);
                ++count;
            }
            if (count > 0)
            {
                std::memcpy(descs, m_staticDescs.data(), count * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
                if (geos) std::memcpy(geos, m_staticGeos.data(), count * sizeof(GeometryInfo));
            }
            m_staticStat.alphaTest  = m_stats.alphaTestInstances  - before.alphaTestInstances;
            m_staticStat.geoWritten = m_stats.geoInfoWritten      - before.geoInfoWritten;
            m_staticStat.albedo     = m_stats.geoInfoWithAlbedo   - before.geoInfoWithAlbedo;
            m_staticStat.texture    = m_stats.geoInfoWithTexture  - before.geoInfoWithTexture;
            m_staticStat.tint       = m_stats.geoInfoWithTint     - before.geoInfoWithTint;
            m_staticStat.emissive   = m_stats.geoInfoWithEmissive - before.geoInfoWithEmissive;
            // 間引き / BLAS 遅延構築 / GeometryInfo 書けず のどれかがあれば使い回さない。
            m_staticValid = (m_stats.droppedOverLimit == 0) && (m_blasDeferred == 0)
                         && (geos != nullptr) && (count > 0);
            m_staticHash  = d.staticHash;
        }
    }

    const u32 staticWritten = count;   // これより後ろは動的側（スキンド / 動いた物）
    for (auto it = (cacheMode ? staticEnd : m_pending.begin()); it != m_pending.end(); ++it)
    {
        const PendingInstance& p = *it;
        const BlasEntry* blas = (p.skinnedKey != 0)
            ? EnsureSkinnedBlas(device, cmd4.Get(), p.skinnedKey, p.mesh,
                                p.deformedVb, p.vertexCount, p.poseHash, p.nonOpaque, skinBudget)
            : EnsureBlas(device, cmd4.Get(), p.mesh, p.nonOpaque, budget);
        if (!blas) continue;   // まだ建っていない（予算切れ / 不正なメッシュ）→ 次フレームで入る
        if (p.skinnedKey != 0)
        {
            ++m_stats.skinnedInstances;
            m_stats.skinnedTriangles += blas->triangles;
        }

        if (p.nonOpaque) ++m_stats.alphaTestInstances;

        fillDesc(p, blas, count, descs[count]);
        if (geos)
        {
            geos[count] = p.geo;
            noteGeo(p.geo);
        }
        ++count;
    }

    m_stats.blasCount = static_cast<u32>(m_blas.size());
    m_stats.alphaTestBlasCount = 0;
    m_stats.compactedBlasCount = 0;
    m_stats.compactSavedBytes  = 0;
    for (const auto& kv : m_blas)
    {
        if (kv.second.nonOpaque) ++m_stats.alphaTestBlasCount;
        if (kv.second.compactSaved > 0)
        {
            ++m_stats.compactedBlasCount;
            m_stats.compactSavedBytes += kv.second.compactSaved;
        }
    }
    m_stats.compactPendingCount = static_cast<u32>(m_compactOpen.jobs.size());
    for (const auto& b : m_compactBatches) m_stats.compactPendingCount += static_cast<u32>(b.jobs.size() - b.next);
    m_stats.compactionActive    = DeferredRelease::IsEnabled() && !m_compactBuffersFailed;
    if (count == 0) return false;

    // ---- TLAS を毎フレーム再構築 ----
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    inputs.DescsLayout   = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.Flags         = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    inputs.NumDescs      = count;
    inputs.InstanceDescs = descBuf.GetGpuAddress();

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    device.GetDevice()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    if (info.ResultDataMaxSizeInBytes == 0) return false;

    if (!m_tlas.EnsureCapacity(device, info.ResultDataMaxSizeInBytes,
                               RtBuffer::Kind::AccelStruct, L"TLAS"))
        return false;
    if (!m_tlasScratch.EnsureCapacity(device, info.ScratchDataSizeInBytes,
                                      RtBuffer::Kind::Scratch, L"TLAS scratch"))
        return false;

    // 前フレームの RayQuery がまだこの TLAS を読んでいる可能性がある（AS は状態遷移できないので
    // WAR の面倒も UAV バリアで見る）。BLAS ビルド → TLAS ビルドの依存もここで閉じる。
    RtUavBarrier(cmd);

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs                           = inputs;
    build.DestAccelerationStructureData    = m_tlas.GetGpuAddress();
    build.ScratchAccelerationStructureData = m_tlasScratch.GetGpuAddress();
    cmd4->BuildRaytracingAccelerationStructure(&build, 0, nullptr);

    // TLAS ビルド → RayQuery（読み）。これを忘れるとゴミの BVH を読む（デバッグレイヤは黙っている）。
    RtUavBarrier(cmd);

    m_stats.instances         = count;
    m_stats.tlasBytes         = info.ResultDataMaxSizeInBytes;
    m_stats.scratchBytes      = m_blasScratch.GetSizeInBytes() + m_tlasScratch.GetSizeInBytes();
    m_stats.instanceDescBytes = descBuf.GetSizeInBytes();
    m_tlasValid = true;

    // ---- この TLAS を次フレームで使い回してよいか ----
    // ・スキンド: 変形後頂点が毎フレーム変わる＝BLAS ごと作り直しになるので不可。
    // ・上限超過で間引き中: 残す 20k はカメラ距離で決まる＝カメラが動くと中身が変わるので不可。
    // ・BLAS の遅延構築が残っている: 欠けたままの TLAS を固定してしまうので不可。
    // ・GeometryInfo が書けなかった: アドレスが 0 のまま固定されるので不可。
    m_cacheable = (m_stats.skinnedInstances == 0)
               && (!cacheMode || count == staticWritten)   // 動的が 1 つでも入ったら使い回さない
               && (m_stats.droppedOverLimit == 0)
               && (m_blasDeferred == 0)
               && (geos != nullptr);
    return true;
}

} // namespace dx12e
