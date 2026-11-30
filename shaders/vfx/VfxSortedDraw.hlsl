// VfxSortedDraw.hlsl - UnoFX のソート済みの 1 回の描画（W2-D2 / VFX-04b）。
//   CSSortArgs が書いた ExecuteIndirect の引数（頂点 6、インスタンス = 件数）で、ソートしたキーの列を先頭から 1 回で描く。
//   VS は gSorted[iid] から（プールの添字 18bit | instIdx << 24）を取り、gInst[instIdx]（DrawCB 36 DWORD + FlipCB 24 DWORD = 240B）で
//   スプライト（円形）かフリップブックかを分岐する。同じインスタンスの粒子が（priority と深度が同じ範囲で）並ぶので、wave の中の分岐はほとんど揃う。
//   PSO は 1 本（ONE / INV_SRC_ALPHA は VfxDraw と同じ）。深度は読み取り専用の DSV でテストする版（LESS_EQUAL・書き込みなし）としない版の 2 本。
//   PS の中の手動の破棄（NDC の深度の比較）は、ソフトパーティクルの計算のために残す。
// VFX-05（K9）: VfxLighting.hlsli を先に include して VFX_TLV を定義する（VfxLightingSample() を呼ぶのはこのシェーダだけ）。
//   tlv の SRV の添字と gridParams は、gInst の先頭の共通の欄（256B。ルート CBV b1）で受ける。valid=false のフレームは従来の灰色の式と同じ値で描く。
// ルートシグネチャ: t0 = gPool, t1 = gSorted, t2 = gInst（root SRV。ByteAddressBuffer）, b0 = ViewCB, b1 = HdrCB（root CBV）, s0 = 線形クランプ（静的）
#define UNO_VFX_NO_OPS
#define VFX_TLV 1
#include "VfxCommon.hlsli"
#include "VfxSixWay.hlsli"
#include "VfxLighting.hlsli"
#include "VfxDrawCommon.hlsli"

StructuredBuffer<GPart>  gPool   : register(t0);
StructuredBuffer<uint2>  gSorted : register(t1);
ByteAddressBuffer        gInst   : register(t2);
SamplerState             gLinearClamp : register(s0);

// 全インスタンスで共通の値は、毎頂点にバッファを引かず、ルート CBV（定数キャッシュ）で受ける。
//   b0 = ViewCB: 先頭の 1 件（gInst の 1 件目）の DrawCB の先頭 96B（転置済みの viewProj の行、camRight、camUp）。どの件も同じ値。
//   b1 = HdrCB: gInst の先頭の共通の欄（VFX-05: tlv の SRV の添字と gridParams、hdr.x = tlv が有効）
cbuffer ViewCB : register(b0)
{
    float4 vp0, vp1, vp2, vp3;   // clip_j = dot(float4(p, 1), vp_j)（メモリの並びのまま）
    float4 camRight, camUp;
};
cbuffer HdrCB : register(b1)
{
    uint4  tlvSrv;
    float4 gridParams;
    uint4  hdr;        // x = tlv が有効, y = 深度の SRV 番号（0xFFFFFFFF で無し）
    float4 proj;       // x = projA, y = projB（ソフトパーティクルの線形深度。透視は d = A + B / z、正射は d = A * z + B）
    // W2-D3（速度の組だけが読む。ジッタなしの viewProj と前フレームの viewProj。HLSL の mul 用に転置済みの行ではなく、メモリの並びのまま:
    //   clip_j = dot(float4(p, 1), row_j)）。velP.x = 前の位置を出す dt（pos - vel * dt）
    float4 cvp0, cvp1, cvp2, cvp3;
    float4 pvp0, pvp1, pvp2, pvp3;
    float4 velP;
};
// W2-D3: 描画する組。x = 0 全解像度の組だけ / 1 半解像度の組だけ / 2 すべて（従来どおり）/ 3 速度を書く全解像度の組だけ
//        y = 半解像度の最小 / 最大の深度の SRV（R16G16F。x = 最小の線形深度）。z = 被覆の倍率（asfloat。VFX_COVERAGE のとき）
cbuffer GroupCB : register(b2)
{
    uint4 grp;
};
static const uint kFlagHalf = 32u;       // uP.z の bit5: 半解像度の組
static const uint kFlagVelocity = 64u;   // uP.z の bit6: 速度を書く（alphaMin は DrawCB.camUp.w = gInst の +92）

// gInst の並び（src/renderer/vfx/VfxSystem.cpp の kInstHeaderBytes / kInstStride と一致）
//   先頭 256B（CBV の境界）: uint4 tlvSrv; float4 gridParams; uint4 hdr（x = tlv が有効）; 残りは予備
//   以降 240B ごと: DrawCB（36 DWORD。VfxDraw.hlsl と同じ）+ FlipCB（24 DWORD。VfxSpriteDraw.hlsl と同じ）
static const uint kInstHeader = 256u;
static const uint kInstStride = 240u;

struct InstCommon { float4 params, params2; uint4 uP; };          // 毎頂点（DrawCB の、インスタンスごとに違う欄だけ）
struct InstFlip   { uint4 fTex, fGrid; float4 fP0, fLight, fSun, fAmb; };   // フリップブックだけ（FlipCB）

InstCommon LoadCommon(uint idx)
{
    const uint o = kInstHeader + idx * kInstStride;
    InstCommon d;
    d.params = asfloat(gInst.Load4(o + 96));   d.params2 = asfloat(gInst.Load4(o + 112));
    d.uP = gInst.Load4(o + 128);
    return d;
}

InstFlip LoadFlip(uint idx)
{
    const uint o = kInstHeader + idx * kInstStride + 144u;
    InstFlip d;
    d.fTex = gInst.Load4(o); d.fGrid = gInst.Load4(o + 16);
    d.fP0 = asfloat(gInst.Load4(o + 32)); d.fLight = asfloat(gInst.Load4(o + 48));
    d.fSun = asfloat(gInst.Load4(o + 64)); d.fAmb = asfloat(gInst.Load4(o + 80));
    return d;
}

struct VSOut
{
    float4 pos   : SV_POSITION;
    float4 color : COLOR0;                        // 色（intensity 込み）と alpha（fade 込み）
    float2 c     : TEXCOORD0;                     // 四角形の中心からの位置（-1..1。上が +）
    float  viewZ : TEXCOORD1;
    nointerpolation float  sizeW  : TEXCOORD2;
    nointerpolation uint   inst   : TEXCOORD3;
    nointerpolation float  tLife  : TEXCOORD4;
    nointerpolation float3 lightB : TEXCOORD5;
    nointerpolation uint2  frames : TEXCOORD6;
    nointerpolation float  ft     : TEXCOORD7;
    nointerpolation float3 amb    : TEXCOORD8;    // 6-way の環境光
    nointerpolation float  sunScale : TEXCOORD9;
    nointerpolation float3 fogT   : TEXCOORD10;   // PS は hdr.x（tlv が有効）のときだけ読む
    nointerpolation float3 fogIn  : TEXCOORD11;
    // PS が毎画素にバッファを引かず、per-fragment の属性も最小にするため、スプライトの PS に要るインスタンスごとの値は 5 つに詰めて VS が渡す
    //   （全件共通の projA / projB / 深度の SRV は HdrCB。インスタンスの表の読み込みはフリップブックの分岐の中だけ）
    nointerpolation float3 nf     : TEXCOORD12;   // x = softDistance（params.y）, y = nearFade の開始, z = nearFade の長さ
    nointerpolation uint   flags  : TEXCOORD13;   // bit0..7 = uP.z（bit0 alpha, bit1 正射, bit2..3 softMode, bit4 フリップブック）, bit8 = uP.w の bit0（実深度あり）, bit16..31 = softContrast（half）
#if VFX_VELOCITY
    nointerpolation float3 velo   : TEXCOORD14;   // xy = 画面の速度（速度 RT と同じ規約）, z = alphaMin
#endif
};

#if VFX_VELOCITY
float4 ProjectRows(float4 r0, float4 r1, float4 r2, float4 r3, float3 p)
{
    const float4 v = float4(p, 1.0);
    return float4(dot(v, r0), dot(v, r1), dot(v, r2), dot(v, r3));
}
#endif

// 半解像度の組の PS 用のソフトパーティクル（W2-D3）。シーンの深度は半解像度の最小の線形深度（R16G16F の x）。
//   隠れた断片の破棄は、最大の深度で作った半解像度の D32 でハードウェアがする。式は ApplyDepthSoft と同じ（線形深度が最初から要る点だけ違う）。
float ApplyDepthSoftHalf(float a, uint flags, float softDistance, float viewZ, float ndcZ, float2 c, float sizeW, float2 svXY)
{
    if ((flags & 256u) == 0u || grp.y == 0xFFFFFFFFu) return a;
    Texture2D<float2> mm = ResourceDescriptorHeap[grp.y];
    const float sceneZ = mm.Load(int3(int2(svXY), 0)).x;
    const bool orthoView = (flags & 2u) != 0u;
    const float A = proj.x, B = proj.y;
    const uint softMode = (flags >> 2) & 3u;
    const float selfZ = orthoView ? (abs(A) > 1e-12 ? (ndcZ - B) / A : 0.0) : viewZ;
    if (softMode == 2u)
    {
        if (abs(A) > 1e-12) a *= SoftSphere(sizeW, c, selfZ, sceneZ, -B / A);
    }
    else if (softDistance > 0.0)
    {
        const float x = saturate((sceneZ - selfZ) / softDistance);
        a *= softMode == 1u ? SoftContrast(x, f16tof32(flags >> 16)) : x;
    }
    return a;
}

VSOut VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    const uint2 key = gSorted[iid];
    const uint poolIdx = key.y & 0x3FFFFu;
    const uint ii = key.y >> 24;
    GPart p = gPool[poolIdx];
    VSOut o;
    o.color = 0; o.c = 0; o.viewZ = 0; o.sizeW = 0; o.inst = ii; o.tLife = 0; o.lightB = 0; o.frames = 0; o.ft = 0;
    o.amb = 0; o.sunScale = 1; o.fogT = 1; o.fogIn = 0; o.nf = 0; o.flags = 0;
#if VFX_VELOCITY
    o.velo = 0;
#endif
    if (p.life <= 0.0 || p.age >= p.life)
    {
        o.pos = float4(2.0, 2.0, 2.0, 1.0);   // クリップ外（四角形ごと捨てる）
        return o;
    }
    const InstCommon d = LoadCommon(ii);
    {
        // W2-D3: 組ごとに捨てる（全部の組を描くときは何もしない = 従来と同じ）
        const bool isHalf = (d.uP.z & kFlagHalf) != 0u;
        const bool isVel = (d.uP.z & kFlagVelocity) != 0u;
        if ((grp.x == 0u && isHalf) || (grp.x == 1u && !isHalf) || (grp.x == 3u && (isHalf || !isVel)))
        {
            o.pos = float4(2.0, 2.0, 2.0, 1.0);
            return o;
        }
    }
    o.nf = float3(d.params.y, d.params2.z, d.params2.w);
    o.flags = (d.uP.z & 0xFFu) | ((d.uP.w & 1u) << 8) | (d.uP.w & 0xFFFF0000u);
    const bool flipbook = (d.uP.z & 16u) != 0u;
    float2 c = kCorners[vid];
    float t = saturate(p.age / p.life);
    float2 sz = UnpackHalf2(p.size);
    float size = lerp(sz.x, sz.y, t);
    float4 col = lerp(UnpackColor(p.c0a, p.c0b), UnpackColor(p.c1a, p.c1b), t);

    float3 wp;
    float3 ambIn = float3(0, 0, 0);
    if (flipbook)
    {
        const InstFlip f = LoadFlip(ii);
        float3 bx, by, bz; float angle;
        wp = FlipWorldPos(p, c, size, (f.fTex.w & 16u) != 0u, camRight.xyz, camUp.xyz, d.params.w, bx, by, bz, angle);
        float3 Lw = f.fLight.xyz;
        float cx = dot(Lw, bx), cy = dot(Lw, by), cz = dot(Lw, bz);
        float sa = sin(angle), ca = cos(angle);
        o.lightB = float3(cx * ca + cy * sa, -cx * sa + cy * ca, cz);
        FbPick pick = FbPickFrames(f.fGrid.z, p.age, p.life, f.fP0.x, FbStartFrame(p.id, f.fGrid.z));
        o.frames = uint2(pick.a, pick.b);
        o.ft = pick.t;
        ambIn = f.fAmb.rgb;
        o.amb = ambIn;
    }
    else
    {
        wp = SpriteWorldPos(p, c, size, camRight.xyz, camUp.xyz, d.params.w);
    }
    const float4 v = float4(wp, 1.0);
    o.pos = float4(dot(v, vp0), dot(v, vp1), dot(v, vp2), dot(v, vp3));
    o.color = float4(col.rgb * d.params.x, col.a * FadeCurve(t, (uint)(d.params.z + 0.5)));
    o.c = c;
    o.viewZ = o.pos.w;
    o.sizeW = size;
    o.tLife = t;
#if VFX_VELOCITY
    {
        // 粒子の中心の画面の速度: project(pos) - project_prev(pos - vel * dtPrev)（構造体に前の位置を持たない）。ジッタなしの行列
        const float4 cc = ProjectRows(cvp0, cvp1, cvp2, cvp3, p.pos);
        const float4 pc = ProjectRows(pvp0, pvp1, pvp2, pvp3, p.pos - p.vel * velP.x);
        float2 sv = float2(0.0, 0.0);
        if (cc.w > 1e-6 && pc.w > 1e-6)
            sv = (cc.xy / cc.w - pc.xy / pc.w) * float2(0.5, -0.5);
        o.velo = float3(sv, asfloat(gInst.Load(kInstHeader + ii * kInstStride + 92u)));
    }
#endif

    // VFX-05: 粒子の中心の 1 点でライティング体積を引く（valid=false の間は何もしない = 従来の値）
    if (hdr.x != 0u)
    {
        const float4 pw = float4(p.pos, 1.0);
        const float pcw = dot(pw, vp3);
        const float2 ndc = float2(dot(pw, vp0), dot(pw, vp1)) / max(abs(pcw), 1e-6);
        ParticleLight pl = ShadeParticleLight(ambIn, true, tlvSrv, gridParams, p.pos, pcw, float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5));
        o.amb = pl.ambient; o.sunScale = pl.sunScale; o.fogT = pl.fogT;
        o.fogIn = pl.fogInscatter;
    }
    return o;
}

#if VFX_VELOCITY
float2 PSMain(VSOut i) : SV_Target
#elif VFX_COVERAGE
float4 PSMain(VSOut i) : SV_Target
#else
float4 PSMain(VSOut i) : SV_Target
#endif
{
    const bool flipbook = (i.flags & 16u) != 0u;
    const bool alphaBlend = (i.flags & 1u) != 0u;
    const bool orthoView = (i.flags & 2u) != 0u;
    float3 baseRgb;
    float a;
    if (flipbook)
    {
        const InstFlip d = LoadFlip(i.inst);   // フリップブックだけ表を引く
        const float2 uv = float2(i.c.x * 0.5 + 0.5, 0.5 - i.c.y * 0.5);   // 枠内 uv（左上 (0,0)、v 下向き）
        const FbShaded sh = FlipShade(d.fTex, d.fGrid, d.fP0, d.fLight.w, d.fSun.w, d.fAmb.w, i.amb, d.fSun.rgb * i.sunScale,
                                      gLinearClamp, uv, i.frames, i.ft, i.tLife, i.lightB, i.color.rgb);
        baseRgb = sh.rgb;
        a = i.color.a * sh.a * RootFadeV(uv.y, asfloat(d.fGrid.w));
    }
    else
    {
        const float r2 = dot(i.c, i.c);
        if (r2 >= 1.0) discard;
        float shape = 1.0 - r2;
        shape *= shape;
        baseRgb = i.color.rgb;
        a = i.color.a * shape;
    }
    if (!orthoView) a *= saturate((i.viewZ - i.nf.y) / max(i.nf.z, 1e-6));   // nearFade
    // ApplyDepthSoft は DrawCB の欄（params.y、params2.xy、uP.yzw）で受ける。全件共通の値は HdrCB、インスタンスごとの値は nf / flags から組み直す
    if (grp.x == 1u)   // W2-D3: 半解像度の組（シーンの深度は半解像度の最小の線形深度）
        a = ApplyDepthSoftHalf(a, i.flags, i.nf.x, i.viewZ, i.pos.z, i.c, i.sizeW, i.pos.xy);
    else
        a = ApplyDepthSoft(float4(0.0, i.nf.x, 0.0, 0.0), float4(proj.x, proj.y, 0.0, 0.0),
                           uint4(0u, hdr.y, i.flags & 0xFFu, ((i.flags >> 8) & 1u) | (i.flags & 0xFFFF0000u)), i.pos, i.viewZ, i.c, i.sizeW, a);
#if VFX_VELOCITY
    // 速度の組: 不透明度が alphaMin を超える画素だけ書く
    if (a <= i.velo.z) discard;
    return i.velo.xy;
#else
    float3 rgb = baseRgb * a;
#if VFX_COVERAGE
    // 反応マスクの被覆（K8）: α 粒子は min(α * scale, 0.9)、加算は min(luma(rgb) * scale, 0.9)（VfxLowResMath.h の CoverageValue）
    {
        const float scale = asfloat(grp.z);
        const float v = alphaBlend ? a * scale : dot(rgb, float3(0.2126, 0.7152, 0.0722)) * scale;
        const float cv = clamp(v, 0.0, 0.9);
        if (cv <= 0.0) discard;
        return float4(cv, 0.0, 0.0, 0.0);
    }
#else
    if (hdr.x != 0u)   // VFX-05: ライティング体積が有効なフレームだけフォグを掛ける（無効なら従来と同じ値）
    {
        rgb *= i.fogT;
        if (alphaBlend) rgb += i.fogIn * a;   // フォグの散乱光は遮る粒子（alpha ブレンド）にだけ足す
    }
    return float4(rgb, alphaBlend ? a : 0.0);
#endif   // VFX_COVERAGE
#endif   // VFX_VELOCITY
}
