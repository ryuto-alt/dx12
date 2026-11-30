// VfxCommon.hlsli - UnoFX（W1-BD4）の共通部。src/renderer/vfx/VfxTypes.h と一致させること。
//   粒子 64B（GPart）、命令 48B（GOp）、乱数は VfxSpawnMath.h の Pcg / HashU / Hash01 と同じ式。
#ifndef UNO_VFX_COMMON_HLSLI
#define UNO_VFX_COMMON_HLSLI

struct GPart
{
    float3 pos; float age;
    float3 vel; float life;     // life == 0 は死んでいる
    uint   id;
    uint   c0a; uint c0b;       // 開始色 half4
    uint   c1a; uint c1b;       // 終了色 half4
    uint   size;                // half2（開始, 終了）
    uint   rot;                 // half2（角度, 角速度）
    uint   flags;
};

struct GOp
{
    uint   op;
    float  a0; float a1; float a2;
    float4 b;
    float4 c;
};

static const uint kOpShape = 1, kOpVelocity = 2, kOpLifetime = 3, kOpSize = 4, kOpColor = 5, kOpRotation = 6;
static const uint kOpGravity = 16, kOpDrag = 17, kOpCurl = 18, kOpVortex = 19, kOpAttract = 20, kOpFloor = 21;
static const uint kOpCollide = 22, kOpPlane = 23;   // W2-D1: 深度による衝突 / 平面（VfxCollision.hlsli）

#ifndef UNO_VFX_NO_OPS
StructuredBuffer<GOp> gOps : register(t0);
SamplerState gLinearWrap : register(s0);
#endif

static const float kPi = 3.14159265358979f;
static const float kCurlWorldSize = 8.0f;

uint Pcg(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
uint HashU(uint seed, uint id, uint salt) { return Pcg(seed ^ Pcg(id + salt * 0x9E3779B9u)); }
float Hash01(uint seed, uint id, uint salt) { return float(HashU(seed, id, salt) >> 8) * (1.0 / 16777216.0); }

uint  PackHalf2(float x, float y) { return f32tof16(x) | (f32tof16(y) << 16); }
float2 UnpackHalf2(uint v) { return float2(f16tof32(v & 0xFFFFu), f16tof32(v >> 16)); }
float4 UnpackColor(uint a, uint b) { return float4(UnpackHalf2(a), UnpackHalf2(b)); }

#ifndef UNO_VFX_NO_OPS
#include "VfxCollision.hlsli"

// 粒子の更新（update スタック）。pos / vel / age を進める。life を 0 にして殺すことがある（floor の kill / collision の kill）。
//   flags: bit0..7 は衝突（kFlagResting / kFlagCollided）。bit8 以上には触らない。sizePk: 粒子の size（half2）。collision の半径に使う。
void StepParticle(inout float3 pos, inout float3 vel, inout float age, inout float life, inout uint flags, uint sizePk,
                  float dt, float simTime, uint opStart, uint opCount, uint curlSrv)
{
    float3 acc = float3(0, 0, 0);
    float dragK = 0.0;
    float  floorH = 0, floorBounce = 0, floorFric = 0, floorKill = 0;
    bool   hasFloor = false;
    bool   hasCollide = false;
    GOp    colOp = (GOp)0;
    float4 planes[4] = { float4(0, 1, 0, 0), float4(0, 1, 0, 0), float4(0, 1, 0, 0), float4(0, 1, 0, 0) };
    uint   nPlanes = 0;
    const float3 posStart = pos;
    for (uint i = 0; i < opCount; ++i)
    {
        GOp o = gOps[opStart + i];
        if (o.op == kOpGravity)       acc += float3(o.a0, o.a1, o.a2);
        else if (o.op == kOpDrag)     dragK += o.a0;
        else if (o.op == kOpCurl)
        {
            Texture3D<float4> curl = ResourceDescriptorHeap[curlSrv];
            float3 uvw = pos * (o.a1 / kCurlWorldSize) + simTime * o.a2 * float3(0.13, 0.07, 0.11);
            acc += curl.SampleLevel(gLinearWrap, uvw, 0).xyz * o.a0;
        }
        else if (o.op == kOpVortex)
        {
            float3 axis = float3(o.a0, o.a1, o.a2);
            float3 r = pos - o.b.xyz;
            float3 radial = r - axis * dot(r, axis);
            float dist = length(radial);
            float3 tang = cross(axis, radial) / max(dist, 1e-3);
            acc += tang * (o.b.w * saturate(1.0 - dist / o.c.x));
        }
        else if (o.op == kOpAttract)
        {
            float3 d = o.b.xyz - pos;
            float d2 = dot(d, d) + o.c.y * o.c.y;
            float inv = rsqrt(d2);
            acc += d * inv * (o.b.w * saturate(1.0 - sqrt(d2) / o.c.x));
        }
        else if (o.op == kOpFloor)
        {
            hasFloor = true; floorH = o.a0; floorBounce = o.a1; floorFric = o.a2; floorKill = o.b.x;
        }
        else if (o.op == kOpCollide) { hasCollide = true; colOp = o; }
        else if (o.op == kOpPlane)
        {
            if (nPlanes < 4u) { planes[nPlanes] = float4(o.a0, o.a1, o.a2, o.b.x); ++nPlanes; }
        }
    }

    CollParams cp = (CollParams)0;
    float cr = 0.0;
    if (hasCollide)
    {
        cp.restitution = colOp.a0; cp.friction = colOp.a1; cp.thickness = colOp.a2;
        cp.radiusMul = colOp.b.x; cp.response = uint(colOp.b.y + 0.5); cp.restSpeed = colOp.b.z;
        cp.maxSub = uint(colOp.b.w + 0.5);
        const float2 sz = UnpackHalf2(sizePk);
        cr = max(lerp(sz.x, sz.y, saturate(age / max(life, 1e-6))) * 0.5 * cp.radiusMul, 0.002);
        if ((flags & kFlagResting) != 0u)
        {
            // 静止中: 面がまだ支えているなら積分を飛ばす（ジッタを止める）。外れたら通常へ戻す
            bool supported = CollStillSupported(CollFetch(pos), cr, cp) != 0u;
            for (uint k = 0; k < nPlanes && !supported; ++k)
                supported = dot(planes[k].xyz, pos) + planes[k].w < cr + 0.02;
            if (supported) { age += dt; return; }
            flags &= ~kFlagResting;
        }
    }

    vel += acc * dt;
    vel *= exp(-dragK * dt);
    pos += vel * dt;
    if (hasFloor && pos.y < floorH)
    {
        if (floorKill > 0.5) life = 0.0;
        pos.y = floorH;
        vel.y = abs(vel.y) * floorBounce;
        vel.xz *= (1.0 - floorFric);
    }
    if (hasCollide)
    {
        // update スタックの最後: 深度（画面の外は通過）→ 平面
        const uint nSub = CollSubdivisions(posStart, pos, cp.maxSub);
        CollResult hit = CollSweep(posStart, pos, vel, cr, cp, nSub);
        if (hit.hit != 0u) { pos = hit.pos; vel = hit.vel; flags |= hit.flagsAdd; if (hit.kill != 0u) life = 0.0; }
        for (uint k2 = 0; k2 < nPlanes; ++k2)
        {
            CollResult ph = CollPlaneHit(pos, vel, cr, planes[k2].xyz, planes[k2].w, cp);
            if (ph.hit != 0u) { pos = ph.pos; vel = ph.vel; flags |= ph.flagsAdd; if (ph.kill != 0u) life = 0.0; }
        }
    }
    age += dt;
}
#endif

#endif
