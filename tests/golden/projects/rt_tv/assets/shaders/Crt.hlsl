// ブラウン管テレビ: albedo に貼った "rt:<name>"（別カメラの絵）へ、樽型歪み・走査線・周辺減光・電源の入り切りを掛ける。
// MeshRenderer の Shader 欄に割り当てる（albedo のテクスチャ上書きに "rt:tv" を貼ること。t0 がその絵になる）。
Texture2D    g_albedo  : register(t0);   // ← rt:<name>（線形の色。ガンマ済みの絵を sRGB として読むので、ここで線形になっている）
SamplerState g_sampler : register(s0);

cbuffer PerObjectConstants : register(b0)
{
    float4x4 mvp;
    float4x4 model;
    float  _Power;      // @range(0,1)    電源。0 = 消灯（黒） / 1 = 点灯（= effectValue のスロット。Lua: scene:setMeshEffect(e, v)）
    float  _Scan;       // @range(0,1)    走査線の濃さ（= shaderParamsB.x。シーン JSON の "shaderParamsB": [Scan, Curve, Bright]）
    float  _Curve;      // @range(0,0.3)  画面の丸み（樽型歪み）
    float  _Bright;     // @range(0,4)    明るさ（HDR。ブルームを使うなら 1 超え）
    float4 _reserved;   // 未使用（Inspector に出ない）
};

cbuffer PerFrameConstants : register(b1)
{
    float4x4 view;
    float4x4 proj;
    float3   lightDir;   float time;
    float3   lightColor; float ambientStrength;
};

struct VSInput
{
    float3 position    : POSITION;
    float3 normal      : NORMAL;
    float4 color       : COLOR;
    float2 texCoord    : TEXCOORD0;
    float4 tangent     : TANGENT;
    uint4  boneIndices : BLENDINDICES;
    float4 boneWeights : BLENDWEIGHT;
};

struct PSInput
{
    float4 positionSV : SV_POSITION;
    float3 worldNormal : NORMAL;
    float4 color       : COLOR;
    float2 texCoord    : TEXCOORD0;
};

PSInput VSMain(VSInput input)
{
    PSInput o;
    o.positionSV  = mul(float4(input.position, 1.0f), mvp);
    o.worldNormal = normalize(mul(input.normal, (float3x3)model));
    o.color       = input.color;
    o.texCoord    = input.texCoord;
    return o;
}

float4 PSMain(PSInput input) : SV_TARGET
{
    // 樽型歪み: 中心から離れるほど外側を読む
    float2 p = input.texCoord * 2.0 - 1.0;
    p *= 1.0 + _Curve * dot(p, p);
    float2 uv = p * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
        return float4(0, 0, 0, 1);                       // 画面の外は黒い縁

    // 色ずれ（R と B を少しだけ横へずらす）
    float3 c;
    c.r = g_albedo.Sample(g_sampler, uv + float2( 0.0015, 0)).r;
    c.g = g_albedo.Sample(g_sampler, uv).g;
    c.b = g_albedo.Sample(g_sampler, uv - float2( 0.0015, 0)).b;

    // 走査線（縦 240 本）とゆっくり流れる明暗の帯
    float scan = 0.5 + 0.5 * sin(uv.y * 240.0 * 6.2831853);
    c *= 1.0 - _Scan * 0.55 * scan;
    c *= 1.0 + 0.04 * sin(uv.y * 6.0 - time * 2.0);

    // 周辺減光
    c *= saturate(1.2 - dot(p, p) * 0.45);

    // 電源: 縦に潰れて 1 本の線になって消える（ブラウン管の消え方）
    float h = lerp(0.004, 1.0, smoothstep(0.0, 0.6, _Power));
    float onScreen = step(abs(p.y), h);
    c *= onScreen * smoothstep(0.0, 0.15, _Power) * _Bright;

    return float4(c, 1.0);
}
