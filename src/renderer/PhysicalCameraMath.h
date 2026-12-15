#pragma once
// ===========================================================================
// PhysicalCameraMath — 物理カメラ（W3-B6）の純関数。ヘッダオンリー・標準ライブラリのみ。
//   ・EV100 = log2(N^2 / t) - log2(ISO / 100)（N = F 値、t = シャッター秒）
//   ・垂直画角 = 2 atan(センサ高 / (2 f))
//   ・錯乱円（薄レンズ。DofPass の物理モードと同じ式）
//   ・シャッター角 / モーションブラー強度
// tests/physical_camera_test.cpp が検証する。
// ===========================================================================
#include <algorithm>
#include <cmath>

namespace dx12e::pcam
{

inline constexpr double kPi = 3.14159265358979323846;

inline double Ev100(double fStop, double shutterS, double iso)
{
    return std::log2((fStop * fStop) / shutterS) - std::log2(iso / 100.0);
}

// 垂直画角 [ラジアン]
inline double VFovRad(double sensorHMm, double focalMm) { return 2.0 * std::atan(sensorHMm / (2.0 * focalMm)); }
// 垂直画角 [ラジアン] → 焦点距離 [mm]
inline double FocalMmFromVFov(double sensorHMm, double vfovRad) { return sensorHMm / (2.0 * std::tan(vfovRad * 0.5)); }

// 薄レンズの錯乱円の直径 [m]。z = 被写体までの距離、zf = 合焦距離（どちらも m）、f = 焦点距離 [m]、n = F 値。
// DofPass.cpp の物理モード（CoC = |z - zf| / z * f^2 / (N * (zf - f))）と同じ。
inline double CocMeters(double z, double zf, double fM, double n)
{
    const double denom = (std::max)(zf - fM, 1e-4);
    return std::fabs(z - zf) / (std::max)(z, 1e-6) * (fM * fM) / ((std::max)(n, 0.05) * denom);
}

// シャッター角 [度] = シャッター秒 × fps × 360（1/48 秒 @24fps = 180 度）
inline double ShutterAngleDeg(double shutterS, double fps) { return shutterS * fps * 360.0; }
// モーションブラーの強度（速度に乗算するシャッター係数。180 度 = 0.5）
inline double MotionBlurStrength(double shutterS, double fps) { return shutterS * fps; }

} // namespace dx12e::pcam
