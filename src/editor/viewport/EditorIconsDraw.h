#pragma once
// ===========================================================================
// ビューポートのアイコン（SDF）と補助線の描画の本体（W2-A6 / RM-W2B2）。D3D12 のデバイスとコマンドリストだけに依存する
// （Application / FeatureRegistry を知らない）。EditorIconsFeature がエンジンへつなぎ、tests/editor_icons_gpu_test.cpp が窓なしのデバイスで直接呼ぶ。
// 深度は読むだけ（DSV を束ねない・書かない）。1 フレーム 1 回、補助線 → アイコンの順に描く（アイコンが線の上に載る）。
// 頂点はインスタンスの動的バッファ（アップロードのリング。区画 = ringIndex % kRing）。SRV は呼び出し側が作る（アトラスは CreateAtlas で作った資源）。
// ===========================================================================
#include <DirectXMath.h>
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace dx12e::editoricons
{

// アイコン 1 個（32B。IconSdf.hlsl の入力と一致）。
struct IconInstance
{
    float    center[3];
    uint32_t cell;      // アトラスのセル番号（ViewportIcons.gen.h の kVpIcon_*）
    uint32_t color;     // R8G8B8A8_UNORM（r | g << 8 | b << 16 | a << 24）。sRGB のまま
    uint32_t flags;     // kFlagHover / kFlagSelected
    float    scale;     // 大きさの倍率（1 = 20 論理 px。遠方の縮小は VS が別に掛ける）
    uint32_t pad = 0;
    static constexpr uint32_t kFlagHover = 1u;
    static constexpr uint32_t kFlagSelected = 2u;
};
static_assert(sizeof(IconInstance) == 32, "IconInstance は 32B");

// 補助線の線分 1 本（48B。EditorLines.hlsl の入力と一致）。
struct LineInstance
{
    float    p0[3];
    float    s0;        // p0 までの累積の長さ（m。破線用）
    float    p1[3];
    float    s1;
    uint32_t color;     // R8G8B8A8_UNORM
    float    widthPx;   // 物理 px（DPI 込み）
    float    period;    // 破線の周期（m）。0 = 実線
    float    duty;      // 周期のうち描く割合
};
static_assert(sizeof(LineInstance) == 48, "LineInstance は 48B");

inline uint32_t PackColor(float r, float g, float b, float a)
{
    auto q = [](float v) { v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); return static_cast<uint32_t>(v * 255.0f + 0.5f); };
    return q(r) | (q(g) << 8) | (q(b) << 16) | (q(a) << 24);
}

struct OverlayParams
{
    DirectX::XMFLOAT4X4 viewProj{};   // ジッタ無し（DirectXMath の並び）
    float  proj33 = 1.0f, proj43 = 0.0f;   // 深度の線形化（ジッタ無しの proj）
    DirectX::XMFLOAT3 camPos{};
    DirectX::XMFLOAT3 camFwd{0.0f, 0.0f, 1.0f};
    bool   ortho = false;
    unsigned vpLeft = 0, vpTop = 0, vpW = 0, vpH = 0;
    unsigned internalW = 0, internalH = 0;
    bool   hasDepth = false;
    float  dpi = 1.0f;                  // theme::Scale()
    float  occludedAlpha = 0.35f;       // 隠れたアイコンの α（roadmap W2-B2。GG に数値が無い = 判断 O3）
    float  farStartM = 30.0f, farEndM = 31.0f, farScale = 0.8f;   // final の viewportRules.icons.far
    float  colHalo[4]{};                // 暗い縁（iconHalo）
    float  colRing[4]{};                // 選択の輪（白）
    float  colHover[4]{};               // ホバーの縁（t1 55%）
};

// 見た目とピッキングが共有する定数（論理 px）。ScenePick.h の kIconHaloRadiusLogical と同じ値であること（テストで照合）。
inline constexpr float kHaloRadiusLogical = 13.0f;
inline constexpr float kStrokeLogical = 1.35f;      // 線（アイコンの線・補助線）
inline constexpr float kStrokeThickLogical = 2.0f;  // 補助線の強調（選択中の範囲など）
inline constexpr float kHaloGrowLogical = 1.6f;     // 暗い縁の膨らみ
inline constexpr float kGlyphBoxLogical = 20.0f;    // 16 単位の枠の一辺

class EditorIconsDraw
{
public:
    static constexpr unsigned kRing = 4;
    static constexpr unsigned kMaxIcons = 2048;
    static constexpr unsigned kMaxLines = 16384;

    // shaderDir は IconSdf_VS/PS.cso と EditorLines_VS/PS.cso のあるフォルダ。
    bool Init(ID3D12Device* dev, DXGI_FORMAT rtvFormat, const std::wstring& shaderDir);
    bool Ready() const { return m_psoIcon != nullptr && m_psoLine != nullptr; }

    // アトラス（R8_UNORM、w x h）を作って cmd へコピーを積む。作った資源は Atlas()。SRV は呼び出し側が作る。
    // 状態は PIXEL_SHADER_RESOURCE | NON_PIXEL_SHADER_RESOURCE で返る。upload は ReleaseUpload() まで保持（GPU が読み終えるまで待つ）。
    bool CreateAtlas(ID3D12Device* dev, ID3D12GraphicsCommandList* cmd, const uint8_t* r8, unsigned w, unsigned h);
    ID3D12Resource* Atlas() const { return m_atlas.Get(); }
    void ReleaseUpload() { m_atlasUpload.Reset(); }
    unsigned AtlasW() const { return m_atlasW; }
    unsigned AtlasH() const { return m_atlasH; }

    // rtv へ描く。atlasSrv / depthSrv はシェーダ可視ヒープの GPU ハンドル（depth は R32_FLOAT。hasDepth のときだけ使うが、
    // 無いときも何か有効なハンドル（atlasSrv でよい）を渡す）。呼ぶ前にそのヒープを cmd へ設定し、深度は PIXEL / NON_PIXEL_SHADER_RESOURCE を含む状態にすること。
    // viewport / scissor / RTV は中で設定する（呼び出し側が戻す）。上限を超えた分は捨てる。
    void Record(ID3D12GraphicsCommandList* cmd, unsigned ringIndex, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                D3D12_GPU_DESCRIPTOR_HANDLE atlasSrv, D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, const OverlayParams& p,
                const IconInstance* icons, unsigned iconCount, const LineInstance* lines, unsigned lineCount);

    unsigned long long VramBytes() const
    {
        return (m_ring ? static_cast<unsigned long long>(kSlotBytes) * kRing : 0ull) + (m_atlas ? static_cast<unsigned long long>(m_atlasW) * m_atlasH : 0ull);
    }

    static constexpr unsigned kCbBytes = 512;
    static constexpr unsigned kLineOffset = kCbBytes;
    static constexpr unsigned kIconOffset = kLineOffset + kMaxLines * 48u;
    static constexpr unsigned kSlotBytes = kIconOffset + kMaxIcons * 32u;

private:
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoIcon, m_psoLine;
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_ring;
    unsigned char*                              m_ringMapped = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource>      m_atlas, m_atlasUpload;
    unsigned m_atlasW = 0, m_atlasH = 0;
};

} // namespace dx12e::editoricons
