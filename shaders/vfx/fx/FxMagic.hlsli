// FxMagic.hlsli - 魔法と斬撃のレイヤーが共に使う部品（自作）。FxCommon.hlsli の上に載せる。
#ifndef UNO_FX_MAGIC_HLSLI
#define UNO_FX_MAGIC_HLSLI
#include "FxCommon.hlsli"

FxV2P MgEmit(float3 w, float2 uv, uint iid)
{
    FxV2P o = (FxV2P)0;
    o.wpos = w; o.pos = mul(float4(w, 1.0f), gViewProj); o.uv = uv;
    o.viewZ = dot(w - gCamPos.xyz, gCamFwd.xyz); o.iid = iid;
    return o;
}
float3 MgToCam(float3 w) { return gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - w); }

// ---- 斬撃の時刻。頭は一瞬で走って粘る ----
float MgHead(float x)            { return 1.0f - pow(1.0f - saturate(x), 2.6f); }
float MgPassed(float s, float T) { return T * (1.0f - pow(1.0f - min(s, 0.999f), 1.0f / 2.6f)); }   // 刃の頭が s を通った時刻

// 床との境目: 奥の面が上を向いていれば、視線の深度の差ではなく床からの高さで薄くする（低い角度でも床の高さで切れて見えない）
float MgSoftFloor(FxV2P i, float dist)
{
    const float sz = FxSceneZ(i.pos.xy);
    const float3 P = gCamPos.xyz + (i.wpos - gCamPos.xyz) * (min(sz, 1e4f) / max(i.viewZ, 0.01f));
    const float3 N = cross(ddx(P), ddy(P));
    const float up = smoothstep(0.80f, 0.95f, abs(N.y) * rsqrt(max(dot(N, N), 1e-20f)));
    if (gCamPos.w > 0.5f || sz > 1e4f || P.y > gCamPos.y || P.y > FxToWorld(0.0f).y - 0.35f) return 1.0f;   // カメラより高い面（梁・手すり）と、原点の近くより高い面（相手の肩・箱の上）は床ではない
    return lerp(1.0f, smoothstep(0.0f, dist, i.wpos.y - P.y), up);
}

// ---- 面へ貼る跡: ローカルの箱 lo..hi を画面の四角 1 枚で覆い、深度から面の位置を戻す（FxGroundMark と同じ考え方）----
FxV2P MgDecalVS(FxVIn i, float3 lo, float3 hi)
{
    float2 mn = 1e9f, mx = -1e9f; float zMin = 1e9f, zMax = -1e9f;
    for (uint k = 0u; k < 8u; ++k)
    {
        const float3 d = FxToWorld(float3((k & 1u) ? hi.x : lo.x, (k & 2u) ? hi.y : lo.y, (k & 4u) ? hi.z : lo.z)) - gCamPos.xyz;
        const float  z = dot(d, gCamFwd.xyz);
        const float2 s = float2(dot(d, gCamRight.xyz), dot(d, gCamUp.xyz)) / (gCamPos.w > 0.5f ? 1.0f : max(z, 0.05f));
        mn = min(mn, s); mx = max(mx, s); zMin = min(zMin, z); zMax = max(zMax, z);
    }
    if (zMax <= 0.05f || gDepthP.z < 0.5f) return FxCull();
    if (zMin <= 0.05f) { zMin = 0.05f; mn = -4.0f; mx = 4.0f; }
    const float2 uv = FxGridUv(i.vid), s = lerp(mn, mx, uv) * (gCamPos.w > 0.5f ? 1.0f : zMin);
    FxV2P o = MgEmit(gCamPos.xyz + gCamFwd.xyz * zMin + gCamRight.xyz * s.x + gCamUp.xyz * s.y, uv, i.iid);
    o.pos.z = max(o.pos.z, 1e-6f * o.pos.w);
    o.viewZ = zMin;
    return o;
}
float3 MgDecalPos(FxV2P i, out bool hit)   // 面のワールド位置
{
    const float z = FxSceneZ(i.pos.xy);
    hit = z < 1e8f;
    const float3 rd = i.wpos - gCamPos.xyz;
    return gCamPos.w > 0.5f ? i.wpos + gCamFwd.xyz * (z - i.viewZ) : gCamPos.xyz + rd * (z / max(dot(rd, gCamFwd.xyz), 1e-4f));
}
// 面の向き: 深度から戻した面の法線と、貼りたい向き（ローカル）がそろっているほど 1。床の模様が柱・台座・人の側面へ縦に伸びないように、面へ貼る層すべてに掛ける
float3 MgSurfAt(float3 rayPos, float2 px, float viewZ0, out float z)   // 画素 px の、視線 rayPos の先にある面
{
    z = min(FxSceneZ(px), 1e4f);
    const float3 rd = rayPos - gCamPos.xyz;
    return gCamPos.w > 0.5f ? rayPos + gCamFwd.xyz * (z - viewZ0) : gCamPos.xyz + rd * (z / max(dot(rd, gCamFwd.xyz), 1e-4f));
}
float MgFacing(FxV2P i, float3 localUp)
{
    const float3 dx = ddx(i.wpos), dy = ddy(i.wpos); float z0, zl, zr, zu, zd;
    const float3 P = MgSurfAt(i.wpos, i.pos.xy, i.viewZ, z0);
    const float3 l = MgSurfAt(i.wpos - dx, i.pos.xy - float2(1, 0), i.viewZ, zl), r = MgSurfAt(i.wpos + dx, i.pos.xy + float2(1, 0), i.viewZ, zr);
    const float3 u = MgSurfAt(i.wpos - dy, i.pos.xy - float2(0, 1), i.viewZ, zu), d = MgSurfAt(i.wpos + dy, i.pos.xy + float2(0, 1), i.viewZ, zd);
    const float3 a = abs(zr - z0) < abs(z0 - zl) ? r - P : P - l, b = abs(zd - z0) < abs(z0 - zu) ? d - P : P - u, n = cross(a, b), up = FxDirToWorld(localUp);   // 物の縁をまたがない側の差を使う
    return smoothstep(0.55f, 0.80f, abs(dot(n, up)) * rsqrt(max(dot(n, n) * dot(up, up), 1e-24f)));
}
// 平均 0.5 へそろえて対比を上げた fbm
float MgFbm(float2 p, int oct, float gain) { return saturate((FxFbm2(p, oct) - 0.5f * (1.0f - exp2(-(float)oct))) * gain + 0.5f); }

float MgFbmPx(float2 p, int oct, float gain) { return saturate((FxFbm2Px(p, oct) - 0.5f * (1.0f - exp2(-(float)oct))) * gain + 0.5f); }   // 画素より細かい段を消す版（PSMain だけ。遠くや端の点線を防ぐ）

// 画素の大きさ w（ノイズの目盛り）を自分で渡す版。fwidth は 2x2 画素ごとに値が変わるので、細い斜めの筋が点線になる。1 画素の実寸から w を出して渡す
float MgFbmW(float2 p, int oct, float gain, float w)
{
    float v = 0.0f, a = 0.5f;
    for (int k = 0; k < oct; ++k) { const float keep = 1.0f - smoothstep(0.40f, 0.90f, w); v += a * (keep > 0.0f ? lerp(0.5f, FxNoise2(p), keep) : 0.5f); p = float2(0.8f * p.x - 0.6f * p.y, 0.6f * p.x + 0.8f * p.y) * 2.03f + float2(17.1f, 31.7f); a *= 0.5f; w *= 2.03f; }
    return saturate((v - 0.5f * (1.0f - exp2(-(float)oct))) * gain + 0.5f);
}

// ---- 奥の絵を読む（blend: distort のレイヤーだけ。氷や水が、後ろを曲げて見せる）。offPx = ずらす画素数。手前の物の色は混ざらない ----
float3 MgBehind(FxV2P i, float2 offPx)
{
    if (gSrv.z == 0xFFFFFFFFu) return 0.0f;
    const float2 px = FxClearOffset(i, offPx, 0.0f);
    Texture2D<float4> t = ResourceDescriptorHeap[gSrv.z];
    uint w, h; t.GetDimensions(w, h);
    return t.SampleLevel(gFxClamp, clamp(i.pos.xy + px, 0.5f, gScreen.xy - 0.5f) / float2(w, h), 0).rgb;
}
float2 MgToScreen(float3 d) { return float2(dot(d, gCamRight.xyz), -dot(d, gCamUp.xyz)); }   // ワールドの向き → 画面の向き（+y 下）
// 網の目の光（水の底に映る光の筋）。0..1、細い線だけが明るい
float MgCaustic(float2 p, float t)
{
    const float a = FxNoise3(float3(p * 0.21f, t * 0.10f), 0.0f).g, b = FxNoise3(float3(p.yx * 0.17f + 0.37f, 0.5f - t * 0.13f), 0.0f).g;
    const float r = 1.0f - saturate(abs(a + b - 1.0f) * 5.5f);
    return r * r * r;
}
// 床を走る衝撃の輪。必ず閉じた 1 本の線になる（ノイズで弧を消すと、直線で切れた三日月に見える）。p = 中心からの位置, fr = 輪の半径, w = 線の細さ, px = 1 画素。x = 細い線, y = 内側に尾を引く放射の筋
float2 MgShockRing(float2 p, float fr, float w, float px, float seed)
{
    const float r = length(p), a = atan2(p.y, p.x + 1e-7f), wob = 0.5f * sin(a * 3.0f + seed) + 0.3f * sin(a * 7.0f - seed * 2.3f) + 0.2f * sin(a * 13.0f + seed * 4.1f);
    const float back = fr * (1.0f + 0.022f * wob) - r, ww = max(w * (0.75f + 0.35f * sin(a * 5.0f + seed * 1.7f)), px); const float2 d = p / max(r, 1e-3f);
    const float streak = pow(MgFbm(d * 17.0f + 9.0f, 3, 2.2f), 3.0f);
    return float2((back < 0.0f ? exp(back / (ww * 0.45f)) : exp(-back / ww)) * min(1.0f, w / px), streak * smoothstep(0.0f, 0.35f * fr, back) * exp(-max(back, 0.0f) / (0.45f * fr + 1e-3f)));
}
// 不ぞろいな拍: k 番目の時刻 秒（0 番 = 0）と強さ。間隔は P の 0.6〜1.4 倍に散る
float MgBeatT(int k, float P) { return (float(k) + (k == 0 ? 0.0f : 0.40f * (FxHash2(int2(k, 811)) - 0.5f))) * P; }
float MgBeatPow(int k)        { return k <= 0 ? 1.0f : lerp(0.35f, 0.95f, FxHash2(int2(k, 823))); }

// 熱い物の光（黒体）。K = 温度。明るさは 1800K を 1 とした本物の比率（ウィーンの式。2500K で約 48 倍、1200K で約 1/1000）。白は塗らず、トーンマップに作らせる
float3 MgHeat(float K)
{
    const float3 c = K > 1800.0f ? lerp(float3(1.0f, 0.22f, 0.012f), float3(1.0f, 0.38f, 0.07f), saturate((K - 1800.0f) / 700.0f)) : lerp(float3(1.0f, 0.07f, 0.0f), float3(1.0f, 0.22f, 0.012f), saturate((K - 1000.0f) / 800.0f));
    return c * exp(24950.0f * (1.0f / 1800.0f - 1.0f / clamp(K, 500.0f, 3200.0f)));
}
// 氷と水の暗い所を、濃い青へ寄せる。青い霧の中では、赤みの残った暗い青が茶色の石や錆に見える。明るい所（白い縁・泡・照り）は変えない
float3 MgCool(float3 c, float amt)
{
    const float L = dot(c, float3(0.30f, 0.50f, 0.20f)); return lerp(c, L * lerp(float3(0.08f, 0.72f, 3.00f), float3(0.16f, 1.00f, 2.25f), smoothstep(0.02f, 0.15f, L)), amt * (1.0f - smoothstep(0.20f, 0.80f, L)));
}
#endif
