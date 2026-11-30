#pragma once
// ===========================================================================
// ビューポートの床グリッドの描画の本体（W2-A5）。D3D12 のデバイスとコマンドリストだけに依存する
// （Application / FeatureRegistry を知らない）。EditorGridFeature がエンジンへつなぎ、
// tests/editor_grid_gpu_test.cpp が窓なしのデバイスで直接呼ぶ。
// 深度は読むだけ（DSV を束ねない・書かない）。定数は 1 フレーム 1 回の小さな CB（アップロードのリング）。
// ===========================================================================
#include <DirectXMath.h>
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <string>

namespace dx12e::editorgrid
{

struct GridDrawParams
{
    DirectX::XMFLOAT4X4 viewProj{};   // ジッタ無し（DirectXMath の並び。Camera::GetViewProjMatrix と同じ）
    DirectX::XMFLOAT4X4 proj{};       // 深度の線形化に proj._33 / _43 を使う（ジッタ無しのもの）
    DirectX::XMFLOAT3   camPos{};
    DirectX::XMFLOAT3   camFwd{0.0f, 0.0f, 1.0f};   // カメラの前方（ワールド）
    bool   ortho = false;
    float  planeY = 0.0f;
    float  minorSpacing = 0.5f;                     // 主線は 5 倍
    float  hairPx = 1.0f, accentPx = 2.0f;          // 細線 / 主線・原点線の幅（px）
    float  opacity = 1.0f;                          // 濃さ（設定。0..1）
    unsigned vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;   // バックバッファ上のビューポート
    unsigned internalW = 0, internalH = 0;          // 深度のレンダー解像度
    bool   hasDepth = false;
    float  colMinor[4]{}, colMajor[4]{}, colAxisX[4]{}, colAxisZ[4]{};   // rgb = sRGB（ストレート）, a = 不透明度
};

class EditorGridDraw
{
public:
    // shaderDir は EditorGrid_VS.cso / EditorGrid_PS.cso のあるフォルダ（末尾の区切りあり / なしのどちらでも）。
    bool Init(ID3D12Device* dev, DXGI_FORMAT rtvFormat, const std::wstring& shaderDir);
    bool Ready() const { return m_pso != nullptr; }
    // rtv へ描く。depthSrv はヒープの GPU ハンドル（R32_FLOAT の SRV。hasDepth のときだけ使う）。
    // 呼ぶ前に、depthSrv が属するシェーダ可視ヒープを cmd へ設定しておくこと。
    // 深度は PIXEL_SHADER_RESOURCE を含む状態で呼ぶこと。viewport / scissor / RTV は中で設定する（呼び出し側が戻す）。
    void Record(ID3D12GraphicsCommandList* cmd, unsigned ringIndex, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, const GridDrawParams& p);
    static constexpr unsigned kRing = 4;
    unsigned long long VramBytes() const { return m_cb ? static_cast<unsigned long long>(kSlot) * kRing : 0ull; }

private:
    static constexpr unsigned kSlot = 512;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_cb;
    unsigned char*                              m_cbMapped = nullptr;
};

} // namespace dx12e::editorgrid
