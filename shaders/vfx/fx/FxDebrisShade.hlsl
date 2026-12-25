// FxDebrisShade.hlsl - FxDebris の破片が床に落とす影。床に近いほど濃く小さく、止まった石の下には接地の影が残る。床は原点の高さの平らな面とみなす。
//   自作。格子 [1,1], blend alpha, resolution full。instances・start・duration・params は組になる Debris と同じにする（p2.z も同じ 0 でない値）
//   p3 = x 濃さ 0..1, y 影の大きさ（石に対する倍率）
#include "FxDebrisPath.hlsli"

FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid;
    const Debris d = DebrisAt(id);
    const float h = max(d.y, 0.0f) / max(d.size, 1e-3f);
    if (d.shrink <= 0.01f || h > 14.0f) return FxCull();
    // 太陽があれば光の反対側へずらし、低い太陽ほど長く伸ばす
    float2 along = float2(1.0f, 0.0f), ofs = 0.0f; float stretch = 1.0f;
    if (gSunDir.w > 0.5f)
    {
        const float3 l = normalize(FxDirToLocal(gSunDir.xyz));
        const float2 k = -l.xz / max(l.y, 0.25f);
        along = normalize(k + 1e-4f); stretch = 1.0f + 0.8f * length(k); ofs = k * (d.y + 0.45f * d.size);
    }
    const float2 uv = FxGridUv(i.vid), q = uv * 2.0f - 1.0f;
    const float  r = 0.5f * d.size * gP[3].y * d.shrink * (1.0f + 0.12f * h);
    const float2 xz = d.c.xz + ofs + along * (q.x * r * stretch) + float2(-along.y, along.x) * (q.y * r);
    FxV2P o = FxEmit(float3(xz.x, 0.006f, xz.y), float3(0.0f, 1.0f, 0.0f), uv, id);
    o.a.x = d.shrink * exp(-0.35f * h) * saturate(2.0f * r / max(FxPxWorld(o.viewZ), 1e-5f));
    return o;
}
float4 PSMain(FxV2P i) : SV_Target
{
    const float r = length(i.uv * 2.0f - 1.0f);
    const float A = gP[3].x * i.a.x * (1.0f - smoothstep(0.35f, 1.0f, r));
    if (A < 0.003f) discard;
    return FxAlpha(FxLit(0.03f, float3(0.0f, 1.0f, 0.0f)), A * FxSoft(i));
}
