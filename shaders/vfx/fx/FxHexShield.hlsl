// FxHexShield.hlsl - 六角の格子の球のシールド（出現・維持・被弾の波紋・消滅）。混ぜは alpha（premultiplied。明るい場所でも形が残る）。
//   参考: GLSL Studies (c) Gokay Aydogan, MIT  https://github.com/gokayfem/glsl-studies  vfx_palette/lib/02（球の測地線の格子 GP(2,0) を移植）, vfx_animated/lib/07
//   格子: 64 x 40。p0 = 半径 m, 格子の線の太さ（半径 1 に対して）, 出現の秒, 消え始める秒（0 = 消えない）
//   p1 = 被弾 1: 向き xyz（ローカル）, 時刻 秒（負 = なし）   p2 = 被弾 2: 同じ
//   p4 = 被弾 3: 同じ（全部 0 = なし）
//   p3 = 波の速さ（ラジアン/秒）, 内側の模様の強さ, 遮る濃さ 0..1, 消える秒
//   colorA = 縁と線, colorB = 面の暗い色, colorC = 節と被弾の色
#include "FxCommon.hlsli"

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float3 n = FxSphere(uv);
    const float a = saturate(gTime.x / max(gP[0].z, 1e-3f));
    const float r = gP[0].x * (0.90f + 0.10f * FxEaseOut(a) + 0.05f * sin(a * FX_PI));
    return FxEmit(n * r, n, uv, i.iid);
}

struct HexCell { float edge; float node; float hash; float3 center; };

// 正二十面体の鏡映で 1 つの三角形へ畳み、近い 2 つの中心から辺までの距離を出す（極に歪みが無い）
HexCell EvalHex(float3 p)
{
    const float3 n3 = float3(-0.5f, -0.80901699437f, 0.30901699437f);
    const float3 v2 = float3(0, 0, 1), v5 = float3(0.52573111212f, 0, 0.85065080835f), v3 = float3(0, 0.35682208977f, 0.93417235896f);
    const float3 s2 = float3(0.30901699437f, 0.5f, 0.80901699437f), s3 = float3(-0.30901699437f, 0.5f, 0.80901699437f);
    const float3 V0 = float3(0.2680015016f, 0.19471449603f, 0.94354834406f);
    float3 q = p, mx = float3(1, 0, 0), my = float3(0, 1, 0), mz = float3(0, 0, 1);   // mx = 元の x 成分を畳んだ座標で表した行
    [unroll] for (int k = 0; k < 6; ++k)
    {
        if (q.x < 0.0f) { q.x = -q.x; mx.x = -mx.x; my.x = -my.x; mz.x = -mz.x; }
        if (q.y < 0.0f) { q.y = -q.y; mx.y = -mx.y; my.y = -my.y; mz.y = -mz.y; }
        const float t = min(dot(q, n3), 0.0f);
        if (t < 0.0f)
        {
            q -= 2.0f * t * n3;
            mx -= 2.0f * dot(mx, n3) * n3; my -= 2.0f * dot(my, n3) * n3; mz -= 2.0f * dot(mz, n3) * n3;
        }
    }
    const float3 site[4] = { v2, v5, s2, s3 };
    float m1 = -2.0f, m2 = -2.0f; float3 c1 = v2, c2 = v2;
    [unroll] for (int j = 0; j < 4; ++j)
    {
        const float d = dot(q, site[j]);
        if (d > m1)      { m2 = m1; c2 = c1; m1 = d; c1 = site[j]; }
        else if (d > m2) { m2 = d; c2 = site[j]; }
    }
    HexCell o;
    o.edge   = max(0.0f, (m1 - m2) / max(length(c1 - c2), 1e-4f));
    o.node   = min(length(q - V0), length(q - v3));
    o.center = normalize(float3(dot(mx, c1), dot(my, c1), dot(mz, c1)));
    const int3 h = int3(round(o.center * 50.0f));
    o.hash   = FxHash2(int2(h.x * 131 + h.y, h.z));
    return o;
}

float Wire(float d, float w, float px) { const float b = max(w, px); return FxBell(d / b) * (w / b); }

// 被弾: x = 輪の波, y = 当たった所の熱, z = 稲妻の枝
float3 Hit(float4 h, float3 n, float noise, float px)
{
    const float t = gTime.x - h.w;
    if (h.w < 0.0f || t < 0.0f || t > 1.6f || !any(h)) return 0.0f;
    const float3 axis = normalize(h.xyz + float3(0, 1e-4f, 0));
    const float th = acos(clamp(dot(n, axis), -1.0f, 1.0f));
    const float front = t * gP[3].x, w = 0.07f + 0.10f * t;
    const float fade = exp(-2.4f * t);
    float wave = FxBell((th + (noise - 0.5f) * 0.12f - front) / w) + 0.45f * FxBell((th - front + 0.38f) / (w * 0.7f));
    // 当たった所から走る枝。角度の折り返しに継ぎ目を作らないよう、軸のまわりの単位円を使う
    const float3 ax = normalize(cross(axis, abs(axis.y) < 0.9f ? float3(0, 1, 0) : float3(1, 0, 0))), ay = cross(axis, ax);
    const float a = atan2(dot(n, ay), dot(n, ax) + 1e-6f) / FX_TAU + 0.5f;
    float br = 0.0f;
    const float x = a * 11.0f + (noise - 0.5f) * 1.5f, dl = abs(frac(x) - 0.5f) * FX_TAU / 11.0f * th;
    br = Wire(dl, 0.007f, px) * smoothstep(0.0f, 0.06f, th) * exp(-th * 2.6f) * smoothstep(th - 0.05f, th + 0.05f, front * 1.6f);
    return float3(wave * fade, exp(-th * th * 26.0f) * exp(-5.0f * t) * 2.6f + exp(-th * 5.0f) * exp(-3.4f * t) * 0.8f, br * exp(-3.6f * t) * 2.2f);
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float3 n = normalize(FxToLocal(i.wpos));
    const float3 v = gCamPos.w > 0.5f ? -gCamFwd.xyz : normalize(gCamPos.xyz - i.wpos);
    const float  mu = dot(normalize(i.nrm), v);
    const bool   rear = mu < 0.0f;
    const float  px = length(fwidth(n)) * 0.75f;
    // 格子を少し傾けて、極と正面に特別な並びが来ないようにする
    float3 g = n; g.xz = FxRot(g.xz, 0.285f); g.yz = FxRot(g.yz, -0.47f); g.xy = FxRot(g.xy, 0.21f);
    const HexCell h = EvalHex(g);
    float3 cc = h.center; cc.xy = FxRot(cc.xy, -0.21f); cc.yz = FxRot(cc.yz, 0.47f); cc.xz = FxRot(cc.xz, -0.285f);

    const float t = gTime.x;
    const float4 nz = FxNoise3(n * 0.42f + float3(0.021f, 0.034f, -0.017f) * t, 0.0f);
    const float cloud = nz.a;
    // 出現: 下から六角ごとに点く。消滅: 六角ごとにばらばらに消える
    const float up = 0.5f + 0.5f * cc.y;
    const float at = saturate(t / max(gP[0].z, 1e-3f)) * 1.45f - up * 0.95f - h.hash * 0.20f;
    float show = smoothstep(0.0f, 0.18f, at);
    float born = FxBell((at - 0.10f) / 0.13f) * step(t, gP[0].z * 1.6f);
    if (gP[0].w > 0.0f)
    {
        const float out_ = saturate((t - gP[0].w) / max(gP[3].w, 1e-3f)) * 1.35f - h.hash * 0.75f - (1.0f - up) * 0.25f;
        show *= 1.0f - smoothstep(0.0f, 0.28f, out_);
        born += FxBell((out_ - 0.05f) / 0.10f) * step(gP[0].w, t) * 0.8f;
    }
    const float3 h1 = Hit(gP[1], n, cloud, px), h2 = Hit(gP[2], n, cloud, px), h3 = Hit(gP[4], n, cloud, px), hit = h1 + h2 + h3;
    const float c1 = Hit(gP[1], cc, 0.5f, px).x + Hit(gP[2], cc, 0.5f, px).x + Hit(gP[4], cc, 0.5f, px).x;             // 六角ひとつが丸ごと光る分

    const float w = gP[0].y, d = h.edge;
    const float breathe = 0.85f + 0.15f * sin(t * 1.9f + h.hash * FX_TAU);
    const float line_ = Wire(d, w, px), halo = exp(-d * 30.0f), node = h.node;
    const float power = (0.62f + 0.55f * h.hash) * breathe + c1 * 1.5f + born * 1.6f;
    const float fr = pow(1.0f - abs(mu), 3.0f);
    float3 c; float a;
    if (rear)
    {
        c = gColA.rgb * (line_ * 0.30f + halo * 0.05f) * power + gColB.rgb * (0.03f + 0.5f * c1) + gColA.rgb * hit.x * (0.35f + 1.2f * line_ + 0.5f * halo) + gColC.rgb * (hit.y * 0.8f + hit.z * 1.6f);
        a = 0.0f;
    }
    else
    {
        const float silk = (FxBell((cloud - 0.50f) * 34.0f) + 0.5f * FxBell((nz.b - 0.62f) * 26.0f)) * gP[3].y;
        c  = gColB.rgb * (0.05f + 0.40f * cloud * cloud * cloud + 0.55f * exp(-d * 14.0f) + 0.9f * c1) * power;
        c += gColA.rgb * (line_ * 1.9f + halo * 0.28f + Wire(d - 0.026f, w * 0.45f, px) * 0.45f) * power + line_ * line_ * 0.55f * power;
        c += gColA.rgb * silk * (0.38f + 0.8f * hit.x) + gColA.rgb * cloud * cloud * 0.10f;
        c += gColA.rgb * (fr * 0.55f + fr * fr * 1.5f + pow(fr, 5.0f) * 1.8f);
        c += gColA.rgb * hit.x * (0.75f + 1.6f * halo + 2.2f * line_ + 1.2f * silk);
        // 節: 線をいったん暗くして、輪と点の飾りを置く
        const float hole = FxBell(node / 0.040f);
        c *= 1.0f - 0.85f * hole;
        c += gColC.rgb * (Wire(node - 0.030f, 0.0042f, px) * 0.75f + Wire(node, 0.012f, px) * 1.8f + exp(-node * 40.0f) * 0.30f) * (0.55f + 0.45f * power);
        c += gColC.rgb * (hit.y * 1.6f + hit.z * 4.5f) + float3(1, 1, 1) * hit.y * hit.y * 0.35f;
        const float3 L = gSunDir.w > 0.5f ? gSunDir.xyz : normalize(float3(-0.5f, 0.8f, -0.3f));
        c += gColA.rgb * pow(saturate(dot(reflect(-v, normalize(i.nrm)), L)), 60.0f) * 0.6f * (0.4f + cloud);
        a = gP[3].z * (0.35f + 0.65f * fr + 0.3f * halo);
    }
    const float k = show * FxSoft(i) * smoothstep(0.0f, 0.10f, abs(mu));                 // 輪郭の階段を溶かす
    return FxMix(c * k, gColB.rgb * 0.12f, a * k);
}
