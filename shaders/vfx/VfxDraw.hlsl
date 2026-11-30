// VfxDraw.hlsl - UnoFX の描画（W1-BD4）。スプライト（カメラ向きの四角形。flipbook は BD7 で足す）。
//   頂点バッファ無し: SV_VertexID で四角形、SV_InstanceID でリング内の slot を引く。死んだ粒子は画面外へ出す。
//   出力は premultiplied（additive は alpha 0、alpha ブレンドは alpha > 0）。PSO は ONE / INV_SRC_ALPHA 1 本。
//   深度は SM 6.6 の ResourceDescriptorHeap[] で引く（無いビューではダミー SRV を渡し、uP.w = 0 で読まない）。
//   ハードウェアの深度テストは lane C の DSV 口待ち。それまでは実深度があれば PS で奥の断片を捨てる（softDistance=0 でも貫通しない）。
// ルートシグネチャ: b0 = DrawCB（36 DWORD）, t0 = gPool（root SRV, VS）
#define UNO_VFX_NO_OPS
#include "VfxCommon.hlsli"

cbuffer DrawCB : register(b0)
{
    float4x4 viewProj;   // 転置済み（mul(rowvec, M)）
    float4   camRight;
    float4   camUp;
    float4   params;     // x = intensity, y = softDistance, z = fade（0 none, 1 linear, 2 quad, 3 inout）, w = stretch
    float4   params2;    // x = projA, y = projB, z = nearFade の開始 m, w = nearFade の長さ m（W2-D1。以前の 1/W, 1/H は未使用だった）
    uint4    uP;         // x = base, y = 深度 SRV 番号, z = bit0: 0（additive）/ 1（alpha）, bit1: 正射, bit2..3: softMode（0 linear, 1 contrast, 2 sphere）,
                         // w = bit0: 実深度あり（手前にあるシーンの面より奥の断片を捨てる）, 上位 16bit: softContrast（half）
};

StructuredBuffer<GPart> gPool : register(t0);

struct VSOut
{
    float4 pos   : SV_POSITION;
    float4 color : COLOR0;     // premultiplied 前の rgb と alpha（PS で掛ける）
    float2 uv    : TEXCOORD0;
    float  viewZ : TEXCOORD1;
    nointerpolation float sizeW : TEXCOORD2;   // 四角形の半寸法（m。sphere モード用）
};

static const float2 kCorners[6] = {
    float2(-1, -1), float2(1, -1), float2(1, 1),
    float2(-1, -1), float2(1,  1), float2(-1, 1)
};

float FadeCurve(float t, uint mode)
{
    if (mode == 1) return 1.0 - t;
    if (mode == 2) return (1.0 - t) * (1.0 - t);
    if (mode == 3) return smoothstep(0.0, 0.1, t) * (1.0 - t);
    return 1.0;
}

VSOut VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    GPart p = gPool[uP.x + iid];
    VSOut o;
    if (p.life <= 0.0 || p.age >= p.life)
    {
        o.pos = float4(2.0, 2.0, 2.0, 1.0);   // クリップ外（四角形ごと捨てる）
        o.color = 0; o.uv = 0; o.viewZ = 0; o.sizeW = 0;
        return o;
    }
    float2 c = kCorners[vid];
    float t = saturate(p.age / p.life);
    float2 sz = UnpackHalf2(p.size);
    float size = lerp(sz.x, sz.y, t);
    float4 col = lerp(UnpackColor(p.c0a, p.c0b), UnpackColor(p.c1a, p.c1b), t);
    float2 rot = UnpackHalf2(p.rot);

    float3 right = camRight.xyz, up = camUp.xyz;
    float2 q = c;
    if (params.w > 0.0 && dot(p.vel, p.vel) > 1e-4)
    {
        // 速度方向へ伸ばす（火花）
        float3 vd = normalize(p.vel);
        // 幅の軸 = vd × 視線（camRight との外積だと真上へ昇る火花などが真横から見る向きになり消える）
        float3 towardCam = -cross(camRight.xyz, camUp.xyz);
        float3 axisX = cross(vd, towardCam);
        if (dot(axisX, axisX) < 1e-5) axisX = camRight.xyz;   // 速度がほぼ視線方向
        axisX = normalize(axisX);
        float stretch = 1.0 + params.w * min(length(p.vel), 30.0) * 0.06;
        right = axisX * 0.55; up = vd * stretch;
    }
    else
    {
        float s = sin(rot.x), cs = cos(rot.x);
        q = float2(c.x * cs - c.y * s, c.x * s + c.y * cs);
    }
    float3 wp = p.pos + right * (q.x * size) + up * (q.y * size);
    o.pos = mul(float4(wp, 1.0), viewProj);
    o.color = float4(col.rgb * params.x, col.a * FadeCurve(t, (uint)(params.z + 0.5)));
    o.uv = c;
    o.viewZ = o.pos.w;
    o.sizeW = size;
    return o;
}

// W2-D1: ソートの前段のソフトパーティクルの式（D2 で VfxDrawCommon.hlsli へ移す）。x = 深度の差 / softDistance（0..1）
float SoftContrast(float x, float p)
{
    const float m = x > 0.5 ? 1.0 - x : x;
    const float f = 0.5 * pow(saturate(2.0 * m), p);   // Lorach の contrast 関数（x < 0.5 側を、x > 0.5 へ鏡映）
    return x > 0.5 ? 1.0 - f : f;
}
// sphere: 粒子を半径 r（四角形の半寸法）の球とみなす。c = 四角形の中心からの正規化した位置（|c| < 1）。zc = 四角形の線形深度、zs = 面の線形深度
float SoftSphere(float r, float2 c, float zc, float zs, float nearZ)
{
    const float d2 = dot(c, c);
    const float T = 2.0 * r * sqrt(max(0.0, 1.0 - d2));
    if (T <= 1e-6) return 1.0;
    const float vis = clamp(min(zs, zc + 0.5 * T) - max(nearZ, zc - 0.5 * T), 0.0, T);
    return vis / T;
}

float4 PSMain(VSOut i) : SV_Target
{
    float r2 = dot(i.uv, i.uv);
    if (r2 >= 1.0) discard;
    float shape = (1.0 - r2);
    shape *= shape;
    float a = i.color.a * shape;
    const bool orthoView = (uP.z & 2u) != 0u;
    if (!orthoView) a *= saturate((i.viewZ - params2.z) / max(params2.w, 1e-6));   // nearFade（遠い粒子では厳密に 1.0 倍）
    if ((uP.w & 1u) != 0u && uP.y != 0xFFFFFFFFu)
    {
        Texture2D<float> depth = ResourceDescriptorHeap[uP.y];
        float d = depth.Load(int3(int2(i.pos.xy), 0));
        if (d < 1.0)
        {
            // ハードウェアの深度テストの代わり（PSO は深度なし）: 不透明の面より奥は softDistance が 0 でも描かない。
            // NDC 深度の比較なので透視・正射のどちらでも正しい（標準 Z）
            if (i.pos.z > d) discard;
            const uint softMode = (uP.z >> 2) & 3u;
            if (softMode == 2u)
            {
                // sphere: 粒子の球の見かけの厚み（softDistance は使わない）
                const float A = params2.x, B = params2.y;
                if (abs(A) > 1e-12)
                {
                    const bool ortho = orthoView;
                    const float sceneZ = ortho ? (d - B) / A : (abs(d - A) > 1e-8 ? B / (d - A) : 1e30);
                    const float selfZ  = ortho ? (i.pos.z - B) / A : i.viewZ;
                    a *= SoftSphere(i.sizeW, i.uv, selfZ, sceneZ, -B / A);
                }
            }
            else if (params.y > 0.0)
            {
                // 線形ビュー深度: 透視は d = A + B / z、正射は d = A * z + B（A = proj._33, B = proj._43）
                bool ortho = (uP.z & 2u) != 0u;
                float den = d - params2.x;
                if (ortho)
                {
                    if (abs(params2.x) > 1e-12)
                    {
                        float sceneZ = (d - params2.y) / params2.x;
                        float selfZ  = (i.pos.z - params2.y) / params2.x;
                        const float x = saturate((sceneZ - selfZ) / params.y);
                        a *= softMode == 1u ? SoftContrast(x, f16tof32(uP.w >> 16)) : x;
                    }
                }
                else if (abs(den) > 1e-8)
                {
                    float sceneZ = params2.y / den;
                    const float x = saturate((sceneZ - i.viewZ) / params.y);
                    a *= softMode == 1u ? SoftContrast(x, f16tof32(uP.w >> 16)) : x;
                }
            }
        }
    }
    float3 rgb = i.color.rgb * a;
    return float4(rgb, (uP.z & 1u) == 0u ? 0.0 : a);
}
