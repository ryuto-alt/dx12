// FxBeam.hlsl - 光線。0 番の帯が芯と鞘、1 番からは巻き付く細い稲光。ローカルの +Z へ伸びる。混ぜは add。
//   参考（MIT）: GLSL Studies (c) Gokay Aydogan  https://github.com/gokayfem/glsl-studies  vfx_palette/lib/06（flux）
//               Nightglass Afterstrike (c) Kevin Ngo  https://github.com/kevintngo/nightglass-afterstrike  source/fx/rail.mjs, glsl/conduit.vert.glsl
//   格子: 128 x 2 x (1 + 稲光の本数)。p0 = 長さ m, 芯の半径 m, 鞘の半径 m, 稲光の巻く半径 m
//   p1 = 先端が届くまでの秒, 細くなり始める秒, 消える秒, 脈の強さ
//   p2 = 流れの速さ m/秒, 稲光の太さ m, 稲光の速さ, 立ち上がりの太り
//   鞘は太さの波が進み、4 本の流れが芯に巻き付く。伸びている間の先端は丸く光る
//   colorA = 鞘, colorB = 外の光, colorC = 芯
#include "FxCommon.hlsli"

float N1(float x, float k) { const float i = floor(x), f = x - i; return lerp(FxHash2(int2(int(i), int(k))), FxHash2(int2(int(i) + 1, int(k))), f) - 0.5f; }
float Width()   // 撃った瞬間に太り、締まり、最後に糸になる
{
    const float t = gTime.x, on = smoothstep(0.0f, 0.03f, t);
    const float punch = 1.0f + gP[2].w * exp(-t * 9.0f);
    const float c = saturate((t - gP[1].y) / max(gP[1].z, 1e-3f));
    return on * punch * (1.0f + gP[1].w * sin(t * 47.0f) * 0.5f + gP[1].w * sin(t * 31.0f) * 0.5f) * pow(1.0f - c, 1.6f);
}
float3 ArcPoint(float z, uint id)
{
    const float r0 = FxRand(id, 1u), r1 = FxRand(id, 2u), t = gTime.x * gP[2].z;
    const float dir = (id & 1u) ? 1.0f : -1.0f;
    const float a = dir * (z * (1.1f + 1.3f * r0) - t * (5.0f + 3.0f * r1)) + r1 * FX_TAU;
    const float jt = floor(gTime.x * 22.0f) * 7.0f;                                         // 角ばった揺れは 22 回/秒で切り替わる
    const float2 j = float2(N1(z * 5.0f + jt, float(id) * 3.0f), N1(z * 5.0f + jt, float(id) * 3.0f + 1.0f)) * 0.9f
                   + float2(N1(z * 15.0f + jt, float(id) * 3.0f + 40.0f), N1(z * 15.0f + jt, float(id) * 3.0f + 41.0f)) * 0.4f;
    const float env = smoothstep(0.0f, 0.7f, z) * smoothstep(0.0f, 0.5f, gP[0].x - z);
    const float rad = gP[0].w * (0.45f + 0.75f * r0) * (0.65f + 0.35f * sin(z * 2.1f + r1 * 9.0f - t * 3.0f)) * env;
    return float3((cos(a) + j.x) * rad, (sin(a) + j.y) * rad, z);
}

FxV2P VSMain(FxVIn i)
{
    const float2 uv = FxGridUv(i.vid);
    const float reach = gP[0].x * saturate(gTime.x / max(gP[1].x, 1e-3f));
    const float z = uv.x * reach, wd = Width();
    FxV2P o = (FxV2P)0;
    float3 c, tg; float half_, dim = 1.0f, x = uv.y * 2.0f - 1.0f;
    if (i.iid == 0u)
    {
        c = FxToWorld(float3(0, 0, z)); tg = FxDirToWorld(float3(0, 0, 1));
        half_ = gP[0].z * gLook.w * lerp(0.35f, 1.0f, saturate(wd));
    }
    else
    {
        const float e = uv.x > 0.5f ? -0.02f : 0.02f;
        c = FxToWorld(ArcPoint(z, i.iid)); tg = (FxToWorld(ArcPoint(z + e, i.iid)) - c) * sign(e);
        const float w = gP[2].y * gLook.w * (0.5f + FxRand(i.iid, 3u)), px = FxPxWorld(dot(c - gCamPos.xyz, gCamFwd.xyz));
        half_ = max(w, px) * 4.0f; dim = min(1.0f, w / px);
    }
    o.wpos = c + FxRibbonSide(c, tg) * (x * half_);
    o.pos = mul(float4(o.wpos, 1.0f), gViewProj);
    o.viewZ = dot(o.wpos - gCamPos.xyz, gCamFwd.xyz);
    o.uv = float2(uv.x, x); o.iid = i.iid;
    o.a = float4(z, x * half_ / gLook.w, wd, dim);
    const float3 vd = gCamPos.w > 0.5f ? gCamFwd.xyz : normalize(c - gCamPos.xyz);          // 筒先を覗く向きでは重なるので弱める
    o.b = float4(reach, FxRand(i.iid, 5u), lerp(0.25f, 1.0f, saturate(length(cross(vd, normalize(tg))) * 2.2f)), 0);
    return o;
}

float4 PSMain(FxV2P i) : SV_Target
{
    const float z = i.a.x, wd = i.a.z, t = gTime.x, win = saturate(1.0f - i.uv.y * i.uv.y);
    const float flying = step(i.b.x, gP[0].x * 0.999f), left = max(i.b.x - z, 0.0f);          // 伸びている間だけ先端がある
    const float tip = lerp(1.0f, smoothstep(0.02f, 0.40f, left), flying);
    float3 c;
    if (i.iid == 0u)
    {
        const float y = i.a.y, px = max(fwidth(y), 1e-5f), adv = z - t * gP[2].x;
        const float flow = FxFbm2(float2(adv * 1.2f, y * 6.0f), 3) - 0.47f;
        const float fine = FxFbm2(float2(adv * 3.0f + 7.0f, y * 24.0f + flow * 3.0f), 3);
        const float beat = pow(0.5f + 0.5f * sin(adv * 2.6f), 4.0f), pulse = 0.70f + 0.75f * beat;
        const float swell = 0.62f + 0.75f * beat + 1.3f * (FxNoise2(float2(adv * 0.9f, 3.0f)) - 0.5f);   // 太さの波が先へ進む
        const float nose = lerp(1.0f, sqrt(saturate(left / 0.9f)), flying);
        const float cw = gP[0].y * max(wd * max(swell, 0.3f) * nose, 0.02f), h = y + flow * cw * 0.35f, ww = max(cw, px);
        const float core = exp(-pow(abs(h / ww), 2.6f)) * min(1.0f, cw / px);
        const float sheath = FxBell(h / (cw * 2.1f + px));
        const float streak = smoothstep(0.50f, 0.74f, FxFbm2(float2(adv * 0.55f, y * 46.0f + flow * 2.0f), 3));   // 進む向きの縞
        const float veil = smoothstep(0.38f, 0.80f, fine) * exp(-abs(y) / (gP[0].z * 0.22f)) * saturate(wd);
        c  = gColC.rgb * core * 2.3f * pulse;
        c += gColA.rgb * sheath * (0.30f + 1.1f * streak) * pulse + gColA.rgb * veil * 0.7f;
        c += gColA.rgb * streak * exp(-abs(y) / (gP[0].z * 0.13f)) * 0.9f * saturate(wd);
        c += gColB.rgb * exp(-abs(y) / (gP[0].z * 0.16f)) * 0.55f * saturate(wd) * (0.55f + 0.9f * beat + 0.5f * flow);
        [unroll] for (int k = 0; k < 4; ++k)                                                // 巻き付く流れ。手前を通る側だけ明るい
        {
            const float fk = float(k), dir = (k & 1) ? 1.0f : -1.0f;
            const float a = dir * (z * (1.7f + 0.35f * fk) - t * (15.0f + 3.0f * fk)) + fk * 1.7f;
            const float rad = gP[0].z * (0.20f + 0.055f * fk) * (0.75f + 0.5f * beat) * saturate(wd) * smoothstep(0.0f, 0.8f, z) * nose;
            const float th = 0.012f + 0.014f * saturate(sin(a * 0.37f + fk)), yy = (y - sin(a) * rad) / max(th, px);
            const float front = 0.5f + 0.5f * cos(a);
            c += (gColA.rgb * 1.7f + gColC.rgb * 0.45f * front) * (FxBell(yy) + 0.10f * exp(-abs(yy) * 0.35f)) * min(1.0f, th / px) * (0.12f + 0.88f * front * front) * (0.5f + 0.7f * fine);
        }
        const float ball = length(float2(left - 0.55f, y));                                    // 先端の丸い光
        c += flying * (gColC.rgb * 4.0f * FxBell(ball / 0.095f) + gColA.rgb * 2.4f * exp(-ball / 0.085f));
        c *= win * win * smoothstep(0.0f, 0.10f, z);
    }
    else
    {
        const float x = i.uv.y * 4.0f;
        const float gate = smoothstep(0.30f, 0.62f, FxNoise2(float2(z * 0.9f - t * gP[2].x * 0.5f, i.b.y * 90.0f + floor(t * 11.0f))));
        c = (gColC.rgb * FxBell(x * 1.1f) * 0.9f + gColA.rgb * (FxBell(x * 0.8f) + 0.14f * win * win)) * i.a.w * gate * saturate(wd * 1.6f) * (0.4f + i.b.y);
        c *= smoothstep(0.0f, 0.2f, z);
    }
    return FxAdd(c * tip * i.b.z * FxSoft(i));
}
