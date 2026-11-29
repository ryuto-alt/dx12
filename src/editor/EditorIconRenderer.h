#pragma once

#include <vector>
#include <directx/d3d12.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <entt/entt.hpp>
#include "core/Types.h"

namespace dx12e
{

class GraphicsDevice;
class EditorContext;

struct IconLineVertex
{
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 color;
};

// ビルボード用: ワールド中心 + スクリーン空間ピクセルオフセット。
// VS で常にカメラを向く一定スクリーンサイズの 2D アイコンになる。
struct IconBillboardVertex
{
    DirectX::XMFLOAT3 center;
    DirectX::XMFLOAT2 offset;  // ピクセル単位の 2D オフセット
    DirectX::XMFLOAT3 color;
};

class EditorIconRenderer
{
public:
    EditorIconRenderer() = default;
    ~EditorIconRenderer() = default;

    EditorIconRenderer(const EditorIconRenderer&) = delete;
    EditorIconRenderer& operator=(const EditorIconRenderer&) = delete;

    void Initialize(GraphicsDevice& device, DXGI_FORMAT rtvFormat, DXGI_FORMAT dsvFormat,
                    const std::wstring& shaderDir);

    // シェーダーホットリロード用。通常アイコン/ビルボード両 PSO を作り直す(ルートシグネチャ/頂点バッファは不変)。
    void RecreatePipelines(GraphicsDevice& device);

    void BeginFrame();

    // viewThroughCamera: いまビューがその視点・向きで描かれているカメラのエンティティ（無ければ entt::null）。
    //   そのカメラ自身の視錐台の枠は描かない（自分の視点から自分の枠を見ると、画面いっぱいのトンネルになる）。
    //   別のカメラの枠・選択したカメラの枠をシーンビューから眺める挙動は変えない。
    void CollectFromRegistry(entt::registry& registry, const EditorContext& ctx,
                             entt::entity viewThroughCamera = entt::null);

    // 直近の CollectFromRegistry で積んだカメラ視錐台の数（回帰テスト用。BeginFrame で 0 に戻る）
    int FrustumCountThisFrame() const { return m_frustumCount; }
    int CameraIconCountThisFrame() const { return m_cameraIconCount; }

    void Render(ID3D12GraphicsCommandList* cmdList,
                const DirectX::XMFLOAT4X4& viewProj,
                u32 screenW, u32 screenH);

private:
    void AddLine(DirectX::XMFLOAT3 a, DirectX::XMFLOAT3 b, DirectX::XMFLOAT3 color);

    // ビルボード（常にカメラを向く・一定スクリーンサイズ）アイコン
    void AddBillboardLine(const DirectX::XMFLOAT3& center,
                          DirectX::XMFLOAT2 a, DirectX::XMFLOAT2 b,
                          const DirectX::XMFLOAT3& color);

    // 常時表示: カメラの向きに追従する 3D カメラアイコン（本体＋前方レンズ）
    void AddCameraIcon(const DirectX::XMFLOAT3& pos,
                       const DirectX::XMFLOAT4& quat,
                       const DirectX::XMFLOAT3& color);

    // 常時表示: 小さなビルボードアイコン（どの角度からも見える）
    void AddDirLightIcon(const DirectX::XMFLOAT3& pos,
                         const DirectX::XMFLOAT3& color);

    void AddPointLightIcon(const DirectX::XMFLOAT3& pos,
                           const DirectX::XMFLOAT3& color);

    // 選択時のみ: 詳細表示
    void AddCameraFrustum(const DirectX::XMFLOAT3& pos,
                          const DirectX::XMFLOAT4& quat,
                          f32 fovDegrees, f32 nearClip, f32 farClip,
                          const DirectX::XMFLOAT3& color,
                          bool ortho = false, f32 orthoSize = 10.0f);

    void AddDirectionalArrow(const DirectX::XMFLOAT3& origin,
                             const DirectX::XMFLOAT3& direction,
                             f32 length,
                             const DirectX::XMFLOAT3& color);

    void AddPointLightSphere(const DirectX::XMFLOAT3& center,
                             f32 radius, u32 segments,
                             const DirectX::XMFLOAT3& color);

    static constexpr u32 kMaxVertices = 65536;
    // in-flight 多重度（SwapChain::kFrameCount と一致）。動的VBを区画リングで書き分ける
    static constexpr u32 kFrames      = 3;

    // 3D ライン（選択時の補助線: フラスタム / 範囲球 / 矢印）
    std::vector<IconLineVertex> m_vertices;
    int m_frustumCount = 0;   // 今フレームに積んだカメラ視錐台の数（テスト用）
    int m_cameraIconCount = 0;   // 同 カメラアイコンの数
    Microsoft::WRL::ComPtr<ID3D12Resource>       m_vertexBuffer;
    D3D12_VERTEX_BUFFER_VIEW                     m_vbView{};
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_rootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_pso;

    // ビルボード（常時表示の基本アイコン）
    std::vector<IconBillboardVertex> m_billboardVerts;
    Microsoft::WRL::ComPtr<ID3D12Resource>       m_billboardVB;
    D3D12_VERTEX_BUFFER_VIEW                     m_billboardVBView{};
    Microsoft::WRL::ComPtr<ID3D12RootSignature>  m_billboardRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>  m_billboardPSO;

    u32  m_frameIdx    = 0;   // 動的VBの書き込み区画（Render毎に巡回）
    bool m_initialized = false;

    // RecreatePipelines 用に保持
    std::wstring m_shaderDir;
    DXGI_FORMAT  m_rtvFormat = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT  m_dsvFormat = DXGI_FORMAT_UNKNOWN;
};

} // namespace dx12e
