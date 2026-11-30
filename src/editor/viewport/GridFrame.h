#pragma once
// ===========================================================================
// 床グリッドの「このフレーム描くか・何で描くか」（W2-A5）。AppAccess::EditorGridFrame が Application の状態から詰め、
// EditorGridFeature が読む。依存の無い小さな構造体（AppAccess.h から include してよい）。
// ===========================================================================
namespace dx12e::editorgrid
{

struct GridFrameInputs
{
    bool  draw = false;            // このフレーム、後段のグリッドを描くか
    float planeY = 0.0f;           // GridPlane の高さ（既定 0）
    float opacity = 1.0f;          // 濃さ
    bool  maskOnly = false;        // デバッグ出力: ビューポートを黒で塗り、グリッドの被覆だけを白で描く（露出・DoF に依らないことの検査用）
    float minorSpacing = 0.5f;     // 細線の間隔（snapLinked ならスナップを丸めた値）
    float hairPx = 1.0f;           // 細線の幅（theme::HairPx）
    float accentPx = 2.0f;         // 主線・原点線の幅（theme::AccentPx）
    float colMinor[4]{}, colMajor[4]{}, colAxisX[4]{}, colAxisZ[4]{};   // rgb = sRGB（ストレート）, a = 不透明度
};

} // namespace dx12e::editorgrid
