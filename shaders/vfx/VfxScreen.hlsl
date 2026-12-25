// VfxScreen.hlsl - UnoFX の画面の反応（.uvfx の screen[]）。トーンマップ後の絵の写しを読み、揺れ・放射ぼけ・色ずれ・暗転・閃光を 1 枚で掛ける。
//   値は src/renderer/vfx/VfxScreenMath.h が時刻から決める。ScreenCB は VfxScreenPass.cpp と一致させること。
#include "../post/FullscreenTri.hlsli"

cbuffer ScreenCB : register(b0)
{
    float4 gMove;     // xy = ずらす量（画面の高さ = 1）, z = 傾き（ラジアン）, w = 縦横比
    float4 gRadial;   // xy = 中心の uv, z = 放射ぼけ 0..1, w = 色ずれ 0..1
    float4 gFlash;    // rgb = 重ねる色（掛け算済み）, w = 元の絵を残す割合
    float4 gMisc;     // x = 暗転 0..1, y = 高さ（px）, z = 揺れの間の拡大（1 = なし）
    uint4  gSrc;      // x = 写しの SRV
};
SamplerState gClamp : register(s0);

// uv から off だけ離れた所を読むとき、画面の外へ出ないように縮める（端までの半分より短ければそのまま。その先はなめらかに頭打ち）
float2 KeepInside(float2 uv, float2 off)
{
    const float2 room = max(lerp(uv, 1.0 - uv, step(0.0, off)), 1e-5), k = max(abs(off) / room, 0.5);
    return off * ((1.0 - 0.25 / k) / k);   // k = 0.5 で 1
}
// 同じ 2x2 画素の平均
float3 QuadMean(float3 c)
{
    return 0.25 * (c + QuadReadAcrossX(c) + QuadReadAcrossY(c) + QuadReadAcrossDiagonal(c));
}

float4 ScreenPS(FSQuadVSOut i) : SV_Target
{
    Texture2D<float4> src = ResourceDescriptorHeap[gSrc.x];
    float2 uv = i.uv;
    if (gMisc.z != 1.0)
    {
        float2 p = (uv - 0.5) * float2(gMove.w, 1.0) * gMisc.z;
        const float c = cos(gMove.z), s = sin(gMove.z);
        p = float2(c * p.x - s * p.y, s * p.x + c * p.y) + gMove.xy;
        uv = p / float2(gMove.w, 1.0) + 0.5;
    }
    float3 col;
    if (gRadial.z + gRadial.w > 0.0)
    {
        // 中心から外への線分の上をならす。色ずれは、線分の内側を青、外側を赤に重く取る（3 枚の絵が並んで見えない）
        const float2 d = uv - gRadial.xy;
        const float  blur = 0.11 * gRadial.z, ca = 0.020 * gRadial.w;
        const float  px = length(d * float2(gMove.w, 1.0)) * (blur + ca) * gMisc.y;   // 線分の長さ（px）
        const uint   n = clamp((uint)ceil(px * 0.4), 3u, 8u);
        // 長い線分は標本の間が空く。2x2 画素で間を 4 等分して受け持ち、あとで 4 つを平均する（点々が残らず、4 倍の標本で取ったのと同じになる）
        const float  fill = smoothstep(16.0, 40.0, px);
        const uint2  cell = uint2(i.pos.xy) & 1u;
        const float  jit = 0.5 + fill * ((float(cell.x * 2u + cell.y * 3u - cell.x * cell.y * 4u) + 0.5) * 0.25 - 0.5);
        const float  spec = gRadial.w > 0.0 ? 1.0 : 0.0;
        const float2 o0 = KeepInside(uv, d * (ca * 0.5)), o1 = KeepInside(uv, -d * (blur + ca * 0.5));   // 線分の外の端と内の端
        float3 sum = 0.0, wsum = 0.0;
        [loop] for (uint k = 0u; k < n; ++k)
        {
            const float x = (k + jit) / n;
            const float3 w = lerp(float3(1.0, 1.0, 1.0), saturate(1.0 - abs(x - float3(0.0, 0.5, 1.0)) * 1.8) + 0.02, spec);
            const float3 t = src.SampleLevel(gClamp, uv + lerp(o0, o1, x), 0).rgb;
            sum += t * t * w; wsum += w;   // 二乗 = おおよそ線形の光でならす（明るい所が筋になって伸びる）
        }
        sum /= wsum;
        col = sqrt(lerp(sum, QuadMean(sum), fill));
    }
    else col = src.SampleLevel(gClamp, uv, 0).rgb;
    // 暗転: 光っている所は残す（溜めの間、光だけが浮く）
    col *= 1.0 - gMisc.x * (1.0 - smoothstep(0.55, 0.95, max(col.r, max(col.g, col.b))));
    return float4(col * gFlash.w + gFlash.rgb, 1.0);
}
