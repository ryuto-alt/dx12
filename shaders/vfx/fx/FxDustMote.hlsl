// FxDustMote.hlsl - 光の筋の中だけで光る埃。筋の外の粒はほとんど見えず、筋を横切る間だけ、回りながらきらめく。
//   自作。格子 [粒/個数,1] x instances（1 マス = 1 粒）, blend add。原点が箱の真ん中
//   p0 = 箱の半分 xyz m, 粒の半径 m   p1 = 漂う速さ xyz m/秒, 揺れる幅 m
//   p2 = 光の来る向き xyz（ローカル。太陽がある場面では太陽の向きを使う）, 筋の外の明るさ 0..1   p3 = 筋の太さ m, 筋の割合 0..1, 夜の筋の明るさ, きらめきの強さ
//   colA.rgb = 夜の筋の色
#include "FxWeather.hlsli"
FxV2P VSMain(FxVIn i)
{
    const uint id = i.iid * gGrid.x + i.vid / 6u, k = i.vid % 6u; const float2 c = float2((k == 1u || k == 2u || k == 4u) ? 1.0f : -1.0f, (k == 2u || k == 4u || k == 5u) ? 1.0f : -1.0f);
    const float r = FxRand(id, 1u), t = gTime.w; const float3 h = gP[0].xyz, p0 = float3(FxRand(id, 2u), FxRand(id, 3u), FxRand(id, 4u)) * 2.0f * h, b = p0 + frac(gP[1].xyz * lerp(0.4f, 1.6f, r) * t / (2.0f * h)) * 2.0f * h;
    float3 p = b - floor(b / (2.0f * h)) * 2.0f * h - h; const float3 m = abs(p) / h;
    const float a0 = t * lerp(0.25f, 0.6f, r) + r * 60.0f; p += gP[1].w * float3(sin(a0 + p.y * 2.0f) + 0.4f * sin(2.3f * a0), 0.6f * sin(0.8f * a0 + p.x * 1.7f), cos(0.9f * a0 + p.y * 1.6f) + 0.4f * cos(2.1f * a0));   // 空気のゆるい渦
    const float3 w = FxToWorld(p); const float z = dot(w - gCamPos.xyz, gCamFwd.xyz); if (z < 0.08f) return FxCull();
    // 光の筋: 光の向きに垂直な面へ落とした模様（木の葉や窓の隙間）
    const float3 L = gSunDir.w > 0.5f ? normalize(gSunDir.xyz) : normalize(FxDirToWorld(gP[2].xyz + 1e-4f));
    const float beam = WxBeam(w, L, gP[3].x, gP[3].y);
    const float lit = lerp(gP[2].w, 1.0f, beam), big = FxRand(id, 6u), spin = t * lerp(1.0f, 4.5f, FxRand(id, 7u)) + r * 40.0f, gl = 0.35f + 0.65f * pow(abs(sin(spin)), 6.0f) * gP[3].w;
    const float3 v = MgToCam(w); const float fwd = 0.35f + 1.9f * pow(saturate(0.5f - 0.5f * dot(v, L)), 3.0f);   // 逆光で強く光る
    const float rad = gP[0].w * gLook.w * lerp(0.5f, 1.6f, big * big * big), coc = 0.004f * abs(1.0f - z / 2.2f) * smoothstep(1.2f, 0.3f, z); const float2 th = FxThin(rad, z); const float R = th.x + coc;
    FxV2P o; o.wpos = w + (gCamRight.xyz * c.x + gCamUp.xyz * c.y) * R * 2.2f; o.pos = mul(float4(o.wpos, 1.0f), gViewProj); o.uv = c * 2.2f; o.viewZ = z; o.iid = id; o.nrm = 0.0f;
    const float3 day = gSunCol.rgb * 0.55f * fwd, night = gColA.rgb * (gP[3].z * fwd); const float e = lit * gl * pow(th.y, 0.75f) * smoothstep(1.0f, 0.8f, max(m.x, max(m.y, m.z))) * (th.x * th.x) / (R * R);
    o.a = float4((gSunDir.w > 0.5f && dot(gSunCol.rgb, 0.333f) > 0.25f ? day : night) * e + (FxOwnLight(w) * 0.05f + 0.05f * FxAmbient(float3(0, 1, 0))) * gl * th.y, coc / R); o.b = 0.0f; return o;
}
float4 PSMain(FxV2P i) : SV_Target { const float d = length(i.uv), c = lerp(exp(-d * d), 0.55f * smoothstep(1.2f, 0.9f, d), saturate(i.a.w * 1.5f - 0.3f)); return FxAdd(i.a.rgb * (c * FxSoft(i))); }
