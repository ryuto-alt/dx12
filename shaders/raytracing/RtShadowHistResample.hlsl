// RtShadowHistResample.hlsl — 動的解像度（DRS）で内部解像度の段階が変わった直後に、RT 影の履歴を今の大きさへ写す。
//
// RtShadowTemporal は履歴を画素番号（Load）で読むので、大きさの違う履歴をそのまま渡すと位置がずれる。
// 履歴の中身は (平均, 2 次モーメント, 履歴の長さ n, ビュー Z)。ビュー Z と n は混ぜると意味が壊れるため、双線形にせず最近傍で写す。
#include "RtCommon.hlsli"

Texture2D<float4> gShHist : register(t7);   // 旧い大きさの履歴

float4 PSMain(FSQuadVSOut i) : SV_TARGET
{
    uint w, h;
    gShHist.GetDimensions(w, h);
    const float2 uv = i.pos.xy / max(gRtSize, 1.0);
    const int2   px = clamp(int2(uv * float2(w, h)), int2(0, 0), int2(w, h) - 1);
    return gShHist.Load(int3(px, 0));
}
