#pragma once
// ===========================================================================
// LtcTables（W3-C4 / LS-06）: 面光源の LTC の表（assets/engine/ltc/ltc_ggx_v2.dds）を GPU へ置く。
//   64x64 R16G16B16A16_FLOAT の Texture2DArray 2 枚（[0] = 逆行列 (a,b,c,d)、[1] = (A,B,0,0)）。128KB 未満。
//   クラスタのテーブルの t35（ClusterTableOffsetOf(35)）へ SRV を書く。V2 のシーンに面光源が現れた最初のフレームに作る（遅延）。
//   表は tools/gen/ltc_fit.py の自作フィット（出典: Heitz et al. 2016 の手法の文章と式だけ。公開の表もコードも使っていない）。
// ===========================================================================
#include <directx/d3d12.h>

#include <memory>
#include <vector>

#include "core/Types.h"

namespace dx12e
{
class GraphicsDevice;
class Texture;

struct LtcDdsView
{
    u32 width = 0, height = 0, arraySize = 0, dxgiFormat = 0;
    const u8* data = nullptr;   // 先頭スライスの先頭（スライスごとに width*height*8 バイト、詰め込み）
    size_t bytes = 0;
};

// DX10 ヘッダの DDS を読む（純関数。R16G16B16A16_FLOAT(10) / Texture2D 配列 / mip 1 だけ受ける）。
bool ParseLtcDds(const std::vector<u8>& file, LtcDdsView& out);

class LtcTables
{
public:
    LtcTables();
    ~LtcTables();

    static constexpr const char* kAssetPath = "engine/ltc/ltc_ggx_v2.dds";

    bool IsReady() const { return m_tex != nullptr; }
    bool Failed() const { return m_failed; }
    // cmd は実行前のコマンドリスト（呼び出し側が WaitIdle 済みで実行する）。成功で IsReady。失敗は 1 度だけ警告して Failed。
    bool Build(GraphicsDevice& device, ID3D12GraphicsCommandList* cmd);
    void WriteSrv(GraphicsDevice& device, D3D12_CPU_DESCRIPTOR_HANDLE dst);

private:
    std::unique_ptr<Texture> m_tex;
    bool m_failed = false;
};

} // namespace dx12e
