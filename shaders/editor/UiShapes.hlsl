// UiShapes.hlsl - UI v2 の形の層（SDF 図形のインスタンス描画）。
//
// ImGui の ImDrawList のコールバックから、1 バッチ（連続する図形）を 1 回の DrawInstanced（4 頂点の三角ストリップ × 図形の数）で描く。
// 図形は StructuredBuffer<Shape>（ルート SRV。ヒープ不要）。座標は ImGui の物理 px。アンチエイリアスは距離の解析式（1px の幅）。
// ガウスぼかし・テクスチャ・グラデーションは使わない。
//
// 式の対応表（C++ の参照実装 src/gui/uiv2/UiShapeMath.h と 1 対 1。片方だけ直さない）:
//   RoundRect       <-> sdf::RoundRect          Coverage         <-> sdf::Coverage
//   StrokeDistance  <-> sdf::StrokeDistance     ShadowFalloff    <-> sdf::ShadowFalloff
//   InnerFalloff    <-> sdf::InnerShadowFalloff TopHighlight     <-> sdf::TopHighlight (PS の kind 4)
//   SegmentSdf      <-> sdf::Segment            ArcSdf           <-> sdf::Arc
// Shape の並びは src/gui/uiv2/UiShapes.h の Shape（80B）と一致させること。

cbuffer Frame : register(b0)
{
    float4 view;           // xy = 表示の左上（ImDrawData::DisplayPos）, zw = 2 / 表示サイズ
    uint   baseInstance;   // このバッチの先頭の図形番号
    uint3  padc;
};

struct Shape
{
    float4 rect;
    float4 radii;
    float4 color;
    float4 prm;
    uint4  kindpad;        // x = kind
};
StructuredBuffer<Shape> g_shapes : register(t0);

static const float kTwoPi = 6.28318530717959;

struct VSOut
{
    float4 pos : SV_POSITION;
    float2 wp  : TEXCOORD0;
    nointerpolation uint id : TEXCOORD1;
};

float4 Bounds(Shape s)
{
    const uint kind = s.kindpad.x;
    if (kind == 2u)   // 影: 元の図形 + オフセット、ぼかし・広がりぶん外へ
    {
        const float m = s.prm.w + s.prm.x + 2.0;
        const float2 off = float2(s.prm.y, s.prm.z);
        return float4(s.rect.xy + off - m, s.rect.zw + off + m);
    }
    if (kind == 5u)   // 線分
    {
        const float m = 0.5 * s.prm.x + 2.0;
        return float4(min(s.rect.xy, s.rect.zw) - m, max(s.rect.xy, s.rect.zw) + m);
    }
    if (kind == 6u)   // 円弧
    {
        const float m = s.rect.z + 0.5 * s.prm.x + 2.0;
        return float4(s.rect.xy - m, s.rect.xy + m);
    }
    const float m = (kind == 1u) ? (s.prm.x + 2.0) : 2.0;   // 縁は外側へ太さぶん
    return float4(s.rect.xy - m, s.rect.zw + m);
}

VSOut VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    const uint id = baseInstance + iid;
    const Shape s = g_shapes[id];
    const float4 bb = Bounds(s);
    const float2 corner = float2(vid & 1u, vid >> 1u);
    const float2 wp = lerp(bb.xy, bb.zw, corner);
    VSOut o;
    o.pos = float4((wp.x - view.x) * view.z - 1.0, 1.0 - (wp.y - view.y) * view.w, 0.0, 1.0);
    o.wp = wp;
    o.id = id;
    return o;
}

float RoundRect(float2 p, float2 c, float2 half, float4 r)   // r = tl, tr, br, bl
{
    const float maxR = min(half.x, half.y);
    const float4 rr4 = min(r, maxR);
    const float2 q0 = p - c;
    const float rr = (q0.x > 0.0) ? ((q0.y > 0.0) ? rr4.z : rr4.y) : ((q0.y > 0.0) ? rr4.w : rr4.x);
    const float2 q = abs(q0) - half + rr;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rr;
}

float Coverage(float d) { return saturate(0.5 - d); }

float StrokeDistance(float d, float thick, int align)
{
    const float center = (align == 0) ? -0.5 * thick : ((align == 2) ? 0.5 * thick : 0.0);
    return abs(d - center) - 0.5 * thick;
}

float ShadowFalloff(float d, float blur)
{
    if (blur <= 1e-4) return d <= 0.0 ? 1.0 : 0.0;
    return 1.0 - smoothstep(-blur, blur, d);
}

float InnerFalloff(float sShifted, float blur)
{
    if (blur <= 1e-4) return sShifted >= 0.0 ? 1.0 : 0.0;
    return smoothstep(-blur, blur, sShifted);
}

float SegmentSdf(float2 p, float2 a, float2 b, float halfW, bool roundCap)
{
    const float2 ba = b - a;
    const float len2 = dot(ba, ba);
    if (len2 < 1e-12) return length(p - a) - halfW;
    const float2 pa = p - a;
    if (roundCap)
    {
        const float h = saturate(dot(pa, ba) / len2);
        return length(pa - ba * h) - halfW;
    }
    const float len = sqrt(len2);
    const float2 dir = ba / len;
    const float along = dot(pa, dir);
    const float perp = -pa.x * dir.y + pa.y * dir.x;
    const float dx = abs(along - 0.5 * len) - 0.5 * len;
    const float dy = abs(perp) - halfW;
    return min(max(dx, dy), 0.0) + length(max(float2(dx, dy), 0.0));
}

float ArcSdf(float2 p, float2 c, float r, float a0, float a1, float halfW, bool roundCap)
{
    const float2 q = p - c;
    const float len = length(q);
    const float sweep = clamp(a1 - a0, 0.0, kTwoPi);
    const float dRing = abs(len - r) - halfW;
    if (sweep >= kTwoPi - 1e-4) return dRing;
    float th = atan2(q.y, q.x) - a0;
    th = th - kTwoPi * floor(th / kTwoPi);
    if (th <= sweep) return dRing;
    const float toEnd = th - sweep;
    const float toStart = kTwoPi - th;
    const bool useEnd = toEnd < toStart;
    const float ae = useEnd ? a1 : a0;
    const float2 e = c + r * float2(cos(ae), sin(ae));
    if (roundCap) return length(p - e) - halfW;
    const float2 tangent = float2(-sin(ae), cos(ae));
    const float2 outward = useEnd ? tangent : -tangent;
    return max(dRing, dot(p - e, outward));
}

float4 PSMain(VSOut i) : SV_Target
{
    const Shape s = g_shapes[i.id];
    const float2 p = i.wp;
    const uint kind = s.kindpad.x;
    float a = 0.0;

    if (kind <= 4u)
    {
        const float2 c = 0.5 * (s.rect.xy + s.rect.zw);
        const float2 h = 0.5 * (s.rect.zw - s.rect.xy);
        if (kind == 0u)
        {
            a = Coverage(RoundRect(p, c, h, s.radii));
        }
        else if (kind == 1u)
        {
            a = Coverage(StrokeDistance(RoundRect(p, c, h, s.radii), s.prm.x, (int)(s.prm.y + 0.5)));
        }
        else if (kind == 2u)
        {
            const float2 off = float2(s.prm.y, s.prm.z);
            const float sp = s.prm.w;
            const float d = RoundRect(p, c + off, h + sp, max(s.radii + sp, 0.0));
            const float dCaster = RoundRect(p, c, h, s.radii);
            a = ShadowFalloff(d, s.prm.x) * (1.0 - Coverage(dCaster));   // 影の元の図形の中には落とさない（box-shadow と同じ）
        }
        else if (kind == 3u)
        {
            const float2 off = float2(s.prm.y, s.prm.z);
            const float dIn = RoundRect(p, c, h, s.radii);
            const float dShifted = RoundRect(p, c + off, h, s.radii);
            a = Coverage(dIn) * InnerFalloff(dShifted, s.prm.x);
        }
        else
        {
            const float d0 = RoundRect(p, c, h, s.radii);
            const float d1 = RoundRect(p - float2(0.0, s.prm.x), c, h, s.radii);
            a = saturate(Coverage(d0) - Coverage(d1));
        }
    }
    else if (kind == 5u)
    {
        a = Coverage(SegmentSdf(p, s.rect.xy, s.rect.zw, 0.5 * s.prm.x, s.prm.y < 0.5));
    }
    else
    {
        a = Coverage(ArcSdf(p, s.rect.xy, s.rect.z, s.radii.x, s.radii.y, 0.5 * s.prm.x, s.prm.y < 0.5));
    }

    const float alpha = s.color.a * a;
    return float4(s.color.rgb * alpha, alpha);   // 乗算済みアルファ（ONE, INV_SRC_ALPHA）
}
