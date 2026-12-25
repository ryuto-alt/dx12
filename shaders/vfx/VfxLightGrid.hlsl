// VfxLightGrid.hlsl - 光の格子（.uvfx の layers[].light）。焼いた立体 1 つにつき 1 枚の RGBA16F を、毎フレーム作る。src/renderer/vfx/VfxLightGrid.cpp。
//   R = 主な光までの光学的厚み τ、G = 空の見え方の τ、B = 火の光が煙の中を回り込んだ量、A = profile（縁 0、芯 1）。読むのは fx/FxVolumeLight.hlsli。
//   1 CSDensity: 濃さ（0..1）と火   2 CSMip: 縮小   3 CSSweep: 光の向きに 1 列 1 スレッドで端まで積分   4 CSCone: 半分の格子で 14 方向   5 CSFinal: まとめ
//   まわりの灯り（ほかのエフェクトの lights と、場面の点光源・スポット）があるときだけ、CSAround が半分の格子に、届いた光の色を焼く
#include "fx/FxCommon.hlsli"
static const float VL_FIRE_SIGMA = 0.12f;   // 火の光の回り込みに使う、遮りの割合（何度も散って届くので、まっすぐの光より深く届く）
cbuffer VlPass : register(b1)
{
    uint4  cRes;     // xyz = 格子の数, w = ミップの段 / 主軸
    uint4  cIdx;     // x = 書き先, y = 濃さ, z = ずらした格子, w = 空と火
    float4 cSweep;   // xy = ずれ, zw = 始まり
    float4 cStep;    // x = 1 歩の長さ, y = 番号の大きい側から 1, z = ずらした格子の幅, w = 同じく奥行き
};

[numthreads(4, 4, 4)]
void CSDensity(uint3 id : SV_DispatchThreadID)
{
    RWTexture3D<float2> dst = ResourceDescriptorHeap[cIdx.x];
    const float3 p = lerp(gVlLo.xyz, gVlHi.xyz, (float3(id) + 0.5f) / float3(cRes.xyz));
    float3 lo, hi;
    FxVolumeBounds(lo, hi);
    const float2 v = all(p > lo) && all(p < hi) ? FxVolume(p, gTime.x) : 0.0f;
    float d = smoothstep(gVlMap.x, gVlMap.y, v.x);
    const float life = asfloat(gVlSrv.z);
    if (life > 0.0f)   // 温度の欄が年齢の素材: 口を出た時刻で、まだ出ていない煙と、もう出ない煙を除く
    {
        const float born = gTime.x - v.y * life, stop = asfloat(gVlSrv.y);
        d *= smoothstep(-0.05f, 0.30f, born) * (1.0f - smoothstep(stop - 1.5f, stop - 0.6f, born)) * (1.0f - FxEmitAhead(p * (1.0f + 0.7f * exp(-2.0f * gTime.x)), gTime.x));
    }
    dst[id] = float2(d, d * smoothstep(gVlMap.z, gVlMap.w, v.y));
}

[numthreads(4, 4, 4)]
void CSMip(uint3 id : SV_DispatchThreadID)
{
    Texture3D<float2> src = ResourceDescriptorHeap[cIdx.y];
    RWTexture3D<float2> dst = ResourceDescriptorHeap[cIdx.x];
    dst[id] = src.SampleLevel(gFxClamp, (float3(id) + 0.5f) / float3(cRes.xyz), float(cRes.w) - 1.0f);
}

float3 Swizzle(float u, float v, float m, uint axis) { return axis == 0u ? float3(m, u, v) : axis == 1u ? float3(v, m, u) : float3(u, v, m); }

[numthreads(8, 8, 1)]
void CSSweep(uint3 id : SV_DispatchThreadID)
{
    Texture3D<float2> src = ResourceDescriptorHeap[cIdx.y];
    RWTexture3D<float> dst = ResourceDescriptorHeap[cIdx.x];
    const float3 n = float3(cRes.xyz);
    const uint  len = cRes[cRes.w];
    float sum = 0.0f;
    [loop] for (uint k = 0u; k < len; ++k)
    {
        const float2 c = float2(id.xy) + cSweep.zw + cSweep.xy * float(k);
        const float3 q = Swizzle(c.x, c.y, cStep.y > 0.5f ? float(len - 1u - k) : float(k), cRes.w);
        const float d = all(q > -1.0f) && all(q < n) ? src.SampleLevel(gFxClamp, (q + 0.5f) / n, 0).x : 0.0f;
        dst[uint3(id.xy, k)] = sum + 0.5f * d;
        sum += d;
    }
}

static const float3 kDir[14] = {
    float3(0, 1, 0), float3(0, -1, 0), float3(1, 0, 0), float3(-1, 0, 0), float3(0, 0, 1), float3(0, 0, -1),
    float3(.577f, .577f, .577f), float3(-.577f, .577f, .577f), float3(.577f, .577f, -.577f), float3(-.577f, .577f, -.577f),
    float3(.577f, -.577f, .577f), float3(-.577f, -.577f, .577f), float3(.577f, -.577f, -.577f), float3(-.577f, -.577f, -.577f) };

[numthreads(4, 4, 4)]
void CSCone(uint3 id : SV_DispatchThreadID)
{
    Texture3D<float2> src = ResourceDescriptorHeap[cIdx.y];
    RWTexture3D<float2> dst = ResourceDescriptorHeap[cIdx.x];
    const float3 uvw = (float3(id) + 0.5f) * 2.0f / float3(cRes.xyz), ext = gVlHi.xyz - gVlLo.xyz, vx = ext / float3(cRes.xyz);
    const float  vox = max(vx.x, max(vx.y, vx.z)), kSky = 0.5f * gVlLo.w, kFire = VL_FIRE_SIGMA * gVlLo.w;
    float sky = 0.0f, wsum = 0.0f, fire = 0.0f;
    [loop] for (uint i = 0u; i < 14u; ++i)
    {
        const float3 step1 = kDir[i] * vox / ext;
        float s = 1.0f, tau = 0.0f, tauF = 0.0f;
        [loop] for (uint k = 0u; k < 5u; ++k)   // 区間は 1, 2, 4, 8, 16, 32 格子で区切る。遠いほど粗いミップ
        {
            const float3 u = uvw + step1 * (s * 1.5f);
            if (any(u < 0.0f) || any(u > 1.0f)) break;
            const float2 v = src.SampleLevel(gFxClamp, u, float(k) * 0.9f + 0.4f);
            const float  dl = s * vox, a = kFire * v.x * dl;
            fire += exp(-tauF) * kFire * v.y * dl * (a > 1e-3f ? (1.0f - exp(-a)) / a : 1.0f);
            tauF += a; tau += kSky * v.x * dl;
            s *= 2.0f;
        }
        const float w = saturate(kDir[i].y * 0.5f + 0.5f) + 0.05f;   // 上の空ほど明るい
        sky += w * exp(-tau); wsum += w;
    }
    dst[id] = float2(-log(max(sky / wsum, 1e-4f)) * 2.0f, fire / 14.0f);
}

// まわりの灯り 2 つまで。灯りの側の面が明るく、反対側と奥は暗い（VlOwn と同じ減り方。厚みは見積もらず、灯りの方へ 6 段進んで測る）
[numthreads(4, 4, 4)]
void CSAround(uint3 id : SV_DispatchThreadID)
{
    Texture3D<float2> src = ResourceDescriptorHeap[cIdx.y];
    RWTexture3D<float4> dst = ResourceDescriptorHeap[cIdx.x];
    const float3 uvw = (float3(id) + 0.5f) * 2.0f / float3(cRes.xyz), ext = gVlHi.xyz - gVlLo.xyz, vx = ext / float3(cRes.xyz);
    const float  vox = max(vx.x, max(vx.y, vx.z));
    const float  wide = src.SampleLevel(gFxClamp, uvw, 2.6f).x;
    if (wide < 0.0005f) { dst[id] = 0.0f; return; }   // まわりに煙が無い
    const float3 e = 1.5f * vox / ext, p = lerp(gVlLo.xyz, gVlHi.xyz, uvw), wp = FxToWorld(p);
    const float  d0 = src.SampleLevel(gFxClamp, uvw, 1.0f).x;
    float3 n = d0 - float3(src.SampleLevel(gFxClamp, uvw + float3(e.x, 0, 0), 1.0f).x, src.SampleLevel(gFxClamp, uvw + float3(0, e.y, 0), 1.0f).x, src.SampleLevel(gFxClamp, uvw + float3(0, 0, e.z), 1.0f).x);
    n *= rsqrt(max(dot(n, n), 1e-6f));   // 煙の外へ向く向き
    float3 sum = gArRest.rgb * (0.65f * exp(-2.0f * smoothstep(0.12f, 0.92f, 0.5f * (d0 + wide))));
    [loop] for (uint k = 0u; k < 2u; ++k)
    {
        const float3 c = FxAround(k, wp);
        if (dot(c, 1.0f) <= 1e-5f) continue;
        const float3 d = FxToLocal(gArPos[k].xyz) - p;
        const float  len = length(d);
        const float3 dir = d / max(len, 1e-4f), step1 = dir * vox / ext;
        float s = 1.0f, tau = 0.5f * d0 * min(vox, len);
        [loop] for (uint i = 0u; i < 6u; ++i)   // 区間は 1, 2, 4, 8, 16, 32, 64 格子で区切る。灯りの所で止まる
        {
            const float3 u = uvw + step1 * (s * 1.5f);
            const float  dl = min(s * vox, len - s * vox);
            if (dl <= 0.0f || any(u < 0.0f) || any(u > 1.0f)) break;
            tau += src.SampleLevel(gFxClamp, u, float(i) * 0.9f + 0.4f).x * dl;
            s *= 2.0f;
        }
        tau *= gVlLo.w;
        sum += c * ((0.72f * exp(-tau) + 0.28f * exp(-0.15f * tau)) * (0.45f + 1.1f * saturate(0.5f + 0.5f * dot(n, dir))));
    }
    dst[id] = float4(sum, 1.0f);
}

[numthreads(4, 4, 4)]
void CSFinal(uint3 id : SV_DispatchThreadID)
{
    Texture3D<float2> dens = ResourceDescriptorHeap[cIdx.y];
    Texture3D<float>  sweep = ResourceDescriptorHeap[cIdx.z];
    Texture3D<float2> cone = ResourceDescriptorHeap[cIdx.w];
    RWTexture3D<float4> dst = ResourceDescriptorHeap[cIdx.x];
    const float3 n = float3(cRes.xyz), uvw = (float3(id) + 0.5f) / n;
    const uint a = cRes.w;
    const float k = cStep.y > 0.5f ? float(cRes[a] - 1u - id[a]) : float(id[a]);
    const float2 c = float2(id[(a + 1u) % 3u], id[(a + 2u) % 3u]) - cSweep.zw - cSweep.xy * k;
    const float tau = sweep.SampleLevel(gFxClamp, float3((c + 0.5f) / cStep.z, (k + 0.5f) / cStep.w), 0) * cStep.x * gVlLo.w;
    const float2 sf = cone.SampleLevel(gFxClamp, uvw, 0);
    // ぼかした濃さは平らな表面で 0.5、奥で 1、細い所では小さいまま
    const float wide = dens.SampleLevel(gFxClamp, uvw, 2.6f).x, blur = 0.5f * (dens.SampleLevel(gFxClamp, uvw, 1.5f).x + wide);
    dst[id] = float4(min(tau, 1000.0f), min(sf.x, 1000.0f), sf.y, max(smoothstep(0.12f, 0.92f, blur), wide > 0.0005f ? 0.004f : 0.0f));   // まわりの約 6 マスに何も無い所だけ 0（VlEmpty が飛ばす）
}
