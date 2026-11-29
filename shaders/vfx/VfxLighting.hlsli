// VfxLighting.hlsli - VFX の半透明ライティングの窓口（W2-C1 / RQ-C14。契約は EXEC_W2 §2.7.1、K9）。
//   * C1 では「形」と「仮の実装」だけを置く。仮の実装は今の仮置き（VfxSystem.cpp の灰色のスカラーの環境光 0.3、太陽の可視度 1、
//     局所光なし、フォグなし）と同じ値を返す＝誰が呼んでも絵は変わらない。
//   * 中身（TLV = Translucency Lighting Volume の A / B / C とフォグの積分を読む実装）は C10（VFX-05）が、この関数の中だけを書き換えて入れる。
//     ★関数の形（構造体の欄・引数の並び）は BD との契約。変えないこと（変えるのは W3 の IF だけ）。
//   * ★既存の VfxDraw.hlsl / VfxSpriteDraw.hlsl はこのファイルを include しない（DrawCB が 36 DWORD で、tlv の添字を積むと .cso の DXIL と RS が変わるため）。
//     呼ぶのは D2 の新しい VfxDrawCommon.hlsli の ShadeParticle() の #if VFX_TLV の区画だけ（定義するのは新しい VfxSortedDraw.hlsl だけ）。
//   * SRV の添字（tlvSrv）と gridParams は、C の VfxLightingVolumePass が StageCtx::tlv（TranslucencyLightingView）へ置き、
//     BD の VFX の描画が D2 のインスタンスの表（StructuredBuffer）で渡す。valid=false のフレームは BD が仮の値（このファイルの仮の実装と同じ）で描く。
#ifndef UNO_VFX_LIGHTING_HLSLI
#define UNO_VFX_LIGHTING_HLSLI

// 仮の実装の環境光（灰色のスカラー）。呼び出し側が #define で上書きしてよい（フレーム定数の ambientStrength * iblIntensity に合わせるなど）。
#ifndef VFX_LIGHTING_FALLBACK_AMBIENT
#define VFX_LIGHTING_FALLBACK_AMBIENT 0.3f
#endif

struct VfxLightingIn
{
    float3 worldPos;    // 粒子の中心（ワールド）
    float  viewZ;       // 視点からの深度（view 空間の z）
    float2 screenUv;    // 画面上の uv（0..1）
};

struct VfxLightingOut
{
    float3 ambient;             // 環境光（拡散。L0）
    float  sunVisibility;       // 太陽の可視度（0..1。影の中なら 0）
    float3 localL1[4];          // 局所光の L1 の係数（4 つ。仮の実装は 0）
    float3 fogTransmittance;    // 粒子の位置までのフォグの透過率（1 = 霞なし）
    float3 fogInscatter;        // 粒子の位置までのフォグの散乱光（加算。0 = 霞なし）
};

// tlvSrv: x = A, y = B, z = C, w = フォグの積分（ResourceDescriptorHeap の添字）。gridParams: ボリュームの原点と間隔（VFX-05 が決める）。
// 仮の実装は引数を読まない（tlv が無い / valid=false のフレームと同じ値）。
VfxLightingOut VfxLightingSample(VfxLightingIn i, uint4 tlvSrv, float4 gridParams)
{
    VfxLightingOut o;
    o.ambient          = float3(VFX_LIGHTING_FALLBACK_AMBIENT, VFX_LIGHTING_FALLBACK_AMBIENT, VFX_LIGHTING_FALLBACK_AMBIENT);
    o.sunVisibility    = 1.0f;
    o.localL1[0]       = float3(0, 0, 0);
    o.localL1[1]       = float3(0, 0, 0);
    o.localL1[2]       = float3(0, 0, 0);
    o.localL1[3]       = float3(0, 0, 0);
    o.fogTransmittance = float3(1, 1, 1);
    o.fogInscatter     = float3(0, 0, 0);
    return o;
}

#endif // UNO_VFX_LIGHTING_HLSLI
