// FxFogBall.hlsl - 立体のレイヤーの見本: 球の中を進む煙。球を覆う四角を 1 枚、球の一番手前の深さに描く（grid [1, 1]、blend alpha、resolution half）。
//   p0 = (半径 m, 濃さ 1/m, 模様の細かさ 周/m, 上へ流れる速さ m/s)
//   colorA = 煙の色（照らされる）, colorB = 芯の光（明るさは intensity）
#include "FxCommon.hlsli"

static const uint kSteps = 24u;

FxV2P VSMain(FxVIn i)
{
    const float  R = gP[0].x * gLook.w;
    const float3 d = FxToWorld(float3(0, 0, 0)) - gCamPos.xyz;
    const float  z = dot(d, gCamFwd.xyz), zn = z - R, zf = z + R;
    if (zf <= 0.05f) return FxCull();
    const bool   ortho = gCamPos.w > 0.5f;
    const float2 c = float2(dot(d, gCamRight.xyz), dot(d, gCamUp.xyz));
    const float2 lo = c - R, hi = c + R;
    const float  zq = max(zn, 0.05f);              // 四角を置く深さ
    float2 mn = lo, mx = hi;
    if (!ortho)
    {
        // 球の手前と奥のうち、外側に広がる方で囲む
        mn = float2(lo.x < 0.0f ? lo.x : lo.x * zq / zf, lo.y < 0.0f ? lo.y : lo.y * zq / zf);
        mx = float2(hi.x > 0.0f ? hi.x : hi.x * zq / zf, hi.y > 0.0f ? hi.y : hi.y * zq / zf);
        if (zn <= 0.05f) { mn = -4.0f * zq; mx = 4.0f * zq; }   // カメラが球の中か、すぐ前。画面全体
    }
    const float2 uv = FxGridUv(i.vid), s = lerp(mn, mx, uv);
    FxV2P o = (FxV2P)0;
    o.wpos  = gCamPos.xyz + gCamFwd.xyz * zq + gCamRight.xyz * s.x + gCamUp.xyz * s.y;
    o.pos   = mul(float4(o.wpos, 1.0f), gViewProj);
    o.pos.z = max(o.pos.z, 1e-6f * o.pos.w);
    o.uv = uv; o.viewZ = zq; o.iid = i.iid;
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const bool   ortho = gCamPos.w > 0.5f;
    const float3 ro = ortho ? i.wpos : gCamPos.xyz, rd = ortho ? gCamFwd.xyz : normalize(i.wpos - gCamPos.xyz);
    const float  R = gP[0].x * gLook.w;
    const float3 oc = ro - FxToWorld(float3(0, 0, 0));
    const float  b = dot(oc, rd), h = b * b - dot(oc, oc) + R * R;
    if (h <= 0.0f) discard;
    const float t0 = max(-b - sqrt(h), 0.0f);
    const float t1 = min(-b + sqrt(h), (FxSceneZ(i.pos.xy) - (ortho ? i.viewZ : 0.0f)) / max(dot(rd, gCamFwd.xyz), 1e-3f));   // 奥の物で止める
    if (t1 <= t0) discard;
    const float dt = (t1 - t0) / float(kSteps);
    float T = 1.0f, glow = 0.0f;
    [loop] for (uint k = 0u; k < kSteps && T > 0.01f; ++k)
    {
        const float3 p = FxToLocal(ro + rd * (t0 + (float(k) + 0.5f) * dt));
        const float3 q = p - float3(0.0f, gP[0].w * gTime.x, 0.0f);
        const float  r = length(p) / gP[0].x;
        const float  n = FxNoise3(q * gP[0].z, 0.0f).r - 0.35f * FxNoise3(q * gP[0].z * 2.3f, 0.0f).g;
        const float  den = saturate((n - 0.15f + 0.9f * (1.0f - r)) * 1.6f) * smoothstep(1.0f, 0.75f, r);
        const float  a = 1.0f - exp(-den * gP[0].y * dt);
        glow += T * a * FxBell(r * 2.2f);
        T *= 1.0f - a;
    }
    const float A = 1.0f - T;
    return FxMix(gColB.rgb * glow, gColA.rgb * (FxAmbient(float3(0.0f, 1.0f, 0.0f)) + gSunCol.rgb * 0.25f + FxOwnLight(i.wpos) / (4.0f * FX_PI)), A);
}
