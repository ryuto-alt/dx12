#include "core/SplashMaterialLayer.h"

#include <Windows.h>
#include <d2d1_1.h>
#include <d2d1effects_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <climits>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

namespace dx12e::splash::material
{
using Microsoft::WRL::ComPtr;

namespace
{
// 素材の規約（tools/gen/splash_material_tex.py。DPI 2.0・段階 L の文字盤に合わせた 1096 x 1096）。画像の半幅 274 DIP。
constexpr float kTexHalfExtentDip = 274.0f;
constexpr int kTexSourcePx = 1096;

D2D1_COLOR_F Col(const GaugeRgba& c, double a = 1.0)
{
    return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, static_cast<float>(a));
}
void DrawFx(ID2D1DeviceContext* dc, ID2D1Effect* e, float x, float y)
{
    const D2D1_POINT_2F pt = D2D1::Point2F(x, y);
    dc->DrawImage(e, &pt, nullptr, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
}
float WrapAzimuth(float deg)   // D2D の azimuth は 0..360（範囲外は端へ丸められる）
{
    float a = std::fmod(deg, 360.0f);
    if (a < 0.f) a += 360.0f;
    return a;
}
float SrgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }

// DistantSpecular / DistantDiffuse の調整値（高さ = 素材のアルファ）。
constexpr float kLightScale = 0.5f;           // 照明の計算の解像度（素材の矩形に対する比）。GPU の増分を抑える
constexpr float kDialPadDip = 24.0f;          // 屈折を混ぜる矩形の余白（ベゼルの外の中心線の分。DIP）
constexpr float kElevationDeg = 38.0f;
constexpr float kBezelElevationDeg = 20.0f;   // 低い光: 平らな面の鏡面（N·H の累乗）をほぼ 0 にして、ヘアラインの傾きだけを光らせる
// ヘアラインのきらめき（細い。傾きの向きがばらばらなので、強い側は出ない）
constexpr float kBezelSurfaceScale = 60.0f, kBezelExponent = 64.0f, kBezelConstant = 1.0f;
constexpr float kSheenHeight = 200.0f, kSheenExponent = 10.0f;   // 環の断面の傾き（なめらか。光の来る側にだけ広い鏡面が出る）
constexpr float kSheenGain = 1.85f;        // 強い側で、縁の断面（kRimBoost）の不透明度をどれだけ足すか
constexpr float kSheenThreshold = 0.15f;   // 係数のすそを切る下限
constexpr float kSheenSecondary = 0.3f;   // 反対側の弱い強い側の比
constexpr float kBezelHeightBlurDip = 2.0f;   // 高さの前処理のぼかし（DIP。Init の 1 回だけ）
constexpr float kEngraveSurfaceScale = 3.0f, kEngraveExponent = 40.0f, kEngraveConstant = 0.9f;
constexpr float kEngraveDiffuseGain = 3.0f;
constexpr float kBezelSpecularAlpha = 0.12f;   // ヘアラインの鏡面の濃さ（ベゼルの環の中だけ）
// ベゼルの地金の断面（段階 L・DIP の半径 r -> 光 t1 の不透明度 / 影 groove の不透明度）。W1-NB6 のモック（kf_1628_rich）の環の断面と、標準の絵の断面の差から
// 決めた表（外縁の明るい縁・内側の細い段・内側の暗い帯・外側の落ち）。色は t1 と groove の 2 色だけ（トークンの間の線分の上）。
struct ProfilePt { float r, a; };
constexpr ProfilePt kRimLight[] = {
    { 250.f, 0.f }, { 257.25f, 0.f }, { 257.75f, 0.006f }, { 258.25f, 0.008f }, { 258.75f, 0.016f }, { 259.25f, 0.025f }, { 259.75f, 0.032f },
    { 260.25f, 0.f }, { 260.75f, 0.f }, { 261.25f, 0.0f }, { 261.75f, 0.271f }, { 262.25f, 0.277f }, { 262.75f, 0.264f }, { 263.25f, 0.256f },
    { 263.75f, 0.270f }, { 264.25f, 0.239f }, { 264.75f, 0.223f }, { 265.25f, 0.262f }, { 265.75f, 0.283f }, { 266.25f, 0.312f }, { 266.75f, 0.295f },
    { 267.25f, 0.117f }, { 267.75f, 0.f }, { 278.f, 0.f } };
// 強い側（光の来る側）の持ち上げの断面（光 t1 の不透明度。強い側の中心でのモックと、強い側でない所の差から決めた表）。縁の段（265〜266）が最も強く、外縁の線（267〜268.5）も持ち上がる。
constexpr ProfilePt kRimBoost[] = {
    { 250.f, 0.f }, { 256.f, 0.03f }, { 257.f, 0.04f }, { 258.f, 0.045f }, { 259.f, 0.055f }, { 259.75f, 0.055f }, { 260.5f, 0.02f }, { 261.f, 0.03f },
    { 261.75f, 0.19f }, { 262.5f, 0.20f }, { 263.5f, 0.18f }, { 264.25f, 0.12f }, { 264.75f, 0.10f }, { 265.25f, 0.30f }, { 265.75f, 0.52f },
    { 266.25f, 0.57f }, { 266.75f, 0.45f }, { 267.25f, 0.30f }, { 267.75f, 0.29f }, { 268.25f, 0.23f }, { 268.75f, 0.15f }, { 269.25f, 0.04f },
    { 270.f, 0.f }, { 278.f, 0.f } };
constexpr ProfilePt kRimShadow[] = {
    { 250.f, 0.f }, { 260.f, 0.f }, { 260.3f, 0.45f }, { 260.9f, 0.45f }, { 261.2f, 0.f }, { 268.6f, 0.f }, { 269.2f, 0.72f }, { 271.f, 0.68f },
    { 273.f, 0.34f }, { 275.f, 0.12f }, { 278.f, 0.f } };
constexpr float kRimProfileRadius = 278.0f;    // 上の表の外側の半径（グラデーションの 1.0）
constexpr float kShadowAlpha = 0.6f;
constexpr double kRingInnerDip = 12.0, kRingOuterDip = 1.0;   // ベゼルの環 = rBezel - 12 .. rBezel + 1（W1-NB6 のモックの環と同じ）
} // namespace

struct MaterialLayer::Impl
{
    ID2D1DeviceContext* dc = nullptr;
    MaterialParams p;
    std::string err;
    unsigned graphBuilds = 0;
    bool ready = false;

    // 照明（DistantSpecular / DistantDiffuse）は、素材の半分の解像度（lightPx）で計算して、光の方位角が変わったときだけ（0.5 度刻み）焼き直す。
    // 方位角が止まっている区間（600ms〜スイープ前、スイープ後）は、焼いた絵を貼るだけ（GPU の増分を小さく保つ）。
    ComPtr<ID2D1Bitmap1> hairline, engrave;                // 照明の高さ（lightPx。Init で 1 回）
    ComPtr<ID2D1Bitmap1> dust;                             // 埃（texPx）
    int texPx = 0;                                         // 素材の矩形の一辺（物理 px。貼る大きさ）
    int lightPx = 0;                                       // 照明の計算の一辺（texPx の半分）
    ComPtr<ID2D1Effect> specBezel, specEngrave, diffEngrave, darkEngrave;
    ComPtr<ID2D1Bitmap1> sheenHeight;                      // ベゼルの断面の高さ（環の幅の傾き。なめらか。Init で 1 回だけ作る）
    ComPtr<ID2D1Effect> specSheen, specSheen2, sheenSum, sheenCut;   //傾きから作る広い鏡面（強い側 = 光の来る側）と反対側の弱い分（半分の解像度で焼く）
    ComPtr<ID2D1Effect> sheenMul;                          // 毎フレーム: 縁の断面 x 焼いた係数（フル解像度）
    ComPtr<ID2D1Bitmap1> rimBoost;                         // 強い側の持ち上げの断面（texPx。Init で 1 回）
    ComPtr<ID2D1Bitmap1> cSheen, cGlint, cEngSpec, cEngDark;   // 焼いた照明（lightPx）
    ComPtr<ID2D1Effect> hdrSheen, hdrGlint, hdrEngrave;    // HDR: 焼いた鏡面へ線形への換算と peak の倍率を掛ける
    float sheenSurfaceScale = 1.f;
    int cachedKey = INT_MIN;                              // 焼いたときの方位角（0.5 度刻みの整数）
    D2D1_RECT_F dialRect{};                                // 文字盤の層のうち、屈折を混ぜる範囲（物理 px。ベゼルと中心線の外へ出る分まで）
    ComPtr<ID2D1Effect> refractShift, refractMix;
    ComPtr<ID2D1Effect> shadow, shadowXf;
    ComPtr<ID2D1Bitmap1> needleSprite;
    float spriteOx = 0.f, spriteOy = 0.f;
    ComPtr<ID2D1GeometryGroup> ring;
    ComPtr<ID2D1EllipseGeometry> glassDisc;
    ComPtr<ID2D1SolidColorBrush> solid;
    ComPtr<ID2D1LinearGradientBrush> glassBrush;
    ComPtr<ID2D1RadialGradientBrush> rimLight, rimShadow, rimBoostBrush;   // ベゼルの地金・外側の落ち・強い側の持ち上げ（断面の表から）
    ComPtr<ID2D1EllipseGeometry> rimDisc;
    bool hdrColor = false;

    float TexLeft() const { return (p.dcx - kTexHalfExtentDip * p.k) * p.sc; }
    float TexTop() const { return (p.dcy - kTexHalfExtentDip * p.k) * p.sc; }

    bool LoadBitmap(IWICImagingFactory* wic, const std::filesystem::path& path, ComPtr<ID2D1Bitmap1>& out)
    {
        ComPtr<IWICBitmapDecoder> dec;
        if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
        ComPtr<IWICBitmapFrameDecode> fr;
        if (FAILED(dec->GetFrame(0, &fr))) return false;
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wic->CreateFormatConverter(&conv))) return false;
        if (FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                                                                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.f, 96.f);
        return SUCCEEDED(dc->CreateBitmapFromWicBitmap(conv.Get(), &bp, &out));
    }

    // 素材を文字盤の物理 px の大きさへ 1 回だけ縮尺する（毎フレームの縮尺をなくす）。
    // blurSigmaPx > 0: 高さの前処理のぼかし（Init の 1 回だけ。光らせるためのぼかしではない。ヘアラインの 1 画素の凹凸を、鏡面の広い向きの違いにならす）
    bool Rescale(ID2D1Bitmap1* src, ComPtr<ID2D1Bitmap1>& out, int targetPx, float blurSigmaPx = 0.f)
    {
        const D2D1_SIZE_U sz = src->GetPixelSize();
        const bool sameSize = static_cast<int>(sz.width) == targetPx && static_cast<int>(sz.height) == targetPx;
        if (sameSize && blurSigmaPx <= 0.f) { out = src; return true; }
        ComPtr<ID2D1Bitmap1> dst;
        const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        if (FAILED(dc->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(targetPx), static_cast<UINT32>(targetPx)), nullptr, 0,
                                    D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf, 96.f, 96.f), &dst))) return false;
        ComPtr<ID2D1Effect> scale, scaleOrBlur;
        if (FAILED(dc->CreateEffect(CLSID_D2D1Scale, &scale))) return false;
        const float s = static_cast<float>(targetPx) / static_cast<float>(sz.width);
        scale->SetInput(0, src);
        scale->SetValue(D2D1_SCALE_PROP_SCALE, D2D1::Vector2F(s, s));
        scale->SetValue(D2D1_SCALE_PROP_INTERPOLATION_MODE, D2D1_SCALE_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        scaleOrBlur = scale;
        if (blurSigmaPx > 0.f)
        {
            ComPtr<ID2D1Effect> blur;
            if (FAILED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &blur))) return false;
            blur->SetInputEffect(0, scale.Get());
            blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurSigmaPx);
            blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
            scaleOrBlur = blur;
        }
        ComPtr<ID2D1Image> prev;
        dc->GetTarget(&prev);
        D2D1_MATRIX_3X2_F prevXf;
        dc->GetTransform(&prevXf);
        dc->SetTarget(dst.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->BeginDraw();
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawFx(dc, scaleOrBlur.Get(), 0.f, 0.f);
        const HRESULT hr = dc->EndDraw();
        dc->SetTarget(prev.Get());
        dc->SetTransform(prevXf);
        if (FAILED(hr)) return false;
        out = dst;
        return true;
    }

    bool BuildSpecular(ComPtr<ID2D1Effect>& e, ID2D1Bitmap1* height, float elevation, float surfaceScale, float exponent, float constant)
    {
        if (FAILED(dc->CreateEffect(CLSID_D2D1DistantSpecular, &e))) return false;
        e->SetInput(0, height);
        e->SetValue(D2D1_DISTANTSPECULAR_PROP_ELEVATION, elevation);
        e->SetValue(D2D1_DISTANTSPECULAR_PROP_AZIMUTH, WrapAzimuth(static_cast<float>(kAzimuthStartDeg)));
        e->SetValue(D2D1_DISTANTSPECULAR_PROP_SURFACE_SCALE, surfaceScale);
        e->SetValue(D2D1_DISTANTSPECULAR_PROP_SPECULAR_EXPONENT, exponent);
        e->SetValue(D2D1_DISTANTSPECULAR_PROP_SPECULAR_CONSTANT, constant);
        e->SetValue(D2D1_DISTANTSPECULAR_PROP_KERNEL_UNIT_LENGTH, D2D1::Vector2F(1.f, 1.f));
        e->SetValue(D2D1_DISTANTSPECULAR_PROP_COLOR, D2D1::Vector3F(kRichLightColor.r / 255.f, kRichLightColor.g / 255.f, kRichLightColor.b / 255.f));
        return true;
    }
    bool BuildGain(ComPtr<ID2D1Effect>& e, ID2D1Effect* in)
    {
        if (FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &e))) return false;
        e->SetInputEffect(0, in);
        e->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, FALSE);
        return true;
    }

    bool Build(const std::filesystem::path& dir)
    {
        ComPtr<ID2D1Factory> fac;
        dc->GetFactory(&fac);
        const float sc = p.sc, k = p.k;
        texPx = std::max(8, static_cast<int>(std::lround(2.0f * kTexHalfExtentDip * k * sc)));
        lightPx = std::max(4, static_cast<int>(std::lround(static_cast<float>(texPx) * kLightScale)));
        const float ls = static_cast<float>(lightPx) / static_cast<float>(texPx);   // 照明の解像度の比（ほぼ 0.5）
        if (FAILED(dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &solid))) return false;
        dialRect = D2D1::RectF(std::max(0.f, (p.dcx - p.rBezel - kDialPadDip) * sc), std::max(0.f, (p.dcy - p.rBezel - kDialPadDip) * sc),
                               (p.dcx + p.rBezel + kDialPadDip) * sc, (p.dcy + p.rBezel + kDialPadDip) * sc);

        ComPtr<IWICImagingFactory> wic;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        {
            auto load = [&](const wchar_t* name, ComPtr<ID2D1Bitmap1>& dst, int targetPx, float blurPx = 0.f) {
                ComPtr<ID2D1Bitmap1> raw;
                if (!LoadBitmap(wic.Get(), dir / name, raw) || !Rescale(raw.Get(), dst, targetPx, blurPx)) dst.Reset();
            };
            load(L"hairline_aniso.png", hairline, lightPx, kBezelHeightBlurDip * sc * ls);
            load(L"glass_dust.png", dust, texPx);
            if (p.engrave) load(L"engrave_height.png", engrave, lightPx);
        }
        // ベゼルの断面（環の幅いっぱいの一方向の傾き）の高さ: 環の内縁 0 から外縁 kSheenHeight まで直線で上がる。環の外は 0。D2D の傾き = 2 * surfaceScale * (アルファ/255 / px)
        {
            const int n = lightPx;
            const float lsc = sc * ls;   // 照明の 1 画素あたりの DIP の逆数（照明の解像度での px / DIP）
            std::vector<std::uint8_t> px(static_cast<size_t>(n) * static_cast<size_t>(n) * 4, 0);
            const float c = static_cast<float>(n) * 0.5f;
            const float rIn = p.rBezel - static_cast<float>(kRingInnerDip) * k, rOut = p.rBezel + static_cast<float>(kRingOuterDip) * k;   // 段階の DIP
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x)
                {
                    const float dx = x + 0.5f - c, dy = y + 0.5f - c;
                    const float rDip = std::sqrt(dx * dx + dy * dy) / lsc;   // 文字盤の中心からの距離（段階の DIP）
                    const float u = std::min(std::max((rDip - rIn) / (rOut - rIn), 0.f), 1.f);
                    const float a = (rDip >= rIn - 2.f * k && rDip <= rOut + 2.f * k) ? kSheenHeight * u : 0.f;
                    const std::uint8_t v = static_cast<std::uint8_t>(std::lround(std::min(std::max(a, 0.f), 255.f)));
                    std::uint8_t* d = &px[(static_cast<size_t>(y) * static_cast<size_t>(n) + static_cast<size_t>(x)) * 4];
                    d[0] = d[1] = d[2] = v; d[3] = v;   // 無彩色の白の premultiplied
                }
            const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            if (FAILED(dc->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(n), static_cast<UINT32>(n)), px.data(), static_cast<UINT32>(n) * 4,
                                        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, pf, 96.f, 96.f), &sheenHeight))) return false;
            // 環の幅 (rOut - rIn) DIP = width px、傾き s = kSheenHeight/255/width。狙う傾き tan(tilt) = 2 * ss * s
            const float widthPx = (rOut - rIn) * lsc;
            const float s = kSheenHeight / 255.f / widthPx;
            const float tilt = (90.f - kBezelElevationDeg) * 0.5f * 3.14159265f / 180.f;
            sheenSurfaceScale = std::tan(tilt) / (2.f * s);
            if (!BuildSpecular(specSheen, sheenHeight.Get(), kBezelElevationDeg, sheenSurfaceScale, kSheenExponent, kBezelConstant)) return false;
            // 白（1,1,1）の鏡面は「光の来る側がどれだけ強いか」の係数。縁の断面（rimBoost）に掛けて、縁の明るさを強い側で持ち上げる（面を足さない）
            specSheen->SetValue(D2D1_DISTANTSPECULAR_PROP_COLOR, D2D1::Vector3F(1.f, 1.f, 1.f));
        }
        // 高さの傾きは 1 画素あたり、照明の解像度が半分だと 2 倍になる。surfaceScale を ls 倍して、貼ったときの見た目を解像度に依らず同じにする
        if (hairline)
        {
            if (!BuildSpecular(specBezel, hairline.Get(), kBezelElevationDeg, kBezelSurfaceScale * ls, kBezelExponent, kBezelConstant)) return false;
        }
        if (engrave)
        {
            if (!BuildSpecular(specEngrave, engrave.Get(), kElevationDeg, kEngraveSurfaceScale * ls, kEngraveExponent, kEngraveConstant)) return false;
            // 刻印の凹み側（影）: 平らな面の拡散値 D0 = sin(elev) との差から、groove の色のアルファを作る
            if (FAILED(dc->CreateEffect(CLSID_D2D1DistantDiffuse, &diffEngrave))) return false;
            diffEngrave->SetInput(0, engrave.Get());
            diffEngrave->SetValue(D2D1_DISTANTDIFFUSE_PROP_ELEVATION, kElevationDeg);
            diffEngrave->SetValue(D2D1_DISTANTDIFFUSE_PROP_AZIMUTH, WrapAzimuth(static_cast<float>(kAzimuthStartDeg)));
            diffEngrave->SetValue(D2D1_DISTANTDIFFUSE_PROP_SURFACE_SCALE, kEngraveSurfaceScale * ls);
            diffEngrave->SetValue(D2D1_DISTANTDIFFUSE_PROP_DIFFUSE_CONSTANT, 1.0f);
            diffEngrave->SetValue(D2D1_DISTANTDIFFUSE_PROP_KERNEL_UNIT_LENGTH, D2D1::Vector2F(1.f, 1.f));
            if (FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &darkEngrave))) return false;
            darkEngrave->SetInputEffect(0, diffEngrave.Get());
            darkEngrave->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
            const float d0 = std::sin(kElevationDeg * 3.14159265f / 180.f);
            const GaugeRgba& g = kRichShadowColor;
            const float gn = kEngraveDiffuseGain;
            const D2D1_MATRIX_5X4_F m = D2D1::Matrix5x4F(0, 0, 0, -gn,  0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0,  g.r / 255.f, g.g / 255.f, g.b / 255.f, d0 * gn);
            darkEngrave->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
        }

        // ベゼルの環（物理 px）。地金の面とヘアラインの鏡面を、この環の中へ閉じ込める
        {
            const float cx = p.dcx * sc, cy = p.dcy * sc;
            const float rOut = (p.rBezel + static_cast<float>(kRingOuterDip) * k) * sc, rIn = (p.rBezel - static_cast<float>(kRingInnerDip) * k) * sc;
            ComPtr<ID2D1EllipseGeometry> eo, ei;
            if (FAILED(fac->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), rOut, rOut), &eo))) return false;
            if (FAILED(fac->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), rIn, rIn), &ei))) return false;
            ID2D1Geometry* gs[2] = { eo.Get(), ei.Get() };
            if (FAILED(fac->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, gs, 2, &ring))) return false;
            const float rg = (p.rBezel - 1.f) * sc;
            if (FAILED(fac->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), rg, rg), &glassDisc))) return false;
        }
        // ベゼルの地金: 中心からの半径で不透明度が変わる放射グラデーションを、環を含む円盤へ塗る（断面の表 kRimLight / kRimShadow）
        {
            const float cx = p.dcx * sc, cy = p.dcy * sc, R = kRimProfileRadius * k * sc;
            auto make = [&](const ProfilePt* pts, size_t n, const GaugeRgba& c, ComPtr<ID2D1RadialGradientBrush>& out) {
                std::vector<D2D1_GRADIENT_STOP> st;
                for (size_t i = 0; i < n; ++i) st.push_back({ pts[i].r / kRimProfileRadius, Col(c, pts[i].a) });
                ComPtr<ID2D1GradientStopCollection> gs;
                if (FAILED(dc->CreateGradientStopCollection(st.data(), static_cast<UINT32>(st.size()), D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &gs))) return false;
                return SUCCEEDED(dc->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx, cy), D2D1::Point2F(0, 0), R, R), gs.Get(), &out));
            };
            if (!make(kRimLight, std::size(kRimLight), kRichLightColor, rimLight)) return false;
            if (!make(kRimShadow, std::size(kRimShadow), kRichShadowColor, rimShadow)) return false;
            if (!make(kRimBoost, std::size(kRimBoost), kRichLightColor, rimBoostBrush)) return false;
            if (FAILED(fac->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), R, R), &rimDisc))) return false;
            // 縁の断面（光 t1）を、文字盤の素材の矩形の大きさのビットマップへ 1 回だけ焼く（強い側の持ち上げの元）
            const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            const D2D1_SIZE_U lsz = D2D1::SizeU(static_cast<UINT32>(lightPx), static_cast<UINT32>(lightPx));
            const D2D1_BITMAP_PROPERTIES1 tp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf, 96.f, 96.f);
            if (FAILED(dc->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(texPx), static_cast<UINT32>(texPx)), nullptr, 0, tp, &rimBoost)) ||
                FAILED(dc->CreateBitmap(lsz, nullptr, 0, tp, &cSheen)) ||
                FAILED(dc->CreateBitmap(lsz, nullptr, 0, tp, &cGlint)) || FAILED(dc->CreateBitmap(lsz, nullptr, 0, tp, &cEngSpec)) ||
                FAILED(dc->CreateBitmap(lsz, nullptr, 0, tp, &cEngDark))) return false;
            ComPtr<ID2D1Image> prev;
            dc->GetTarget(&prev);
            D2D1_MATRIX_3X2_F prevXf;
            dc->GetTransform(&prevXf);
            dc->SetTarget(rimBoost.Get());
            dc->SetTransform(D2D1::Matrix3x2F::Translation(-TexLeft(), -TexTop()));
            dc->BeginDraw();
            dc->Clear(D2D1::ColorF(0, 0, 0, 0));
            rimBoostBrush->SetOpacity(1.0f);
            dc->FillGeometry(rimDisc.Get(), rimBoostBrush.Get());
            const HRESULT hr = dc->EndDraw();
            dc->SetTarget(prev.Get());
            dc->SetTransform(prevXf);
            if (FAILED(hr)) return false;
            // 強い側の係数（0..1）= 広い鏡面（光の来る側が 1）+ 反対側の弱い分（モックは文字盤の右下にも弱い反射がある。同じ高さの断面を、反対向きの光で照らす）。半分の解像度で焼く
            if (!BuildSpecular(specSheen2, sheenHeight.Get(), kBezelElevationDeg, sheenSurfaceScale, kSheenExponent, kBezelConstant)) return false;
            specSheen2->SetValue(D2D1_DISTANTSPECULAR_PROP_COLOR, D2D1::Vector3F(1.f, 1.f, 1.f));
            if (FAILED(dc->CreateEffect(CLSID_D2D1ArithmeticComposite, &sheenSum))) return false;
            sheenSum->SetInputEffect(0, specSheen.Get());
            sheenSum->SetInputEffect(1, specSheen2.Get());
            sheenSum->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT, TRUE);
            sheenSum->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, D2D1::Vector4F(0.f, 1.f, kSheenSecondary, 0.f));
            // 係数のすそ（光から遠い側のなだらかな残り）を切る: a' = clamp((a - t) / (1 - t))。色は触らない（非 premultiplied の白のまま）
            if (FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &sheenCut))) return false;
            sheenCut->SetInputEffect(0, sheenSum.Get());
            sheenCut->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
            sheenCut->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX,
                               D2D1::Matrix5x4F(1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1.f / (1.f - kSheenThreshold),  0, 0, 0, -kSheenThreshold / (1.f - kSheenThreshold)));
            // 強い側の持ち上げ（毎フレーム）= 縁の断面（フル解像度。鋭い縁を保つ）x 焼いた係数（2 倍に拡大）。ArithmeticComposite の k1 = A * B
            ComPtr<ID2D1Effect> up;
            if (FAILED(dc->CreateEffect(CLSID_D2D1Scale, &up))) return false;
            up->SetInput(0, cSheen.Get());
            const float upS = static_cast<float>(texPx) / static_cast<float>(lightPx);
            up->SetValue(D2D1_SCALE_PROP_SCALE, D2D1::Vector2F(upS, upS));
            up->SetValue(D2D1_SCALE_PROP_INTERPOLATION_MODE, D2D1_SCALE_INTERPOLATION_MODE_LINEAR);
            if (FAILED(dc->CreateEffect(CLSID_D2D1ArithmeticComposite, &sheenMul))) return false;
            sheenMul->SetInput(0, rimBoost.Get());
            sheenMul->SetInputEffect(1, up.Get());
            sheenMul->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT, TRUE);
            sheenMul->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, D2D1::Vector4F(kSheenGain, 0.f, 0.f, 0.f));
            // HDR の鏡面: 強い側の持ち上げ・焼いた鏡面（8bit の t1。sRGB の値）に、線形への換算と peak の倍率を掛ける効果（DrawSpecularHdr がチャンネルごとの倍率を書く）
            if (FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &hdrSheen))) return false;
            hdrSheen->SetInputEffect(0, sheenMul.Get());
            hdrSheen->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, FALSE);
            auto gainOf = [&](ComPtr<ID2D1Effect>& e, ID2D1Bitmap1* bmp) {
                if (FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &e))) return false;
                e->SetInput(0, bmp);
                e->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, FALSE);
                return true;
            };
            if (!gainOf(hdrGlint, cGlint.Get()) || !gainOf(hdrEngrave, cEngSpec.Get())) return false;
        }
        // カバーガラスの薄い反射: 斜めの線形グラデーション（α 0.04〜0.08。無彩色の白 = t1）
        {
            const float cx = p.dcx * sc, cy = p.dcy * sc, r = p.rBezel * sc * 0.72f;
            // 斜めの細い帯だけが映る（帯の外は透明。標準の絵の暗部を持ち上げない）。帯のピークは α 0.04〜0.08 の中
            const D2D1_GRADIENT_STOP st[5] = {
                { 0.00f, Col(kRichLightColor, 0.0) }, { 0.38f, Col(kRichLightColor, 0.0) },
                { 0.50f, Col(kRichLightColor, kGlassReflectPeakAlpha) },
                { 0.62f, Col(kRichLightColor, 0.0) }, { 1.00f, Col(kRichLightColor, 0.0) } };
            ComPtr<ID2D1GradientStopCollection> gs;
            if (FAILED(dc->CreateGradientStopCollection(st, 5, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &gs))) return false;
            if (FAILED(dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx - r, cy - r), D2D1::Point2F(cx + r, cy + r)), gs.Get(), &glassBrush)))
                return false;
        }
        // 屈折: 文字盤の静的な層を 0.5px ずらして ArithmeticComposite で混ぜる（入力は SetDialLayer が渡す）
        {
            if (FAILED(dc->CreateEffect(CLSID_D2D12DAffineTransform, &refractShift))) return false;
            const float s = static_cast<float>(kRefractShiftPx * 0.70710678) * sc;
            refractShift->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, D2D1::Matrix3x2F::Translation(s, s));
            refractShift->SetValue(D2D1_2DAFFINETRANSFORM_PROP_INTERPOLATION_MODE, D2D1_2DAFFINETRANSFORM_INTERPOLATION_MODE_LINEAR);
            if (FAILED(dc->CreateEffect(CLSID_D2D1ArithmeticComposite, &refractMix))) return false;
            refractMix->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT, TRUE);
            refractMix->SetInputEffect(1, refractShift.Get());
        }
        // 指針の影: 指針（とハブ）の形を、指針が真上を向いた姿で 1 回だけ描く。Shadow の入力。毎フレームは回転・ぼかし・ずれの数値だけ書き換える
        {
            const float m = std::ceil(8.0f * sc);
            const float R = std::max(p.hubR, std::max(p.needleW0, p.needleW1) * 0.5f) * sc;
            const float len = p.needleLen * sc;
            spriteOx = R + m;
            spriteOy = len + m;
            const UINT32 w = static_cast<UINT32>(std::ceil(2.0f * (R + m))), h = static_cast<UINT32>(std::ceil(len + R + 2.0f * m));
            const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            if (FAILED(dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf, 96.f, 96.f), &needleSprite))) return false;
            ComPtr<ID2D1PathGeometry> pg;
            if (FAILED(fac->CreatePathGeometry(&pg))) return false;
            ComPtr<ID2D1GeometrySink> s;
            if (FAILED(pg->Open(&s))) return false;
            const float root = p.needleRoot * sc, w0 = p.needleW0 * sc, w1 = p.needleW1 * sc;
            s->BeginFigure(D2D1::Point2F(-w0 / 2.f, -root), D2D1_FIGURE_BEGIN_FILLED);
            s->AddLine(D2D1::Point2F(-w1 / 2.f, -len));
            s->AddLine(D2D1::Point2F(w1 / 2.f, -len));
            s->AddLine(D2D1::Point2F(w0 / 2.f, -root));
            s->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (FAILED(s->Close())) return false;
            ComPtr<ID2D1Image> prev;
            dc->GetTarget(&prev);
            D2D1_MATRIX_3X2_F prevXf;
            dc->GetTransform(&prevXf);
            dc->SetTarget(needleSprite.Get());
            dc->BeginDraw();
            dc->Clear(D2D1::ColorF(0, 0, 0, 0));
            dc->SetTransform(D2D1::Matrix3x2F::Translation(spriteOx, spriteOy));
            solid->SetColor(D2D1::ColorF(1, 1, 1, 1));
            dc->FillGeometry(pg.Get(), solid.Get());
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(0, 0), p.hubR * sc, p.hubR * sc), solid.Get());
            const HRESULT hr = dc->EndDraw();
            dc->SetTarget(prev.Get());
            dc->SetTransform(prevXf);
            if (FAILED(hr)) return false;
            if (FAILED(dc->CreateEffect(CLSID_D2D1Shadow, &shadow))) return false;
            shadow->SetInput(0, needleSprite.Get());
            shadow->SetValue(D2D1_SHADOW_PROP_OPTIMIZATION, D2D1_SHADOW_OPTIMIZATION_QUALITY);
            if (FAILED(dc->CreateEffect(CLSID_D2D12DAffineTransform, &shadowXf))) return false;
            shadowXf->SetInputEffect(0, shadow.Get());
            shadowXf->SetValue(D2D1_2DAFFINETRANSFORM_PROP_INTERPOLATION_MODE, D2D1_2DAFFINETRANSFORM_INTERPOLATION_MODE_LINEAR);
        }
        ++graphBuilds;
        return true;
    }

    // 照明の焼き直し: 光の方位角（0.5 度刻み）が変わったときだけ。自分の BeginDraw ～ EndDraw で、4 枚のビットマップへ描く（フレームの描画の外で呼ぶ）。
    void Bake(ID2D1Effect* e, ID2D1Bitmap1* bmp)
    {
        if (!e || !bmp) return;
        dc->SetTarget(bmp);
        dc->BeginDraw();
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawFx(dc, e, 0.f, 0.f);
        dc->EndDraw();
    }
    void PrepareLighting(float az)
    {
        const int key = static_cast<int>(std::lround(WrapAzimuth(az) * 2.0f));
        if (key == cachedKey) return;
        cachedKey = key;
        const float a = static_cast<float>(key) * 0.5f;
        ComPtr<ID2D1Image> prev;
        dc->GetTarget(&prev);
        D2D1_MATRIX_3X2_F prevXf;
        dc->GetTransform(&prevXf);
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        specSheen->SetValue(D2D1_DISTANTSPECULAR_PROP_AZIMUTH, a);
        specSheen2->SetValue(D2D1_DISTANTSPECULAR_PROP_AZIMUTH, WrapAzimuth(a + 180.0f));
        Bake(sheenCut.Get(), cSheen.Get());   // 係数（強い側 = 1）。縁の断面との掛け算は毎フレーム（sheenMul）
        if (specBezel) { specBezel->SetValue(D2D1_DISTANTSPECULAR_PROP_AZIMUTH, a); Bake(specBezel.Get(), cGlint.Get()); }
        if (specEngrave)
        {
            specEngrave->SetValue(D2D1_DISTANTSPECULAR_PROP_AZIMUTH, a);
            diffEngrave->SetValue(D2D1_DISTANTDIFFUSE_PROP_AZIMUTH, a);
            Bake(specEngrave.Get(), cEngSpec.Get());
            Bake(darkEngrave.Get(), cEngDark.Get());
        }
        dc->SetTarget(prev.Get());
        dc->SetTransform(prevXf);
    }
    // 焼いた照明（lightPx）を素材の矩形（texPx）へ貼る。変換は Identity。mask = ベゼルの環の中だけ
    void DrawCache(ID2D1Bitmap1* bmp, bool maskRing, float opacity, float offX, float offY)
    {
        if (!bmp || opacity <= 0.f) return;
        dc->SetTransform(D2D1::Matrix3x2F::Translation(offX, offY));
        if (maskRing)
            dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), ring.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity), nullptr);
        const D2D1_RECT_F dst = D2D1::RectF(TexLeft(), TexTop(), TexLeft() + static_cast<float>(texPx), TexTop() + static_cast<float>(texPx));
        dc->DrawBitmap(bmp, &dst, maskRing ? 1.0f : opacity, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
        if (maskRing) dc->PopLayer();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }
    // HDR: 焼いた鏡面（効果）を、素材の矩形へ拡大して FP16 のターゲットへ足す
    void DrawGainFx(ID2D1Effect* e, bool maskRing, float opacity, float offX, float offY)
    {
        if (!e || opacity <= 0.f) return;
        dc->SetTransform(D2D1::Matrix3x2F::Translation(offX, offY));
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), maskRing ? ring.Get() : nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity), nullptr);
        const float up = static_cast<float>(texPx) / static_cast<float>(lightPx);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(up, up) * D2D1::Matrix3x2F::Translation(TexLeft() + offX, TexTop() + offY));
        const D2D1_POINT_2F zero = D2D1::Point2F(0.f, 0.f);
        dc->DrawImage(e, &zero, nullptr, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
        dc->PopLayer();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }
};

MaterialLayer::MaterialLayer() : p_(std::make_unique<Impl>()) {}
MaterialLayer::~MaterialLayer() = default;

bool MaterialLayer::Init(ID2D1DeviceContext* dc, const MaterialParams& params, const std::wstring& materialDir)
{
    Release();
    Impl& s = *p_;
    s.dc = dc;
    s.p = params;
    if (!dc) { s.err = "no device context"; return false; }
    s.ready = s.Build(materialDir);
    if (!s.ready) { if (s.err.empty()) s.err = "MaterialLayer::Build"; }
    return s.ready;
}

void MaterialLayer::Release()
{
    Impl& s = *p_;
    const unsigned keep = s.graphBuilds;
    s = Impl();
    s.graphBuilds = keep;
}

bool MaterialLayer::Ready() const { return p_->ready; }
unsigned MaterialLayer::GraphBuildCount() const { return p_->graphBuilds; }
const std::string& MaterialLayer::LastError() const { return p_->err; }

void MaterialLayer::SetDialLayer(ID2D1Bitmap1* dial)
{
    Impl& s = *p_;
    if (!s.ready) return;
    s.refractMix->SetInput(0, dial);
    s.refractShift->SetInput(0, dial);
}

void MaterialLayer::DrawDial(float opacity, float offX, float offY)
{
    Impl& s = *p_;
    if (!s.ready || opacity <= 0.f) return;
    const float mix = static_cast<float>(kRefractMix);
    s.refractMix->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, D2D1::Vector4F(0.f, (1.f - mix) * opacity, mix * opacity, 0.f));
    // 文字盤の層は窓いっぱいのビットマップ。中身があるのはベゼルと中心線の内側だけなので、その矩形だけ混ぜる（窓全体を毎フレーム処理しない）
    const D2D1_POINT_2F pt = D2D1::Point2F(s.dialRect.left + offX, s.dialRect.top + offY);
    s.dc->DrawImage(s.refractMix.Get(), &pt, &s.dialRect, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
}

void MaterialLayer::PrepareLighting(float azimuthDeg)
{
    Impl& s = *p_;
    if (!s.ready) return;
    s.PrepareLighting(azimuthDeg);
}

void MaterialLayer::DrawBezel(float opacity, float offX, float offY, bool skipSpecular)
{
    Impl& s = *p_;
    if (!s.ready || opacity <= 0.f) return;
    // 地金: 縁の断面（明るい縁と段・外側の落ち）。そのあと、焼いた鏡面（強い側の持ち上げとヘアラインのきらめき）
    s.dc->SetTransform(D2D1::Matrix3x2F::Translation(offX, offY));
    s.rimShadow->SetOpacity(opacity);
    s.rimLight->SetOpacity(opacity);
    s.dc->FillGeometry(s.rimDisc.Get(), s.rimShadow.Get());
    s.dc->FillGeometry(s.rimDisc.Get(), s.rimLight.Get());
    s.dc->SetTransform(D2D1::Matrix3x2F::Identity());
    if (!skipSpecular)
    {
        s.sheenMul->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, D2D1::Vector4F(kSheenGain * opacity, 0.f, 0.f, 0.f));
        DrawFx(s.dc, s.sheenMul.Get(), s.TexLeft() + offX, s.TexTop() + offY);
        if (s.specBezel) s.DrawCache(s.cGlint.Get(), true, opacity * kBezelSpecularAlpha, offX, offY);
    }
}

void MaterialLayer::DrawEngrave(float opacity, float offX, float offY, bool skipSpecular)
{
    Impl& s = *p_;
    if (!s.ready || !s.engrave || opacity <= 0.f) return;
    s.DrawCache(s.cEngDark.Get(), false, opacity, offX, offY);
    if (!skipSpecular) s.DrawCache(s.cEngSpec.Get(), false, opacity, offX, offY);
}

void MaterialLayer::DrawGlass(float opacity, float offX, float offY)
{
    Impl& s = *p_;
    if (!s.ready || opacity <= 0.f) return;
    s.dc->SetTransform(D2D1::Matrix3x2F::Translation(offX, offY));
    s.glassBrush->SetOpacity(opacity);
    s.dc->FillGeometry(s.glassDisc.Get(), s.glassBrush.Get());
    if (s.dust)
        s.dc->DrawBitmap(s.dust.Get(), D2D1::RectF(s.TexLeft(), s.TexTop(), s.TexLeft() + static_cast<float>(s.texPx), s.TexTop() + static_cast<float>(s.texPx)), opacity,
                         D2D1_INTERPOLATION_MODE_LINEAR);
    s.dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void MaterialLayer::DrawNeedleShadow(float angleDeg, float height01, float az, float opacity, float cxPx, float cyPx)
{
    Impl& s = *p_;
    if (!s.ready || opacity <= 0.f) return;
    const ShadowParams sp = NeedleShadow(height01);
    const float a = az * 3.14159265f / 180.f;
    // D2D の azimuth = 光の向きベクトル (cos, sin)（y は下向き）。ベゼルの鏡面の強い側は az - 90 度の位置に出る（= 光は (-cos, -sin) の側から来る）ので、影は (cos, sin) 側へ落ちる
    const float sx = std::cos(a) * static_cast<float>(sp.offsetPx) * s.p.sc;
    const float sy = std::sin(a) * static_cast<float>(sp.offsetPx) * s.p.sc;
    s.shadow->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, static_cast<float>(sp.sigmaPx) * s.p.sc);
    s.shadow->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(kRichShadowColor.r / 255.f, kRichShadowColor.g / 255.f, kRichShadowColor.b / 255.f, kShadowAlpha * opacity));
    s.shadowXf->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX,
                         D2D1::Matrix3x2F::Translation(-s.spriteOx, -s.spriteOy) * D2D1::Matrix3x2F::Rotation(angleDeg, D2D1::Point2F(0, 0)) *
                             D2D1::Matrix3x2F::Translation(cxPx + sx, cyPx + sy));
    DrawFx(s.dc, s.shadowXf.Get(), 0.f, 0.f);
}

void MaterialLayer::DrawSpecularHdr(float bezelOp, float engraveOp, float offX, float offY, float peakScRgb)
{
    Impl& s = *p_;
    if (!s.ready) return;
    // FP16 のバックバッファ（scRGB）は線形。焼いた鏡面の色（8bit の t1。sRGB の値）を線形へ換算し、peak（SDR の白を超えてよい上限）を掛ける。
    // 光の色はチャンネルごとの倍率にする（アルファは動かさない）。色は t1 のまま。
    auto g = [&](float c8) { return c8 > 0.f ? peakScRgb * SrgbToLinear(c8) / c8 : 0.f; };
    const D2D1_MATRIX_5X4_F m = D2D1::Matrix5x4F(g(kRichLightColor.r / 255.f), 0, 0, 0,  0, g(kRichLightColor.g / 255.f), 0, 0,
                                                  0, 0, g(kRichLightColor.b / 255.f), 0,  0, 0, 0, 1,  0, 0, 0, 0);
    s.hdrSheen->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
    s.hdrGlint->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
    s.hdrEngrave->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
    s.sheenMul->SetValue(D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, D2D1::Vector4F(kSheenGain * bezelOp, 0.f, 0.f, 0.f));
    DrawFx(s.dc, s.hdrSheen.Get(), s.TexLeft() + offX, s.TexTop() + offY);
    if (s.specBezel) s.DrawGainFx(s.hdrGlint.Get(), true, bezelOp * kBezelSpecularAlpha, offX, offY);
    if (s.engrave) s.DrawGainFx(s.hdrEngrave.Get(), false, engraveOp, offX, offY);
}

} // namespace dx12e::splash::material
