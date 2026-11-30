// EditorLines.hlsl - ビューポートの補助線（W2-A6 / RM-W2B2）。範囲の円・錐台・垂線・矢印を、幅のある AA の線で描く。
//
// 1 インスタンス = 線分 1 本（ワールド座標の 2 点）。VS で画面空間の四角形に膨らませ、PS で中心線までの距離から被覆を出す（1.35 / 2 px × DPI）。
// 破線は両端の累積の長さ s0 / s1 を持たせ、frac(s / period) < duty で描く（period = 0 なら実線）。深度は読まない（補助線は隠れない）。
// 合成は乗算済みアルファ（ONE, INV_SRC_ALPHA）。定数は IconSdf.hlsl と同じ CB（並びは EditorIconsDraw.cpp の IconCB）。

cbuffer VpCB : register(b0)
{
    row_major float4x4 viewProj;
    float4 camPos;
    float4 camFwd;
    float4 vpRect;       // left, top, w, h
    float4 depthInfo;
    float4 params;
    float4 sizes;
    float4 sdf;
    float4 sdf2;
    float4 colHalo;
    float4 colRing;
    float4 colHover;
    float4 farInfo;
};

struct VSIn
{
    float3 p0     : POSITION0;
    float  s0     : TEXCOORD0;
    float3 p1     : POSITION1;
    float  s1     : TEXCOORD1;
    float4 color  : COLOR;      // R8G8B8A8_UNORM
    float  width  : TEXCOORD2;  // px（DPI 込み）
    float  period : TEXCOORD3;  // m。0 = 実線
    float  duty   : TEXCOORD4;
    uint   id     : SV_VertexID;
};

struct VSOut
{
    float4 pos : SV_POSITION;
    noperspective float  side : TEXCOORD0;       // 中心線からの符号つき距離（px）
    float                s    : TEXCOORD1;       // 累積の長さ（m。遠近補正）
    nointerpolation float4 color : COLOR;
    nointerpolation float3 info  : TEXCOORD2;    // x = 半幅 px, y = period, z = duty
};

VSOut VSMain(VSIn v)
{
    VSOut o;
    o.side = 0; o.s = 0; o.color = v.color; o.info = float3(0, 0, 0);
    o.pos = float4(2.0, 2.0, 2.0, 1.0);

    float4 c0 = mul(float4(v.p0, 1.0), viewProj);
    float4 c1 = mul(float4(v.p1, 1.0), viewProj);
    float s0 = v.s0, s1 = v.s1;
    if (c0.z < 0.0 && c1.z < 0.0) return o;
    if (c0.z < 0.0) { const float t = c0.z / (c0.z - c1.z); c0 = lerp(c0, c1, t); s0 = lerp(s0, s1, t); }
    if (c1.z < 0.0) { const float t = c1.z / (c1.z - c0.z); c1 = lerp(c1, c0, t); s1 = lerp(s1, s0, t); }
    if (c0.w <= 1e-5 || c1.w <= 1e-5) return o;

    const float2 hvp = vpRect.zw * 0.5;
    const float2 a = c0.xy / c0.w * hvp;           // px（y 上向き）
    const float2 b = c1.xy / c1.w * hvp;
    float2 d = b - a;
    const float len = length(d);
    d = len > 1e-4 ? d / len : float2(1.0, 0.0);
    const float2 n = float2(-d.y, d.x);

    const float halfW = 0.5 * v.width;
    const float ext = halfW + 1.0;                   // AA の余白
    const bool endB = (v.id & 1) != 0;
    const float side = (v.id & 2) ? 1.0 : -1.0;
    const float4 cc = endB ? c1 : c0;
    const float2 pp = (endB ? b : a) + d * (endB ? ext : -ext) + n * side * ext;
    o.pos = float4(pp / hvp * cc.w, cc.z, cc.w);
    o.side = side * ext;
    o.s = endB ? s1 : s0;
    o.info = float3(halfW, v.period, v.duty);
    return o;
}

float4 PSMain(VSOut i) : SV_TARGET
{
    float cov = saturate(i.info.x - abs(i.side) + 0.5);
    if (i.info.y > 0.0)
    {
        const float period = i.info.y;
        const float f = (i.s - floor(i.s / period) * period);     // 周期の中の位置（m）
        const float fw = max(fwidth(i.s), 1e-5);
        const float on = i.info.z * period;
        cov *= saturate((on - f) / fw + 0.5) * saturate(f / fw + 0.5);
    }
    return float4(i.color.rgb, 1.0) * (cov * i.color.a);
}
