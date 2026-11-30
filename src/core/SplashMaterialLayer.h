#pragma once

// ===========================================================================
// 起動画面 Graphite Gauge の質感の上乗せ層「リッチ」（W2 BD-B8 / BA-13）
// ---------------------------------------------------------------------------
// 光らせずにリッチにする: D2D の組み込みエフェクトだけで、(1) 異方性のヘアラインのベゼル（DistantSpecular）、(2) カバーガラス（薄い反射・
// 屈折 0.5px・埃）、(3) 指針の影（Shadow。高いほど半影が広い）、(4) 刻印の法線（DistantDiffuse + DistantSpecular）、(5) 層ごとの視差、(6) HDR の鏡面。
// 色は GG のトークン（t1 の白・groove の影・borderStrong の地金）だけ。黄は足さない。グロー（ぼかして足す光）は使わない。
// 「標準」はこの層を 1 命令も通さない（GaugeRenderer の rich が false のとき、ここは呼ばれない。ゴールデンがビット一致）。
//
// このヘッダの前半は純関数（GPU 不要。単体テスト対象）、後半は D2D の層（SplashMaterialLayer.cpp）。
// エフェクトのグラフは Init と DPI の変更のときだけ作り、毎フレームは数値（方位角・濃さ・ぼかし・位置）を書き換えるだけ。
// ===========================================================================

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

#include "core/SplashControl.h"
#include "core/SplashGaugeMotion.h"
#include "core/SplashGaugeTokens.h"

struct ID2D1DeviceContext;
struct ID2D1Bitmap1;

namespace dx12e::splash::material
{

// ---------------------------------------------------------------- 純関数

// 光の方位角（D2D の DistantSpecular の azimuth。度。画面は y が下向きで、光の向き = (cos, sin)）。
//  ・うなり（hum）の立ち上がりの包絡（108ms〜600ms）に合わせて、A0 から +40 度まで単調に動く。周期的な変調は掛けない（BA-4 の 0.3〜5Hz の明滅の検査に掛からない）。
//  ・ロック以降は、ベゼルの鏡面スイープ（bellT = 1,648〜1,848）に合わせて、さらに +kSweepSwingDeg まで単調に動く。
inline constexpr double kHumStartMs = 108.0;
inline constexpr double kHumEndMs = 600.0;
// 鏡面の強い側は方位角 - 90 度の位置（文字盤の時計回りの角度）に出る。うなりの終わり（ロック）で 315 度（文字盤の左上）、スイープの終わりで 40 度（右上。W1-NB6 のモックの 2,148 と同じ位置）。
// D2D の azimuth は 0〜360 に丸められるので、描くときは 360 で割った余りを渡す（この関数の値は単調に増え続ける）。
inline constexpr double kAzimuthStartDeg = 365.0;
inline constexpr double kHumSwingDeg = 40.0;
inline constexpr double kSweepSwingDeg = 85.0;
inline double HumEnvelope(double timelineMs)   // 0..1 の単調な S 字（smoothstep）
{
    const double u = std::min(std::max((timelineMs - kHumStartMs) / (kHumEndMs - kHumStartMs), 0.0), 1.0);
    return u * u * (3.0 - 2.0 * u);
}
inline double LightAzimuthDeg(double timelineMs, double bellT)
{
    const double sweep = gauge::SweepCentreDeg(std::min(std::max(bellT, 0.0), 1.0)) / 180.0;   // 0..1（単調）
    return kAzimuthStartDeg + kHumSwingDeg * HumEnvelope(timelineMs) + kSweepSwingDeg * sweep;
}

// 層ごとの視差（px。DPI 1.0 / 段階 L の値。描画器が倍率を掛ける）。タイムラインに沿って 1.5px から 0 へ単調に寄せる（ロックで 0）。マウスのカーソルは読まない。
// 4 層 = 背景（方眼）/ 文字盤 / 指針 / ガラス。奥ほど大きく動く。
inline constexpr double kParallaxMaxPx = 1.5;
enum class ParallaxLayer : int { Background = 0, Dial = 1, Hands = 2, Glass = 3 };
inline constexpr double kParallaxDepth[4] = { 1.0, 0.75, 0.5, 0.25 };
inline double ParallaxAmount(double timelineMs)   // 1.5 -> 0（0 からロックまで線形。ロックで 0）
{
    const double lock = calibrate::kLockMs;
    const double u = std::min(std::max(timelineMs / lock, 0.0), 1.0);
    return kParallaxMaxPx * (1.0 - u);
}
inline double ParallaxPx(double timelineMs, ParallaxLayer l) { return ParallaxAmount(timelineMs) * kParallaxDepth[static_cast<int>(l)]; }

// 指針の高さ h（0 = 文字盤に着座 / 1 = 浮いている）。動いている間は 1、ロック（1,628）から 120ms で 0 へ。
inline constexpr double kNeedleSettleMs = 120.0;
inline double NeedleHeight(double timelineMs)
{
    const double u = std::min(std::max((timelineMs - calibrate::kLockMs) / kNeedleSettleMs, 0.0), 1.0);
    return 1.0 - u;
}
// 指針の影: 高さ h に比例して、ぼかしの標準偏差 0.6〜2.0px、ずれ 1〜3px（高い所ほど半影が広い）。
struct ShadowParams
{
    double sigmaPx = 0.6;
    double offsetPx = 1.0;
};
inline ShadowParams NeedleShadow(double h)
{
    const double c = std::min(std::max(h, 0.0), 1.0);
    return ShadowParams{ 0.6 + 1.4 * c, 1.0 + 2.0 * c };
}

// カバーガラスの屈折（文字盤の静的な層を 0.5px ずらして 6% 混ぜる）と反射・埃の濃さの上限。
inline constexpr double kRefractShiftPx = 0.5;
inline constexpr double kRefractMix = 0.06;
inline constexpr double kGlassReflectAlphaMin = 0.04, kGlassReflectAlphaMax = 0.08;   // 反射の帯のピークの許容範囲
inline constexpr double kGlassReflectPeakAlpha = 0.06;
inline constexpr double kDustAlphaMax = 0.03;

// HDR（BD-B3 の FP16 のとき）: 鏡面だけ SDR の白レベルを超えてよい。上限 min(MaxLuminance, 300nit)（scRGB の値では /80）。
// 「それ以外は SDR の白レベルの範囲」は、描画器が 8bit の絵に SDR の白レベルの倍率を掛けて載せる経路（GaugeSurface）が守る。
inline constexpr double kHdrSpecularCapNits = 300.0;
inline double HdrSpecularPeakScRgb(double maxLuminanceNits, double sdrWhiteScale)
{
    const double nits = maxLuminanceNits > 0.0 ? std::min(maxLuminanceNits, kHdrSpecularCapNits) : kHdrSpecularCapNits;
    return std::max(nits / 80.0, sdrWhiteScale);   // SDR の白より暗くはしない
}

// 起動画面の絵の質の名前（MCP / 設定ファイル / コマンドライン / selftest の JSON）。
inline const char* StyleName(SplashStyle s) { return s == SplashStyle::Standard ? "standard" : "rich"; }
inline bool ParseStyleName(const char* name, SplashStyle& out)
{
    if (!name) return false;
    std::string v(name);
    for (auto& c : v) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    if (v == "rich") { out = SplashStyle::Rich; return true; }
    if (v == "standard") { out = SplashStyle::Standard; return true; }
    return false;
}

// 「リッチ」の層が使ってよい色（トークン名）。黄は無い。tests が GaugeColors と突き合わせ、黄の検査（トークン外の色）の許可集合の元になる。
inline constexpr GaugeRgba kRichLightColor = kGaugeColors.t1;          // 鏡面・反射・埃（白の光。色味は t1 のまま）
inline constexpr GaugeRgba kRichShadowColor = kGaugeColors.groove;     // 指針の影・刻印の凹み側・ベゼルの外側の落ち

// ---------------------------------------------------------------- D2D の層

struct MaterialParams
{
    float dcx = 0.f, dcy = 0.f;       // 文字盤の中心（DIP。段階の寸法）
    float k = 1.f;                    // 段階の倍率（1 / 0.8 / 0.6）
    float rBezel = 268.f;             // ベゼルの半径（DIP）
    float sc = 1.f;                   // DIP -> 物理 px（dpi * fit）
    bool engrave = true;              // 刻印の層を使う（目盛りの数字がある段階 L だけ）
    float needleLen = 244.f;          // 指針の長さ（DIP）
    float needleW0 = 4.f, needleW1 = 2.f;   // 根元・先端の幅（DIP。段階の寸法込み）
    float needleRoot = 6.f;           // 根元の位置（ハブの中心から。DIP）
    float hubR = 10.f;                // ハブの半径（DIP）
};

class MaterialLayer
{
public:
    MaterialLayer();
    ~MaterialLayer();
    MaterialLayer(const MaterialLayer&) = delete;
    MaterialLayer& operator=(const MaterialLayer&) = delete;

    // dc = 描画面のデバイスコンテキスト。materialDir = assets/editor/splash/material。素材が読めなくても true（読めた層だけ働く）。
    // 作るのは Init とここ（DPI の変更）だけ。毎フレームは Draw* が数値を書き換える。
    bool Init(ID2D1DeviceContext* dc, const MaterialParams& p, const std::wstring& materialDir);
    void Release();
    bool Ready() const;
    // 焼いた文字盤の静的な層（屈折のエフェクトの入力）。層のビットマップを作り直したら渡し直す。
    void SetDialLayer(ID2D1Bitmap1* dial);
    unsigned GraphBuildCount() const;   // エフェクトのグラフを作った回数（毎フレーム作り直していないことのテスト用）
    const std::string& LastError() const;

    // 以下はすべて BeginDraw ～ EndDraw の中で、変換が Identity のとき（物理 px）に呼ぶ。off = その層の視差（物理 px）。
    // 光の方位角が変わったときだけ（0.5 度刻み）、照明（鏡面・拡散）を半分の解像度のビットマップへ焼く。フレームの BeginDraw の【前】に毎フレーム呼ぶ（同じ値なら何もしない）。
    void PrepareLighting(float azimuthDeg);
    // 文字盤の層（屈折の混ぜ込み込み）: opacity = 文字盤の濃さ
    void DrawDial(float opacity, float offX, float offY);
    // ベゼルの地金と、焼いた鏡面（強い側の持ち上げ・ヘアラインのきらめき）。skipSpecular（HDR）のとき鏡面は描かない（DrawSpecularHdr が FP16 のバックバッファへ載せる）
    void DrawBezel(float opacity, float offX, float offY, bool skipSpecular);
    // 刻印の法線（凹みの影と縁の光。焼いたもの）
    void DrawEngrave(float opacity, float offX, float offY, bool skipSpecular);
    // カバーガラス: 薄い反射と埃
    void DrawGlass(float opacity, float offX, float offY);
    // 指針の影: angleDeg = 指針の角度。ハブの中心 = (cxPx, cyPx)
    void DrawNeedleShadow(float angleDeg, float height01, float azimuthDeg, float opacity, float cxPx, float cyPx);
    // HDR: FP16 のバックバッファ（scRGB）へ、鏡面（ベゼルと刻印）だけを SDR の白レベルを超えて足す。peakScRgb = HdrSpecularPeakScRgb
    void DrawSpecularHdr(float bezelOpacity, float engraveOpacity, float offX, float offY, float peakScRgb);

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace dx12e::splash::material
