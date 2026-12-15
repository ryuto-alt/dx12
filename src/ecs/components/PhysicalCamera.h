#pragma once
// ===========================================================================
// PhysicalCameraComponent（W3-B0 / B6 PI-04）: カメラの物理量（センサ・焦点距離・F 値・シャッター・ISO）を持つコンポーネント。
//   ★ecs/Components.h（135 TU が読む重ヘッダ）には足さない（R4）。CameraComponent にも欄を足さない。
//   このヘッダを直接 include する TU だけが使う。保存は scene/PhysicalCameraSerializer.cpp（JSON のキーは "physicalCamera"）。
//   enabled=false（既定）と、コンポーネントが無いシーンは、描画も保存のバイト列も従来と同じ。
//   羽根・曲率・回転・アナモルフィックは W4 の PI-06 が使う（W3 では保存するだけ）。
// ===========================================================================
#include <cstddef>
#include <cstdint>

#include "core/Types.h"

namespace dx12e
{

struct PhysicalCameraComponent
{
    bool  enabled = false;
    float sensorW = 36.0f, sensorH = 24.0f;   // [mm]（35mm 判）
    float focalMm = 50.0f;
    float fStop   = 4.0f;
    float shutterS = 1.0f / 60.0f;            // [秒]
    float iso     = 100.0f;
    int   blades  = 7;
    float bladeCurvature = 0.5f, bladeRotationDeg = 0.0f, anamorphic = 1.0f;
    float focusDist = 8.0f;                   // [m]（ビュー距離）
    u64   focusEntityGuid = 0;                // 0 = focusDist を使う
    bool  driveExposure = true, driveDof = true, driveMotionBlur = true;
};

// シーケンサーのトラック用の表（名前・構造体内のバイトオフセット・範囲。A4 のトラックが使う）。
// すべて float のフィールド。
struct PhysicalCameraProp
{
    const char* name;
    std::size_t offset;
    float       lo, hi;
};

inline constexpr PhysicalCameraProp kPhysicalCameraProps[] = {
    { "sensorW",   offsetof(PhysicalCameraComponent, sensorW),   1.0f, 100.0f },
    { "sensorH",   offsetof(PhysicalCameraComponent, sensorH),   1.0f, 100.0f },
    { "focalMm",   offsetof(PhysicalCameraComponent, focalMm),   4.0f, 1200.0f },
    { "fStop",     offsetof(PhysicalCameraComponent, fStop),     0.7f, 64.0f },
    { "shutterS",  offsetof(PhysicalCameraComponent, shutterS),  1.0f / 32000.0f, 30.0f },
    { "iso",       offsetof(PhysicalCameraComponent, iso),       6.0f, 409600.0f },
    { "focusDist", offsetof(PhysicalCameraComponent, focusDist), 0.05f, 100000.0f },
};
inline constexpr std::size_t kPhysicalCameraPropCount = sizeof(kPhysicalCameraProps) / sizeof(kPhysicalCameraProps[0]);

} // namespace dx12e
