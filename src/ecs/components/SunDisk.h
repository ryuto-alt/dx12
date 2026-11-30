#pragma once
// ===========================================================================
// SunDisk（W2-C9 / MH-2）: 太陽（DirectionalLight）の見かけの大きさ（角直径）を持つコンポーネント。
//   ★ecs/Components.h（135 TU が読む重ヘッダ）には足さない。付いていない太陽は従来どおり（点光源のデルタ光）＝旧シーンの絵は 1 ビットも変わらない。
//   保存 / 読み込み / 複製 / Undo は scene/ComponentSerializerList.inc の登録（SunDiskSerializer.cpp。JSON のキーは "sunDisk"）で載る。
//
//   読む側（V2 のシェーディング = shadingRevision 2 かつ ShadingSettings::sunDisk だけ）:
//     * 鏡面: 反射ベクトルが円盤の外なら縁の方向、alpha' = saturate(alpha + sin θs / 3)（BrdfV2.hlsli の UnoV2SunDiskDir）
//     * linkPenumbra: PCSS の lightTanAngle とパストレーサーの太陽の角半径を同じ θs から作る（既存シーンの誇張した 0.05 は変えない。付けた太陽だけ）
//   実際の太陽の角直径は約 0.5357 度（平均距離）。
// ===========================================================================
#include <algorithm>
#include <cmath>

#include "core/Types.h"

namespace dx12e
{

struct SunDisk
{
    f32  angularDiameterDeg = 0.5357f;   // 角直径[度]。0.01 .. 20
    bool linkPenumbra       = true;      // PCSS の lightTanAngle と PT の太陽の大きさを同じ θs にする

    static constexpr f32 kMinDeg = 0.01f;
    static constexpr f32 kMaxDeg = 20.0f;

    // 角半径 θs[rad]（範囲へ丸める。NaN は既定）
    f32 HalfAngleRad() const
    {
        const f32 d = (angularDiameterDeg == angularDiameterDeg) ? std::clamp(angularDiameterDeg, kMinDeg, kMaxDeg) : 0.5357f;
        return d * 0.5f * 0.017453292519943295f;
    }
};

} // namespace dx12e
