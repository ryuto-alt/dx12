#pragma once
// UnoFX の画面の反応（.uvfx の screen[]）の、ある時刻の合計。VfxSystem が作り、ScreenPass と Application の dt が読む。
//   計算は VfxScreenMath.h、書式は docs/VFX_LAYERS.md。
#include "core/Types.h"

namespace dx12e::vfx
{

struct ScreenState
{
    float shake[2] = {0, 0};            // 絵をずらす量（画面の高さ = 1）
    float roll = 0.0f;                  // 絵を回す角度（ラジアン）
    float shakeRoom = 0.0f, rollRoom = 0.0f;   // 揺れと傾きの振れ幅（波を掛ける前。なめらかに変わる）。絵を拡大して、画面の外を読まないようにする量を決める
    float flash[3] = {0, 0, 0};         // 表示の色へ over で重ねる色（掛け算済み）
    float flashKeep = 1.0f;             // 元の絵を残す割合
    float dark = 0.0f;                  // 周りを暗くする割合（明るい所は残す）
    float blur = 0.0f, chroma = 0.0f;   // 放射ぼけ / 色ずれ 0..1
    float center[2] = {0.5f, 0.5f};     // 放射ぼけと色ずれの中心（画面の uv）
    float centerWeight = 0.0f;          // 中心を決めたものの強さ（一番強いものの中心を使う）
    float timeScale = 1.0f;             // Play 中のシミュレーションの dt に掛ける
    // 絵に出るもの（timeScale だけなら描かない）
    bool Visible() const
    {
        return shake[0] != 0.0f || shake[1] != 0.0f || roll != 0.0f || flashKeep < 1.0f || dark > 0.0f || blur > 0.0f || chroma > 0.0f;
    }
};

} // namespace dx12e::vfx
