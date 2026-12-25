// FxPillar.hlsl - 地面から立ち昇る光の柱。縦の軸のまわりだけカメラを向く板 1 枚に、芯・筋・光の膜を描く。混ぜは add。
//   参考: GLSL Studies (c) Gokay Aydogan, MIT  https://github.com/gokayfem/glsl-studies  vfx_animated/lib/10（column）, vfx_stylized/lib/03
//   格子: 2 x 24。p0 = 高さ m, 芯の半径 m, 光の半径 m, 昇る速さ m/秒
//   p1 = 立ち上がる秒, 細くなり始める秒, 消える秒, 根元の広がり m   p2 = 筋の強さ, 上の端の薄まり（0..1 = 高さの割合）, 0, 0
//   colorA = 柱の色, colorB = 外の光, colorC = 芯
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float x = uv.x * 2.0f - 1.0f, y = uv.y * gP[0].x * saturate(FxEaseOut(gTime.x / max(gP[1].x, 1e-3f)) + 0.02f);
    const float hw = gP[0].z + gP[1].w;
    const float3 c = FxToWorld(float3(0, y, 0)), up = FxDirToWorld(float3(0, 1, 0));
    const float3 side = FxRibbonSide(FxToWorld(float3(0, gP[0].x * 0.4f, 0)), up);
    FxV2P o = (FxV2P)0;
    o.wpos = c + side * (x * hw * gLook.w);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.uv = float2(x, uv.y); o.iid = i.iid;
    o.a = float4(x * hw, y, 0, 0);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float x = i.a.x, y = i.a.y, t = gTime.x, v = i.uv.y, px = max(fwidth(x), 1e-5f);
    const float o = saturate((t - gP[1].y) / max(gP[1].z, 1e-3f));
    const float thin = pow(1.0f - o, 1.4f) * (1.0f + 0.9f * exp(-t * 7.0f));
    const float foot = gP[1].w * exp(-y * 3.2f);
    const float up = y - t * gP[0].w;
    const float warp = FxFbm2(float2(x * 2.2f, up * 0.55f), 3) - 0.47f;
    const float cw = (gP[0].y * (1.0f - 0.45f * v) + foot * 0.30f) * max(thin, 0.02f), h = x + warp * cw * 0.55f;
    const float core = exp(-pow(abs(h) / max(cw, px), 2.2f)) * min(1.0f, cw / px);
    const float R = (gP[0].z * 0.62f + foot) * (0.35f + 0.65f * thin), q = x / max(R, 1e-3f);
    // 筋: 縦に長いノイズ。円柱に巻いて見えるよう、端ほど横に詰める
    const float a = asin(clamp(q, -0.999f, 0.999f));
    const float n = FxFbm2(float2(a * 4.5f + warp * 1.4f, up * 0.62f), 4), n2 = FxFbm2(float2(a * 11.0f + warp * 2.0f + 5.0f, up * 1.1f), 3);
    const float shell = saturate(1.0f - q * q);
    const float streak = (smoothstep(0.42f, 0.74f, n) * 0.75f + smoothstep(0.56f, 0.80f, n2) * 0.8f) * sqrt(shell) * gP[2].x;
    const float win = saturate(1.0f - i.uv.x * i.uv.x), top = 1.0f - smoothstep(1.0f - gP[2].y, 1.0f, v + 0.12f * warp);
    float3 c = gColC.rgb * core * 3.6f + gColA.rgb * exp(-abs(x) / max(cw * 1.9f, 1e-3f)) * 0.95f;
    c += gColA.rgb * streak * thin + gColB.rgb * exp(-abs(x) / (gP[0].z * 0.30f + foot)) * 0.40f;
    return FxAdd(c * win * win * top * (1.0f - smoothstep(0.55f, 1.0f, o)) * FxSoft(i));
}
