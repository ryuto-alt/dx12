#include "renderer/Mesh.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/UploadRing.h"
#include "core/Logger.h"
#include "core/LoadProfile.h"
#include "resource/ModelSceneCache.h"   // LOD のディスクキャッシュ
#include <algorithm>
#include <cstring>
#include <meshoptimizer.h>

using namespace DirectX;

namespace dx12e
{

Mesh::~Mesh()
{
    // RT 用バインドレス SRV を返す。ここが無かったので、Scene::Clear で捨てられる
    // メッシュのぶんだけヒープが減り続けていた（DXR/DDGI 有効時のみ払い出される）。
    if (m_rtSrvHeap)
    {
        if (m_vbSrvIndex != 0xFFFFFFFFu) m_rtSrvHeap->Free(m_vbSrvIndex);
        if (m_ibSrvIndex != 0xFFFFFFFFu) m_rtSrvHeap->Free(m_ibSrvIndex);
    }
}

void Mesh::EnsureRaytracingSrvs(GraphicsDevice& device, DescriptorHeap& srvHeap)
{
    // 版が同じなら何もしない（毎フレーム呼ばれる想定）。
    if (m_vbSrvIndex != 0xFFFFFFFFu && m_srvGeometryVersion == m_geometryVersion)
        return;

    // 初回だけ index を取る。VB の作り直しでは同じ index へ張り直すので、
    // ヒープの使用量はメッシュ 1 個あたり 2 個で頭打ちになる。
    if (m_vbSrvIndex == 0xFFFFFFFFu)
    {
        // ★AllocateIndex はヒープ枯渇時に throw する。RT のためだけに起動を落とさないよう
        //   ここで握って「バインドレス無し」に縮退させる（呼び出し側が index を見て判断する）。
        try
        {
            m_vbSrvIndex = srvHeap.AllocateIndex();
            m_ibSrvIndex = srvHeap.AllocateIndex();
            m_rtSrvHeap  = &srvHeap;   // デストラクタで返すため
        }
        catch (const std::exception& e)
        {
            Logger::Warn("バインドレス用 SRV を確保できませんでした（RT のヒット点情報は無効）: {}",
                         e.what());
            m_vbSrvIndex = 0xFFFFFFFFu;
            m_ibSrvIndex = 0xFFFFFFFFu;
            return;
        }
    }

    m_vertexBuffer.CreateSRV(device, srvHeap.GetCpuHandle(m_vbSrvIndex));
    m_indexBuffer.CreateSRV(device, srvHeap.GetCpuHandle(m_ibSrvIndex));   // ★BLAS と同じ LOD0
    m_srvGeometryVersion = m_geometryVersion;
}

static const D3D12_INPUT_ELEMENT_DESC kInputLayout[] =
{
    { "POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "COLOR",        0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,       0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "TANGENT",      0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT,  0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "BLENDWEIGHT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
};

void Mesh::Initialize(GraphicsDevice& device,
                      const std::vector<Vertex>& inVertices,
                      const std::vector<u32>& inIndices,
                      ID3D12GraphicsCommandList* cmd)
{
    // meshoptimizer 定石パイプライン: 完全重複頂点の融合 → 頂点キャッシュ最適化 → フェッチ最適化。
    // DCC エクスポート(GLB 等)は UV/法線シームで頂点が分割され、素通しだと
    // ポストトランスフォームキャッシュがほぼ効かず、ハイポリ大量描画で頂点処理律速になる。
    std::vector<Vertex> vertices;
    std::vector<u32>    indices;
    if (!inVertices.empty() && !inIndices.empty())
    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::MeshOptimize);
        std::vector<u32> remap(inVertices.size());
        const size_t unique = meshopt_generateVertexRemap(remap.data(),
            inIndices.data(), inIndices.size(),
            inVertices.data(), inVertices.size(), sizeof(Vertex));
        vertices.resize(unique);
        indices.resize(inIndices.size());
        meshopt_remapVertexBuffer(vertices.data(), inVertices.data(), inVertices.size(),
                                  sizeof(Vertex), remap.data());
        meshopt_remapIndexBuffer(indices.data(), inIndices.data(), inIndices.size(), remap.data());
        meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), unique);
        meshopt_optimizeVertexFetch(vertices.data(), indices.data(), indices.size(),
                                    vertices.data(), unique, sizeof(Vertex));
    }
    else
    {
        vertices = inVertices;
        indices  = inIndices;
    }

    // AABB + 頂点データキャッシュ
    m_verticesCache = vertices;  // UV スケール用に全頂点を保持
    // レイ-三角形判定（エディタの精密ピッキング）用に LOD0 のインデックスも保持する。
    // GPU(DEFAULT ヒープ)へ上げた後は CPU から読み戻せないため「必要になってから作る」が
    // できない＝ここで素直にコピーする。m_positions と同じリマップ後の並びなので対で使える。
    m_indicesCache = indices;
    m_positions.clear();
    if (!vertices.empty())
    {
        m_aabbMin = m_aabbMax = vertices[0].position;
        m_positions.reserve(vertices.size());
        for (const auto& v : vertices)
        {
            m_positions.push_back(v.position);
            m_aabbMin.x = (std::min)(m_aabbMin.x, v.position.x);
            m_aabbMin.y = (std::min)(m_aabbMin.y, v.position.y);
            m_aabbMin.z = (std::min)(m_aabbMin.z, v.position.z);
            m_aabbMax.x = (std::max)(m_aabbMax.x, v.position.x);
            m_aabbMax.y = (std::max)(m_aabbMax.y, v.position.y);
            m_aabbMax.z = (std::max)(m_aabbMax.z, v.position.z);
        }
    }

    {
        loadprof::ScopedLoadTimer lt(loadprof::Slot::MeshUpload);
        m_vertexBuffer.Initialize(device,
                                  vertices.data(),
                                  static_cast<u32>(vertices.size() * sizeof(Vertex)),
                                  static_cast<u32>(sizeof(Vertex)),
                                  cmd);

        m_indexBuffer.Initialize(device,
                                 indices.data(),
                                 static_cast<u32>(indices.size()),
                                 cmd);
    }

    loadprof::ScopedLoadTimer lt(loadprof::Slot::MeshLod);
    GenerateLods(device, vertices, indices, cmd);
}

// LOD キャッシュのキー = 位置 + インデックス + 簡略化の設定の版（下の kSpecs / kSimplifyOpts を変えたら kLodAlgoVersion を上げる）。
static uint64_t LodCacheKey(const std::vector<Vertex>& vertices, const std::vector<u32>& indices)
{
    constexpr uint64_t kLodAlgoVersion = 1;
    constexpr uint64_t kPrime = 1099511628211ull;
    uint64_t h = 1469598103934665603ull ^ (kLodAlgoVersion * kPrime) ^ (static_cast<uint64_t>(MESHOPTIMIZER_VERSION) << 32);
    const auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; };
    mix(vertices.size());
    mix(indices.size());
    for (const auto& v : vertices)
    {
        uint64_t xy = 0;
        uint32_t z  = 0;
        std::memcpy(&xy, &v.position.x, 8);
        std::memcpy(&z, &v.position.z, 4);
        mix(xy);
        mix(z);
    }
    size_t i = 0;
    for (; i + 2 <= indices.size(); i += 2) mix(static_cast<uint64_t>(indices[i]) | (static_cast<uint64_t>(indices[i + 1]) << 32));
    if (i < indices.size()) mix(indices[i]);
    return h == 0 ? 1 : h;
}

// meshoptimizer で LOD1(~30%) / LOD2(~10%) のインデックスを生成する。
// 頂点バッファは全LODで共有（simplify はインデックスの間引きのみ＝スキニングもそのまま動く）。
// 前LODからさらに簡略化する方式（高速で遷移も滑らか）。
void Mesh::GenerateLods(GraphicsDevice& device,
                        const std::vector<Vertex>& vertices,
                        const std::vector<u32>& indices,
                        ID3D12GraphicsCommandList* cmd)
{
    m_lodCount = 1;
    // 小さいメッシュはLOD不要（切替の手間のほうが高くつく）
    if (vertices.empty() || indices.size() < 3000) return;

    // ディスクの LOD キャッシュ（ModelLoader がモデルを読んでいる間だけ有効。assets/.modelcache/）。
    // 簡略化は位置とインデックスだけで決まるので、その 2 つのハッシュで引く。
    uint64_t cacheKey = 0;
    std::vector<std::vector<u32>> built;
    if (modelcache::LodCacheActive())
    {
        cacheKey = LodCacheKey(vertices, indices);
        std::vector<std::vector<u32>> cached;
        if (modelcache::FindLods(cacheKey, cached))
        {
            for (const auto& lod : cached)
            {
                if (m_lodCount >= kMaxLods || lod.empty()) break;
                m_lodIndexBuffers[m_lodCount - 1].Initialize(device, lod.data(), static_cast<u32>(lod.size()), cmd);
                ++m_lodCount;
            }
            return;
        }
    }

    struct LodSpec { f32 targetRatio; f32 maxError; };
    static constexpr LodSpec kSpecs[kMaxLods - 1] =
        { {0.30f, 0.010f}, {0.10f, 0.025f}, {0.03f, 0.060f}, {0.01f, 0.150f} };
    // ★maxError は meshopt の相対誤差（メッシュ範囲 = 2*半径 に対する比）。「その LOD に切り替わる距離で
    //   画面上 1.5px 以内」から逆算した値（切替距離は半径の 12/27/75/190 倍＝ kLodScaleDefault=1.5、
    //   1080p / FOV60 で 1px ≒ 0.001rad）。旧値 0.05/0.25/0.45/0.65 は LOD2 で範囲の 25% まで
    //   崩れて良いことになり、遠景で形が変わるのが見えていた（2026-10-17）。
    //   効かないメッシュは下の「有意に減らなければ打ち切り」で LOD 数が減るだけで、絵は劣化しない。

    // Permissive: DCCエクスポート品はUV/法線シームで頂点が全スプリットされがちで、
    // 既定では全エッジが境界扱い＝簡略化がほぼ進まない（例: Blender GLB が 755712→755706）。
    // シームをまたぐコラプスを許可して実効を出す。Prune で分離小片も除去。
    constexpr unsigned kSimplifyOpts = meshopt_SimplifyPermissive | meshopt_SimplifyPrune;

    const u32* srcIdx   = indices.data();
    size_t     srcCount = indices.size();
    std::vector<u32> prev;
    for (const auto& spec : kSpecs)
    {
        size_t target = static_cast<size_t>(static_cast<f64>(indices.size()) * spec.targetRatio);
        target = (std::max<size_t>)(target - target % 3, 96);

        std::vector<u32> dst(srcCount);
        f32 err = 0.0f;
        const size_t n = meshopt_simplify(dst.data(), srcIdx, srcCount,
                                          &vertices[0].position.x, vertices.size(), sizeof(Vertex),
                                          target, spec.maxError, kSimplifyOpts, &err);
        // 有意に減らなければ以降のLODは諦める（UV/法線の切れ目が多い形状など）
        if (n == 0 || n >= srcCount - srcCount / 10)
        {
            Logger::Info("Mesh LOD{}: 簡略化が効かず打ち切り ({} -> {} idx, err={:.4f})",
                         m_lodCount, srcCount, n, err);
            break;
        }
        Logger::Info("Mesh LOD{}: {} -> {} idx (err={:.4f})", m_lodCount, srcCount, n, err);

        dst.resize(n);
        meshopt_optimizeVertexCache(dst.data(), dst.data(), n, vertices.size());
        m_lodIndexBuffers[m_lodCount - 1].Initialize(device, dst.data(), static_cast<u32>(n), cmd);
        ++m_lodCount;
        if (cacheKey != 0) built.push_back(dst);

        prev     = std::move(dst);
        srcIdx   = prev.data();
        srcCount = prev.size();
    }
    if (cacheKey != 0) modelcache::StoreLods(cacheKey, built);   // 簡略化が効かなかった（空）も覚えて次回は試さない
}

void Mesh::FinishUpload()
{
    m_vertexBuffer.FinishUpload();
    m_indexBuffer.FinishUpload();
    for (u32 i = 1; i < m_lodCount; ++i)
        m_lodIndexBuffers[i - 1].FinishUpload();
}

void Mesh::InitializeDynamic(GraphicsDevice& device,
                             const std::vector<Vertex>& vertices,
                             const std::vector<u32>& indices,
                             ID3D12GraphicsCommandList* cmd)
{
    if (vertices.empty() || indices.empty()) return;

    // 頂点順を保つのが目的なので meshoptimizer は通さない。LOD も作らない
    // （地形は 1 エンティティなので LOD の得よりも「部分更新できる」ほうが効く）。
    m_verticesCache = vertices;
    m_indicesCache  = indices;
    m_lodCount      = 1;

    m_indexBuffer.Initialize(device, indices.data(), static_cast<u32>(indices.size()), cmd);
    UploadVertexCache(device, cmd);
    m_indexBuffer.FinishUpload();
}

void Mesh::UploadVertexCache(GraphicsDevice& device, ID3D12GraphicsCommandList* cmd)
{
    if (m_verticesCache.empty()) return;

    // AABB（フラスタムカリング用）と位置キャッシュ（レイ-三角形ピッキング用）を取り直す。
    m_positions.clear();
    m_positions.reserve(m_verticesCache.size());
    m_aabbMin = m_aabbMax = m_verticesCache[0].position;
    for (const auto& v : m_verticesCache)
    {
        m_positions.push_back(v.position);
        m_aabbMin.x = (std::min)(m_aabbMin.x, v.position.x);
        m_aabbMin.y = (std::min)(m_aabbMin.y, v.position.y);
        m_aabbMin.z = (std::min)(m_aabbMin.z, v.position.z);
        m_aabbMax.x = (std::max)(m_aabbMax.x, v.position.x);
        m_aabbMax.y = (std::max)(m_aabbMax.y, v.position.y);
        m_aabbMax.z = (std::max)(m_aabbMax.z, v.position.z);
    }

    m_vertexBuffer.Initialize(device,
                              m_verticesCache.data(),
                              static_cast<u32>(m_verticesCache.size() * sizeof(Vertex)),
                              static_cast<u32>(sizeof(Vertex)),
                              cmd);
    // ステージングは DeferredRelease 経由（フェンス完了まで生存）なので即返して安全。
    m_vertexBuffer.FinishUpload();
    ++m_geometryVersion;   // GPU VA が変わった → DXR の BLAS キャッシュを無効化させる
}

void Mesh::InitializeAsBox(GraphicsDevice& device)
{
    // 24 vertices (4 per face), 36 indices (6 per face)
    // Center at origin, size 1x1x1 => half-extent = 0.5
    const f32 h = 0.5f;

    const XMFLOAT4 white = {1, 1, 1, 1};

    // UV corners
    const XMFLOAT2 uv00 = {0, 0};
    const XMFLOAT2 uv10 = {1, 0};
    const XMFLOAT2 uv11 = {1, 1};
    const XMFLOAT2 uv01 = {0, 1};

    // TANGENT は各面の「U が増える向き」。w は cross(N,T) が V の向きと一致するかの符号で、
    // 全面 +1 になる（下の UV 割り当てから手計算。PBR.hlsli の PerturbNormal と同じ規約）。
    // ★これが (0,0,0,1) のままだと、法線マップを貼ったとき PerturbNormal の
    //   normalize(0) が NaN になる（#26 でプリミティブにも法線マップが効くようになったため必要）。
    const XMFLOAT4 tPX = { 1,  0,  0, 1};
    const XMFLOAT4 tNX = {-1,  0,  0, 1};
    const XMFLOAT4 tPY = { 0,  1,  0, 1};
    const XMFLOAT4 tPZ = { 0,  0,  1, 1};
    const XMFLOAT4 tNZ = { 0,  0, -1, 1};

    std::vector<Vertex> vertices =
    {
        // +Y face (top) - normal (0, 1, 0)
        { {-h,  h, -h}, { 0,  1,  0}, white, uv00, tPZ },
        { {-h,  h,  h}, { 0,  1,  0}, white, uv10, tPZ },
        { { h,  h,  h}, { 0,  1,  0}, white, uv11, tPZ },
        { { h,  h, -h}, { 0,  1,  0}, white, uv01, tPZ },

        // -Y face (bottom) - normal (0, -1, 0)
        { {-h, -h,  h}, { 0, -1,  0}, white, uv00, tNZ },
        { {-h, -h, -h}, { 0, -1,  0}, white, uv10, tNZ },
        { { h, -h, -h}, { 0, -1,  0}, white, uv11, tNZ },
        { { h, -h,  h}, { 0, -1,  0}, white, uv01, tNZ },

        // +X face (right) - normal (1, 0, 0)
        { { h, -h, -h}, { 1,  0,  0}, white, uv00, tPY },
        { { h,  h, -h}, { 1,  0,  0}, white, uv10, tPY },
        { { h,  h,  h}, { 1,  0,  0}, white, uv11, tPY },
        { { h, -h,  h}, { 1,  0,  0}, white, uv01, tPY },

        // -X face (left) - normal (-1, 0, 0)
        { {-h, -h,  h}, {-1,  0,  0}, white, uv00, tPY },
        { {-h,  h,  h}, {-1,  0,  0}, white, uv10, tPY },
        { {-h,  h, -h}, {-1,  0,  0}, white, uv11, tPY },
        { {-h, -h, -h}, {-1,  0,  0}, white, uv01, tPY },

        // +Z face (front) - normal (0, 0, 1)
        { {-h, -h,  h}, { 0,  0,  1}, white, uv00, tPX },
        { { h, -h,  h}, { 0,  0,  1}, white, uv10, tPX },
        { { h,  h,  h}, { 0,  0,  1}, white, uv11, tPX },
        { {-h,  h,  h}, { 0,  0,  1}, white, uv01, tPX },

        // -Z face (back) - normal (0, 0, -1)
        { { h, -h, -h}, { 0,  0, -1}, white, uv00, tNX },
        { {-h, -h, -h}, { 0,  0, -1}, white, uv10, tNX },
        { {-h,  h, -h}, { 0,  0, -1}, white, uv11, tNX },
        { { h,  h, -h}, { 0,  0, -1}, white, uv01, tNX },
    };

    std::vector<u32> indices =
    {
        // +Y
         0,  1,  2,   0,  2,  3,
        // -Y
         4,  5,  6,   4,  6,  7,
        // +X
         8,  9, 10,   8, 10, 11,
        // -X
        12, 13, 14,  12, 14, 15,
        // +Z
        16, 17, 18,  16, 18, 19,
        // -Z
        20, 21, 22,  20, 22, 23,
    };

    Initialize(device, vertices, indices);
}

void Mesh::InitializeAsPlane(GraphicsDevice& device, f32 size, u32 subdivisions)
{
    const f32 half = size * 0.5f;
    const XMFLOAT3 normal = {0, 1, 0};
    const XMFLOAT4 white = {1, 1, 1, 1};
    const f32 uvScale = size;  // 1m = 1UV unit（グリッドシェーダー用）

    std::vector<Vertex> vertices;
    std::vector<u32> indices;

    u32 vertsPerSide = subdivisions + 1;
    f32 step = size / static_cast<f32>(subdivisions);

    for (u32 z = 0; z < vertsPerSide; ++z)
    {
        for (u32 x = 0; x < vertsPerSide; ++x)
        {
            f32 px = -half + static_cast<f32>(x) * step;
            f32 pz = -half + static_cast<f32>(z) * step;
            f32 u = static_cast<f32>(x) / static_cast<f32>(subdivisions) * uvScale;
            f32 v = static_cast<f32>(z) / static_cast<f32>(subdivisions) * uvScale;
            // U は +X、V は +Z。cross(N,T) = (0,0,-1) なので w = -1（法線マップ用）
            vertices.push_back({{px, 0, pz}, normal, white, {u, v}, {1.0f, 0.0f, 0.0f, -1.0f}});
        }
    }

    for (u32 z = 0; z < subdivisions; ++z)
    {
        for (u32 x = 0; x < subdivisions; ++x)
        {
            u32 i0 = z * vertsPerSide + x;
            u32 i1 = i0 + 1;
            u32 i2 = i0 + vertsPerSide;
            u32 i3 = i2 + 1;
            indices.insert(indices.end(), {i0, i2, i1, i1, i2, i3});
        }
    }

    Initialize(device, vertices, indices);
}

void Mesh::InitializeAsSphere(GraphicsDevice& device, f32 radius, u32 slices, u32 stacks)
{
    const XMFLOAT4 white = {1, 1, 1, 1};

    std::vector<Vertex> vertices;
    std::vector<u32> indices;

    for (u32 stack = 0; stack <= stacks; ++stack)
    {
        f32 phi = XM_PI * static_cast<f32>(stack) / static_cast<f32>(stacks);
        f32 sinPhi = sinf(phi);
        f32 cosPhi = cosf(phi);

        for (u32 slice = 0; slice <= slices; ++slice)
        {
            f32 theta = XM_2PI * static_cast<f32>(slice) / static_cast<f32>(slices);
            f32 sinTheta = sinf(theta);
            f32 cosTheta = cosf(theta);

            XMFLOAT3 normal = {sinPhi * cosTheta, cosPhi, sinPhi * sinTheta};
            XMFLOAT3 pos = {normal.x * radius, normal.y * radius, normal.z * radius};
            XMFLOAT2 uv = {
                static_cast<f32>(slice) / static_cast<f32>(slices),
                static_cast<f32>(stack) / static_cast<f32>(stacks)
            };
            // U は theta 方向。T = d(pos)/d(theta) を正規化したもの。
            // cross(N,T) が d(pos)/d(phi)（= V 方向）と一致するので w = +1。
            const XMFLOAT4 tangent = {-sinTheta, 0.0f, cosTheta, 1.0f};
            vertices.push_back({pos, normal, white, uv, tangent});
        }
    }

    for (u32 stack = 0; stack < stacks; ++stack)
    {
        for (u32 slice = 0; slice < slices; ++slice)
        {
            u32 i0 = stack * (slices + 1) + slice;
            u32 i1 = i0 + 1;
            u32 i2 = i0 + (slices + 1);
            u32 i3 = i2 + 1;
            // Box / Plane と同じ「cross(v1-v0, v2-v0) が外向き」の並び（SV_IsFrontFace=表）。
            // 以前の (i0,i2,i1) は面法線が内向きで、深度プリパスの G-Buffer が裏面扱いで
            // 法線を反転し、RT-AO / SSR / SSGI が球の内側を見ていた。
            indices.insert(indices.end(), {i0, i1, i2, i1, i3, i2});
        }
    }

    Initialize(device, vertices, indices);
}

const D3D12_INPUT_ELEMENT_DESC* Mesh::GetInputLayout()
{
    return kInputLayout;
}

u32 Mesh::GetInputLayoutCount()
{
    return static_cast<u32>(std::size(kInputLayout));
}

// slot0 = 既存の頂点レイアウト全7要素、slot1 = MeshInstanceData(64B, PER_INSTANCE)。
static const D3D12_INPUT_ELEMENT_DESC kInstancedInputLayout[] =
{
    { "POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "COLOR",        0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,       0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "TANGENT",      0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT,  0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "BLENDWEIGHT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    // --- slot1 PER_INSTANCE: MeshInstanceData ---
    { "TEXCOORD",  8, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD",  9, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD", 10, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD", 11, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
};

const D3D12_INPUT_ELEMENT_DESC* Mesh::GetInstancedInputLayout()
{
    return kInstancedInputLayout;
}

u32 Mesh::GetInstancedInputLayoutCount()
{
    return static_cast<u32>(std::size(kInstancedInputLayout));
}

// 速度パス専用: slot0(頂点7要素) + slot1(MeshInstanceData 64B) + slot2(MeshInstancePrevData 48B)。
// slot1 までは kInstancedInputLayout と完全に同一（VelocityPrepassInstanced.hlsl の VSInput も同順）。
static const D3D12_INPUT_ELEMENT_DESC kVelocityInstancedInputLayout[] =
{
    { "POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "COLOR",        0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,       0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "TANGENT",      0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT,  0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    { "BLENDWEIGHT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    // --- slot1 PER_INSTANCE: MeshInstanceData（現フレームのワールド行列）---
    { "TEXCOORD",  8, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD",  9, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD", 10, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD", 11, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    // --- slot2 PER_INSTANCE: MeshInstancePrevData（前フレームのワールド行列）---
    { "TEXCOORD", 12, DXGI_FORMAT_R32G32B32A32_FLOAT, 2,  0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD", 13, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 16, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
    { "TEXCOORD", 14, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 32, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
};

const D3D12_INPUT_ELEMENT_DESC* Mesh::GetVelocityInstancedInputLayout()
{
    return kVelocityInstancedInputLayout;
}

u32 Mesh::GetVelocityInstancedInputLayoutCount()
{
    return static_cast<u32>(std::size(kVelocityInstancedInputLayout));
}

void Mesh::ApplyUVScale(GraphicsDevice& device, float scaleU, float scaleV)
{
    if (m_verticesCache.empty()) return;

    // オリジナル UV からスケール（累積しない）
    auto scaled = m_verticesCache;
    for (auto& v : scaled)
    {
        v.texCoord.x *= scaleU;
        v.texCoord.y *= scaleV;
    }

    UploadContext vram;   // コマンドリストを受け取らないので Copy キューで VRAM へ
    m_vertexBuffer.Initialize(device,
                              scaled.data(),
                              static_cast<u32>(scaled.size() * sizeof(Vertex)),
                              static_cast<u32>(sizeof(Vertex)));
    ++m_geometryVersion;
}

void Mesh::SetVertexColor(GraphicsDevice& device, float r, float g, float b, float a)
{
    if (m_verticesCache.empty()) return;

    // キャッシュごと色を確定（以後の ApplyUVScale でも色が保たれる）
    for (auto& v : m_verticesCache)
        v.color = { r, g, b, a };

    UploadContext vram;
    m_vertexBuffer.Initialize(device,
                              m_verticesCache.data(),
                              static_cast<u32>(m_verticesCache.size() * sizeof(Vertex)),
                              static_cast<u32>(sizeof(Vertex)));
    ++m_geometryVersion;
}

} // namespace dx12e
