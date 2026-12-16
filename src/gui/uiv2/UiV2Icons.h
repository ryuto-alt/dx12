#pragma once
// ===== UI v2: アイコンのアトラス（A+ の 73 個 × 16 / 20 / 24 / 32 px）=====
// ビットマップは UiV2IconAtlas.gen.h（tools/theme/gen_ui_v2_icons.py が aplus.js から作る）。
// GPU には 1 枚の RGBA8（白 + アルファ）として置き、ImGui の AddImage に頂点色を掛けて着色する。
// アイコンは画素にぴったり合わせて描く（座標は整数へ丸め、UV は画素の境界）。
// 名前→番号は Find()。サイズは 16 / 20 / 24 / 32 のどれか（それ以外は一番近いサイズ）。

#include <Windows.h>
#include <directx/d3d12.h>
#include <wrl/client.h>

#include <imgui.h>

#include "core/Types.h"

namespace dx12e
{
class DescriptorHeap;
}

namespace dx12e::ui::v2::icons
{

inline constexpr int kSizes[4] = {16, 20, 24, 32};

// 名前 → 番号（無ければ -1）。
int Find(const char* name);

// 大アイコン（色つき PNG。ランチャー・アセット・設定・What's New 用で R2/R3 から使う）の口。
// ID（例 "comp.light_point"）と大きさ（32/48/64/128）から assets/editor/icons_v2/ 内の相対パス
// （例 "large/comp_light_point_48.png"）を返す。読み込み側はここへ assets/editor/icons_v2/ を前置する。
// 返す文字列は呼び出しごとに上書きされる（スレッド局所）。
const char* LargeIconPath(const char* id, int size);
int Count();
const char* Name(int index);
// 一番近いサイズ（kSizes のどれか）。
int NearestSize(float px);

// CPU 側のアトラスの配置（GPU に依らない。テスト用）。アイコン i・サイズ s の矩形は x = i * s, y = 行の先頭。
struct AtlasRect { int x, y, w, h; };
AtlasRect RectFor(int index, int size);
int AtlasWidth();
int AtlasHeight();
// A8 のビットマップ（size × size。無効な番号・サイズは nullptr）。
const uint8_t* Bitmap(int index, int size);

class Atlas
{
public:
    static Atlas& Get();
    bool Ready() const { return m_srv.ptr != 0; }
    // 最初のフレームに cmd へ転送を積む（SRV は heap から 1 つ確保）。失敗しても描画は続く（Draw は何もしない）。
    bool Create(ID3D12Device* dev, ID3D12GraphicsCommandList* cmd, DescriptorHeap& heap);
    // 転送が終わったフレームの後でアップロード用バッファを捨てる（毎フレーム呼んでよい）。
    void Tick(u64 frame, u32 framesInFlight);
    void Shutdown();

    // pos = 左上（物理 px。整数へ丸める）。size は kSizes の値。
    void Draw(ImDrawList* dl, int index, int size, ImVec2 pos, ImU32 col) const;
    bool Valid(int index) const;

private:
    Microsoft::WRL::ComPtr<ID3D12Resource> m_tex, m_upload;
    D3D12_GPU_DESCRIPTOR_HANDLE m_srv{};
    DescriptorHeap* m_heap = nullptr;
    u32 m_srvIndex = 0xFFFFFFFFu;
    u64 m_createdFrame = 0;
    bool m_frameSet = false;
};

} // namespace dx12e::ui::v2::icons
