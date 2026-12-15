#pragma once
// ===========================================================================
// AreaLight（W3-C4 / LS-06）: LTC で評価する面光源（矩形 + バーンドア / 円盤 / チューブ）のコンポーネント。
//   ★ecs/Components.h（135 TU が読む重ヘッダ）には足さない。使う側（AreaLightPacking.h、シリアライザ、Inspector、MCP、Lua）だけが include する。
//   付いていないシーンは従来どおり（ライト列にも何も足さない）＝既存シーンの絵は 1 ビットも変わらない。
//   保存 / 読み込み / 複製 / Undo は scene/ComponentSerializerList.inc の登録（AreaLightSerializer.cpp。JSON のキーは "areaLight"）で載る。
//
//   寸法の意味（AreaLightPacking.h の LightGPU の欄と 1 対 1）:
//     rect : width × height（m）。GPU へは半幅・半高で送る。
//     disk : 直径 = width（height は無視）。GPU へは半径。
//     tube : 長さ = width、半径 = height / 2。GPU へは半長と半径。
//   向き: 灯の放射の法線 = Transform の +Z（ワールド）、width の軸 = +X、height の軸 = +Y。
//   intensity は輝度（放射輝度の倍率。物理ライティング単位では nit、従来の単位ではエンジンの輝度の倍率）。面積は形状係数が持つ。
// ===========================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/Types.h"
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

enum class AreaLightShape : u8 { Rect = 0, Disk = 1, Tube = 2 };

struct AreaLight
{
    AreaLightShape    shape = AreaLightShape::Rect;
    DirectX::XMFLOAT3 color = {1.0f, 1.0f, 1.0f};
    f32  intensity          = 4.0f;    // 輝度の倍率。0 以上
    f32  width              = 1.0f;    // m（rect の幅 / disk の直径 / tube の長さ）
    f32  height             = 1.0f;    // m（rect の高さ / tube の直径。disk は無視）
    f32  barnDoorAngleDeg   = 88.0f;   // 0..90。板が面の法線から外へ開く角（90 = 面と同じ平面 = 絞らない）
    f32  barnDoorLength     = 0.0f;    // m。0 = バーンドア無し（rect だけが使う）
    bool twoSided           = false;   // W3 は保存だけ（裏面の評価は W4。裏側は光らない）
    bool castShadows        = false;   // true なら中心から半角 60° のスポットの影（4 枠は SpotLight と共有）
    bool visibleInReflections = true;  // PT の発光三角形をカメラから見せるか（ラスタでは形は描かない）
    f32  rangeOverride      = 0.0f;    // 0 = 自動（輝度と面積から出す）。> 0 なら影響半径をこの値にする（m）

    static constexpr f32 kMinSize = 0.01f;
    static constexpr f32 kMaxSize = 100.0f;
    static constexpr f32 kMaxIntensity = 100000.0f;
    static constexpr f32 kMaxBarnLength = 20.0f;

    // 範囲へ丸めた値（NaN は既定へ）。GPU へ送る前と保存の読み込みで使う。
    static f32 Clean(f32 v, f32 lo, f32 hi, f32 fallback)
    {
        return (v == v) ? std::clamp(v, lo, hi) : fallback;
    }
    f32 Width()  const { return Clean(width,  kMinSize, kMaxSize, 1.0f); }
    f32 Height() const { return Clean(height, kMinSize, kMaxSize, 1.0f); }
    f32 Intensity() const { return Clean(intensity, 0.0f, kMaxIntensity, 0.0f); }
    f32 BarnAngleDeg() const { return Clean(barnDoorAngleDeg, 0.0f, 90.0f, 88.0f); }
    f32 BarnLength() const { return Clean(barnDoorLength, 0.0f, kMaxBarnLength, 0.0f); }

    // 発光面の面積 [m^2]。rect = w*h、disk = pi r^2、tube = 2 pi r len（側面）。
    f32 Area() const
    {
        constexpr f32 kPi = 3.14159265358979f;
        switch (shape)
        {
        case AreaLightShape::Disk: { const f32 r = 0.5f * Width(); return kPi * r * r; }
        case AreaLightShape::Tube: { const f32 r = 0.5f * Height(); return 2.0f * kPi * r * Width(); }
        default:                   return Width() * Height();
        }
    }
};

inline const char* AreaLightShapeName(AreaLightShape s)
{
    switch (s) { case AreaLightShape::Disk: return "disk"; case AreaLightShape::Tube: return "tube"; default: return "rect"; }
}

// 文字列から形状へ。"rect" / "rectangle" / "disk" / "disc" / "tube" / "line"（大文字小文字は区別しない）。不明なら false。
inline bool ParseAreaLightShape(const char* s, AreaLightShape& out)
{
    if (!s) return false;
    std::string t(s);
    for (char& c : t) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (t == "rect" || t == "rectangle") { out = AreaLightShape::Rect; return true; }
    if (t == "disk" || t == "disc")      { out = AreaLightShape::Disk; return true; }
    if (t == "tube" || t == "line")      { out = AreaLightShape::Tube; return true; }
    return false;
}

} // namespace dx12e
