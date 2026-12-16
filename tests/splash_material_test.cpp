// 起動画面の質感の上乗せ層「リッチ」（core/SplashMaterialLayer.*。W2 BD-B8 / BA-13）のテスト。窓は作らない（D3D11 + D2D のオフスクリーン）。
//   使い方: SplashMaterialTests <リポジトリのルート> [--update-golden] [--dump <dir>]
//  (1) 純ロジック: 光の方位角（単調。うなりの 108〜600ms と、ロック後のスイープ）、視差（1.5px → 0。ロックで 0）、指針の影（高さに比例）、
//      HDR の上限（min(MaxLuminance, 300nit)/80）、絵の質の名前と解釈、使う色が GG のトークンに限られること（黄を足さない）
//  (2) 「標準」: 既定の描画面は質感の層を 1 命令も通らない。キーフレームが既存のゴールデン（tests/golden/splash/kf_*）と画素で一致する
//  (3) 「リッチ」: キーフレーム 10 枚 x DPI 3 種のゴールデン（tests/golden/splash/rich/kfr_*）、決定論、静的な層のキャッシュ（焼き直し 1 回）、
//      エフェクトのグラフを毎フレーム作り直さない、黄の予算（黄を足さない）、周期的な明滅が無い（0.3〜5Hz）
//  (4) GPU の増分 <= 0.6ms（D3D11 のタイムスタンプ。ハードウェアのアダプタがあるときだけ。WARP では計らない）
#include "core/SplashGaugeRenderer.h"
#include "core/SplashMaterialLayer.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/SplashCommon.h"

#pragma comment(lib, "windowscodecs.lib")

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECK_MSG(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)

namespace sp = dx12e::splash;
namespace mt = dx12e::splash::material;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

struct Image { int w = 0, h = 0; std::vector<std::uint8_t> bgra; };

bool ReadPng(const fs::path& path, Image& out)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(dec->GetFrame(0, &fr))) return false;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    out.w = static_cast<int>(w); out.h = static_cast<int>(h);
    out.bgra.resize(static_cast<size_t>(w) * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()));
}

bool WritePng(const fs::path& path, const Image& im)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> fr;
    ComPtr<IPropertyBag2> props;
    if (FAILED(enc->CreateNewFrame(&fr, &props))) return false;
    {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"FilterOption");
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_UI1;
        v.bVal = WICPngFilterAdaptive;
        props->Write(1, &opt, &v);
    }
    if (FAILED(fr->Initialize(props.Get()))) return false;
    if (FAILED(fr->SetSize(static_cast<UINT>(im.w), static_cast<UINT>(im.h)))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(fr->SetPixelFormat(&fmt))) return false;
    if (FAILED(fr->WritePixels(static_cast<UINT>(im.h), static_cast<UINT>(im.w * 4), static_cast<UINT>(im.bgra.size()), const_cast<BYTE*>(im.bgra.data())))) return false;
    return SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

void Compare(const Image& a, const Image& b, double& mean, double& maxBlock)
{
    mean = 0; maxBlock = 0;
    if (a.w != b.w || a.h != b.h) { mean = maxBlock = 1e9; return; }
    double sum = 0;
    for (size_t i = 0; i < a.bgra.size(); i += 4)
        sum += (std::abs(a.bgra[i] - b.bgra[i]) + std::abs(a.bgra[i + 1] - b.bgra[i + 1]) + std::abs(a.bgra[i + 2] - b.bgra[i + 2])) / 3.0;
    mean = sum / (static_cast<double>(a.bgra.size()) / 4.0);
    for (int by = 0; by + 8 <= a.h; by += 8)
        for (int bx = 0; bx + 8 <= a.w; bx += 8)
        {
            double s = 0;
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x)
                {
                    const size_t i = (static_cast<size_t>(by + y) * a.w + (bx + x)) * 4;
                    s += (std::abs(a.bgra[i] - b.bgra[i]) + std::abs(a.bgra[i + 1] - b.bgra[i + 1]) + std::abs(a.bgra[i + 2] - b.bgra[i + 2])) / 3.0;
                }
            maxBlock = std::max(maxBlock, s / 64.0);
        }
}

// 黄の判定（yellowBudget.yellowZone: OKLCH で C >= 0.07 かつ 75 <= h <= 105）
bool IsYellow(std::uint8_t r8, std::uint8_t g8, std::uint8_t b8)
{
    auto lin = [](double c) { c /= 255.0; return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    const double r = lin(r8), g = lin(g8), b = lin(b8);
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    const double A = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    const double B = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
    const double C = std::sqrt(A * A + B * B);
    double h = std::atan2(B, A) * 180.0 / 3.14159265358979323846;
    if (h < 0) h += 360.0;
    return C >= 0.07 && h >= 75.0 && h <= 105.0;
}
long YellowCount(const Image& im)
{
    long n = 0;
    for (size_t i = 0; i < im.bgra.size(); i += 4) n += IsYellow(im.bgra[i + 2], im.bgra[i + 1], im.bgra[i]) ? 1 : 0;
    return n;
}

sp::SplashInfo HeroInfo(const std::wstring& fontFile)
{
    sp::SplashInfo i;
    i.version = L"v0.9.3";
    i.drawingNo = L"UN-0.9.3";
    i.verLines = { L"build 2611.26 · x64 · Development", L"RTX 5060 · 8 GB · Driver 581.42", L"前回 3.78 s · 推定残り 0.90 s" };
    i.stepTitle = L"アセットを読み込み中";
    i.stepDetail = L"8,536 / 12,480 件 · スクリプト 214";
    for (int k = 0; k < 5; ++k)
    {
        sp::SplashStepCell c;
        wchar_t no[8]; std::swprintf(no, 8, L"%02d", k + 1);
        c.no = no; c.name = sp::GaugeStepName(false, false, k);
        if (k < 3) c.sec = k == 0 ? 0.26 : (k == 1 ? 0.44 : 0.96);
        i.steps.push_back(c);
    }
    i.stepCur = 3;
    i.progress = 0.684;
    i.fontFile = fontFile;
    return i;
}

bool Render(sp::GaugeSurface& surf, const sp::GaugeFrame& f, const sp::SplashInfo& info, Image& out)
{
    if (!surf.Draw(f, info)) return false;
    out.w = surf.Width(); out.h = surf.Height();
    out.bgra.resize(static_cast<size_t>(out.w) * out.h * 4);
    return surf.CopyPixels(out.bgra.data(), out.w * 4);
}

constexpr double kKeyMs[10] = { 0, 148, 268, 834, 1110, 1543, 1585, 1628, 1748, 2148 };
constexpr float kDpis[3] = { 1.0f, 1.5f, 2.0f };

std::string KeyName(const char* prefix, double ms, float dpi)
{
    char b[64];
    std::snprintf(b, sizeof(b), "%s_%04d_dpi%02d.png", prefix, static_cast<int>(ms), static_cast<int>(dpi * 10 + 0.5f));
    return b;
}

sp::SplashInfo FrameInfo(const std::wstring& font, const sp::GaugeFrame& f)
{
    sp::SplashInfo inf = HeroInfo(font);
    inf.drawingNo = L"UN-0.9.3";
    inf.progress = f.locked ? 1.0 : 0.684;
    if (f.locked) { inf.stepTitle = L"校正完了"; inf.stepDetail = L"すべての工程が完了しました"; }
    return inf;
}

// ---------------------------------------------------------------- (1) 純ロジック
void Test_Pure()
{
    using namespace sp;
    // 光の方位角: うなり（108〜600ms）で A0 から +40 度まで単調。108 より前は動かず、600 より後ろ（ロック前）は止まる。周期的な変調は無い。
    {
        CHECK(mt::LightAzimuthDeg(0.0, 0.0) == mt::kAzimuthStartDeg);
        CHECK(mt::LightAzimuthDeg(mt::kHumStartMs, 0.0) == mt::kAzimuthStartDeg);
        CHECK(std::abs(mt::LightAzimuthDeg(mt::kHumEndMs, 0.0) - (mt::kAzimuthStartDeg + mt::kHumSwingDeg)) < 1e-9);
        CHECK(mt::LightAzimuthDeg(1500.0, 0.0) == mt::LightAzimuthDeg(mt::kHumEndMs, 0.0));
        double prev = -1e9;
        for (double t = 0.0; t <= 3750.0; t += 1000.0 / 240.0)
        {
            // タイムラインの時刻から、その絵の bellT（スイープ 1,648〜1,848）を出す（GaugeFrame と同じ）
            const GaugeFrame f = EvaluateGauge(GaugePath::Fast, t, 0.f);
            const double a = mt::LightAzimuthDeg(static_cast<double>(f.timelineMs), static_cast<double>(f.bellT));
            CHECK_MSG(a >= prev - 1e-9, "方位角が戻った t=%.1f", t);
            prev = a;
        }
        CHECK(std::abs(mt::LightAzimuthDeg(2000.0, 1.0) - (mt::kAzimuthStartDeg + mt::kHumSwingDeg + mt::kSweepSwingDeg)) < 1e-9);
        // スイープの途中（bellT = 0.5）は、スイープの中心角に合わせて半分
        CHECK(std::abs(mt::LightAzimuthDeg(1700.0, 0.5) - (mt::kAzimuthStartDeg + mt::kHumSwingDeg + mt::kSweepSwingDeg * 0.5)) < 1e-9);
    }
    // 視差: 1.5px から 0 へ単調。ロックで 0。4 層とも 1.5px を超えない
    {
        CHECK(std::abs(mt::ParallaxAmount(0.0) - 1.5) < 1e-12);
        CHECK(mt::ParallaxAmount(calibrate::kLockMs) == 0.0 && mt::ParallaxAmount(3000.0) == 0.0);
        double prev = 1e9;
        for (double t = 0.0; t <= 2500.0; t += 5.0)
        {
            const double a = mt::ParallaxAmount(t);
            CHECK_MSG(a <= prev + 1e-12 && a >= 0.0, "視差が増えた t=%.0f", t);
            prev = a;
            for (int l = 0; l < 4; ++l) CHECK(mt::ParallaxPx(t, static_cast<mt::ParallaxLayer>(l)) <= 1.5 + 1e-12);
        }
        CHECK(mt::kParallaxDepth[0] > mt::kParallaxDepth[1] && mt::kParallaxDepth[1] > mt::kParallaxDepth[2] && mt::kParallaxDepth[2] > mt::kParallaxDepth[3] && mt::kParallaxDepth[3] > 0.0);
    }
    // 指針の影: 高さに比例して σ 0.6〜2.0px、ずれ 1〜3px
    {
        const mt::ShadowParams lo = mt::NeedleShadow(0.0), hi = mt::NeedleShadow(1.0), mid = mt::NeedleShadow(0.5);
        CHECK(std::abs(lo.sigmaPx - 0.6) < 1e-12 && std::abs(hi.sigmaPx - 2.0) < 1e-12);
        CHECK(std::abs(lo.offsetPx - 1.0) < 1e-12 && std::abs(hi.offsetPx - 3.0) < 1e-12);
        CHECK(std::abs(mid.sigmaPx - 1.3) < 1e-12 && std::abs(mid.offsetPx - 2.0) < 1e-12);
        CHECK(mt::NeedleShadow(-3.0).sigmaPx == lo.sigmaPx && mt::NeedleShadow(9.0).sigmaPx == hi.sigmaPx);   // 範囲の外は丸める
        CHECK(mt::NeedleHeight(0.0) == 1.0 && mt::NeedleHeight(calibrate::kLockMs) == 1.0 && mt::NeedleHeight(calibrate::kLockMs + mt::kNeedleSettleMs) == 0.0);
        double prev = 2.0;
        for (double t = 0.0; t <= 2500.0; t += 5.0) { const double h = mt::NeedleHeight(t); CHECK(h <= prev + 1e-12); prev = h; }
    }
    // HDR: 上限 min(MaxLuminance, 300nit) / 80。SDR の白レベルより暗くしない（SDR の白は 80nit 以上の倍率）
    {
        CHECK(std::abs(mt::HdrSpecularPeakScRgb(1000.0, 1.0) - 3.75) < 1e-12);     // 300nit / 80
        CHECK(std::abs(mt::HdrSpecularPeakScRgb(200.0, 1.0) - 2.5) < 1e-12);       // min(200, 300) / 80
        CHECK(std::abs(mt::HdrSpecularPeakScRgb(0.0, 1.0) - 3.75) < 1e-12);        // 取れないときは 300nit
        CHECK(mt::HdrSpecularPeakScRgb(1000.0, 5.0) >= 5.0);                       // SDR の白が 400nit（倍率 5）なら、それを下回らない
    }
    // 絵の質の名前
    {
        sp::SplashStyle s = sp::SplashStyle::Rich;
        CHECK(mt::ParseStyleName("standard", s) && s == sp::SplashStyle::Standard);
        CHECK(mt::ParseStyleName("RICH", s) && s == sp::SplashStyle::Rich);
        CHECK(!mt::ParseStyleName("classic", s) && !mt::ParseStyleName(nullptr, s) && !mt::ParseStyleName("", s));
        CHECK(std::string(mt::StyleName(sp::SplashStyle::Rich)) == "rich" && std::string(mt::StyleName(sp::SplashStyle::Standard)) == "standard");
        // コマンドライン > 環境変数。classic / gauge は質の指定ではない
        sp::SplashStyle o = sp::SplashStyle::Rich;
        CHECK(sp::ParseSplashStyleOverride(L"DX12Engine.exe --splash-style standard", L"", o) && o == sp::SplashStyle::Standard);
        o = sp::SplashStyle::Standard;
        CHECK(sp::ParseSplashStyleOverride(L"DX12Engine.exe --splash-style=rich", L"standard", o) && o == sp::SplashStyle::Rich);
        o = sp::SplashStyle::Rich;
        CHECK(sp::ParseSplashStyleOverride(L"DX12Engine.exe", L"Standard", o) && o == sp::SplashStyle::Standard);
        o = sp::SplashStyle::Rich;
        CHECK(!sp::ParseSplashStyleOverride(L"DX12Engine.exe --splash-style gauge", L"classic", o) && o == sp::SplashStyle::Rich);
        CHECK(!sp::ParseSplashStyleOverride(L"DX12Engine.exe", L"", o));
    }
    // 使う色は GG のトークンだけ（黄は無い）。トークン外の色の検査の「リッチ」用の許可集合は、ここから足す（数値を Python に書かない）
    {
        const sp::GaugeColors& c = sp::kGaugeColors;
        CHECK(mt::kRichLightColor.Rgb() == c.t1.Rgb() && mt::kRichShadowColor.Rgb() == c.groove.Rgb());
        CHECK(!IsYellow(mt::kRichLightColor.r, mt::kRichLightColor.g, mt::kRichLightColor.b));
        CHECK(!IsYellow(mt::kRichShadowColor.r, mt::kRichShadowColor.g, mt::kRichShadowColor.b));
    }
}

// ---------------------------------------------------------------- (2)(3) 描画
void Test_Render(const fs::path& root, bool updateGolden, const fs::path& dumpDir)
{
    using namespace sp;
    const std::wstring font = SplashFontPath((root / "assets").wstring());
    CHECK(!font.empty());
    const fs::path goldenDir = root / "tests" / "golden" / "splash";
    const fs::path richDir = goldenDir / "rich";
    fs::create_directories(richDir);
    const GaugeLayout lay = PickGaugeLayout(1e9, 1e9);   // 段階 L

    for (float dpi : kDpis)
    {
        GaugeSurface std_, rich;
        if (!std_.Init(dpi, lay, true) || !rich.Init(dpi, lay, true)) { CHECK_MSG(false, "Init"); continue; }
        CHECK(!std_.IsRich());                     // 既定は標準（質感の層を通らない）
        rich.SetRich(true);
        CHECK(rich.IsRich());
        long yellowStd = 0, yellowRich = 0;
        for (double ms : kKeyMs)
        {
            const GaugeFrame f = EvaluateGauge(GaugePath::Fast, ms, 0.f);
            const SplashInfo inf = FrameInfo(font, f);
            Image a, a2, b, b2;
            CHECK(Render(std_, f, inf, a));
            CHECK(Render(rich, f, inf, b));
            CHECK(Render(rich, f, inf, b2));
            CHECK_MSG(b.bgra == b2.bgra, "リッチの決定論 t=%.0f dpi=%.1f", ms, dpi);
            // 「標準」: 既存のゴールデン（BD3）と画素で一致する
            Image gold;
            if (ReadPng(goldenDir / KeyName("kf", ms, dpi), gold))
            {
                double mean, mb;
                Compare(a, gold, mean, mb);
                CHECK_MSG(mean == 0.0 && mb == 0.0, "標準がゴールデンと一致しない t=%.0f dpi=%.1f mean=%.4f block=%.3f", ms, dpi, mean, mb);
            }
            else CHECK_MSG(false, "標準のゴールデンが読めない t=%.0f dpi=%.1f", ms, dpi);
            // 「リッチ」: 黄を足さない
            yellowStd = YellowCount(a); yellowRich = YellowCount(b);
            CHECK_MSG(yellowRich <= yellowStd + yellowStd / 20 + 8, "リッチが黄を増やした t=%.0f dpi=%.1f 標準=%ld リッチ=%ld", ms, dpi, yellowStd, yellowRich);
            const double ratio = static_cast<double>(yellowRich) / (static_cast<double>(b.w) * b.h);
            CHECK_MSG(ratio <= kGaugeYellowPixelRatioMax, "黄の画素比 %.4f t=%.0f dpi=%.1f", ratio, ms, dpi);
            // 文字盤が出てからは、標準と違う絵になる（質感の層が働いている）
            if (ms >= 834)
            {
                double mean, mb;
                Compare(a, b, mean, mb);
                CHECK_MSG(mean > 0.02, "リッチが標準と同じ t=%.0f dpi=%.1f mean=%.4f", ms, dpi, mean);
            }
            const fs::path gp = richDir / KeyName("kfr", ms, dpi);
            if (!dumpDir.empty()) { fs::create_directories(dumpDir); WritePng(dumpDir / KeyName("kfr", ms, dpi), b); WritePng(dumpDir / KeyName("kfs", ms, dpi), a); }
            if (updateGolden) { CHECK(WritePng(gp, b)); continue; }
            Image g;
            if (!ReadPng(gp, g)) { CHECK_MSG(false, "リッチのゴールデンが読めない: %s", gp.string().c_str()); continue; }
            double mean, mb;
            Compare(b, g, mean, mb);
            CHECK_MSG(mean <= 1.0 && mb <= 24.0, "リッチ t=%.0f dpi=%.1f mean=%.3f maxBlock=%.2f", ms, dpi, mean, mb);
        }
        CHECK(rich.MaterialReady());
        // 静的な層のキャッシュを壊さない（焼き直しは 1 回）。効果のグラフは Init の 1 回だけ（毎フレーム作り直さない）
        CHECK_MSG(rich.StaticBakeCount() == 1, "静的な層の焼き直し %u 回", rich.StaticBakeCount());
        CHECK_MSG(rich.MaterialGraphBuilds() == 1, "効果のグラフの作成 %u 回（1 回のはず）", rich.MaterialGraphBuilds());
        CHECK(std_.StaticBakeCount() == 1);
        // DPI の変更では作り直す（1 回増える）
        if (dpi == 1.0f)
        {
            CHECK(rich.OnDpiChanged(1.5f));
            const GaugeFrame f = EvaluateGauge(GaugePath::Fast, 1628.0, 0.f);
            Image im;
            CHECK(Render(rich, f, FrameInfo(font, f), im));
            CHECK_MSG(rich.MaterialGraphBuilds() == 2, "DPI の変更後の作成 %u 回", rich.MaterialGraphBuilds());
            CHECK_MSG(rich.StaticBakeCount() == 2, "DPI の変更後の焼き直し %u 回", rich.StaticBakeCount());
        }
        (void)yellowStd; (void)yellowRich;
    }
}

// 段階 M / S（数字の無い段階。刻印の層は使わない）でも、リッチが描ける・標準と違う・黄を足さない
void Test_Tiers(const fs::path& root)
{
    using namespace sp;
    const std::wstring font = SplashFontPath((root / "assets").wstring());
    for (const GaugeTier t : { GaugeTier::M, GaugeTier::S })
    {
        GaugeLayout lay;
        lay.tier = t;
        lay.geo = MakeGaugeGeo(t);
        GaugeSurface a, b;
        if (!a.Init(1.5f, lay, true) || !b.Init(1.5f, lay, true)) { CHECK_MSG(false, "Init(tier)"); continue; }
        b.SetRich(true);
        for (double ms : { 834.0, 1628.0, 2148.0 })
        {
            const GaugeFrame f = EvaluateGauge(GaugePath::Fast, ms, 0.f);
            Image ia, ib;
            CHECK(Render(a, f, FrameInfo(font, f), ia));
            CHECK(Render(b, f, FrameInfo(font, f), ib));
            double mean, mb;
            Compare(ia, ib, mean, mb);
            CHECK_MSG(mean > 0.005, "段階 %d のリッチが標準と同じ t=%.0f", static_cast<int>(t), ms);
            CHECK_MSG(YellowCount(ib) <= YellowCount(ia) + YellowCount(ia) / 20 + 8, "段階 %d のリッチが黄を増やした", static_cast<int>(t));
        }
        CHECK(b.MaterialReady());
    }
}

// ---------------------------------------------------------------- HDR（FP16 + scRGB）
float HalfToFloat(std::uint16_t h)
{
    const int s = (h >> 15) & 1, e = (h >> 10) & 0x1f, m = h & 0x3ff;
    float v;
    if (e == 0) v = std::ldexp(static_cast<float>(m), -24);
    else if (e == 31) v = m ? std::nanf("") : INFINITY;
    else v = std::ldexp(static_cast<float>(m | 0x400), e - 25);
    return s ? -v : v;
}
float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// SDR の部分（鏡面の外）は SDR の白レベルの倍率のまま（暗くならない）。鏡面（ベゼルの環の中）だけ、SDR の白を超えてよく、上限（min(MaxLuminance, 300nit)/80）を超えない。
void Test_Hdr(const fs::path& root)
{
    using namespace sp;
    const std::wstring font = SplashFontPath((root / "assets").wstring());
    const GaugeLayout lay = PickGaugeLayout(1e9, 1e9);
    const float white = 2.0f;                                                       // SDR の白レベル 160nit
    const float peak = static_cast<float>(mt::HdrSpecularPeakScRgb(600.0, white));  // min(600, 300) / 80 = 3.75
    const GaugeFrame f = EvaluateGauge(GaugePath::Fast, 2000.0, 0.f);
    const SplashInfo inf = FrameInfo(font, f);

    GaugeSurface sdr, hdr;
    if (!sdr.Init(1.0f, lay, true) || !hdr.Init(1.0f, lay, true)) { CHECK_MSG(false, "Init"); return; }
    sdr.SetRich(true);
    hdr.SetRich(true);
    if (!hdr.BindSwapChain(true, white, peak)) { std::printf("SKIP hdr swapchain: %s\n", hdr.LastError().c_str()); return; }
    CHECK(hdr.IsHdr());
    Image ref;
    CHECK(Render(sdr, f, inf, ref));
    CHECK(hdr.Draw(f, inf));
    const int W = hdr.Width(), H = hdr.Height();
    std::vector<std::uint16_t> half(static_cast<size_t>(W) * H * 4);
    CHECK(hdr.DebugReadBackbuffer(half.data(), W * 8));
    const GaugeGeo& g = lay.geo;
    const float lin1 = SrgbToLinear(kGaugeColors.t1.r / 255.f);
    double maxErrSdrPart = 0.0, maxRing = 0.0;
    long checked = 0;
    for (int y = 0; y < H; y += 3)
        for (int x = 0; x < W; x += 3)
        {
            const size_t i = (static_cast<size_t>(y) * W + x) * 4;
            const double dx = x + 0.5 - g.dcx, dy = y + 0.5 - g.dcy, r = std::sqrt(dx * dx + dy * dy);
            const bool inRing = r >= g.rBezel - 12.0 && r <= g.rBezel + 1.0;
            const bool inDisc = r <= g.rBezel + 30.0;   // ベゼル・文字盤・刻印・ガラスの外へ余白
            if (inRing)
            {
                for (int c = 0; c < 3; ++c) maxRing = std::max(maxRing, static_cast<double>(HalfToFloat(half[i + static_cast<size_t>(c)])));
                continue;
            }
            if (inDisc) continue;
            // 文字盤の外（右の文字・表題欄・方眼）は鏡面を通らない: 8bit の絵の sRGB → 線形 x 白レベルと一致する（暗くならない）
            for (int c = 0; c < 3; ++c)
            {
                const float want = SrgbToLinear(ref.bgra[i + static_cast<size_t>(c)] / 255.f) * white;
                const float got = HalfToFloat(half[i + static_cast<size_t>(2 - c)]);
                maxErrSdrPart = std::max(maxErrSdrPart, static_cast<double>(std::fabs(want - got)));
            }
            ++checked;
        }
    CHECK(checked > 1000);
    CHECK_MSG(maxErrSdrPart < 0.02, "HDR で SDR の部分が白レベルの倍率と合わない（暗くなっている? 最大差 %.4f）", maxErrSdrPart);
    CHECK_MSG(maxRing > static_cast<double>(white * lin1) * 1.05, "鏡面が SDR の白を超えていない（環の最大 %.3f / SDR の白 %.3f）", maxRing, static_cast<double>(white * lin1));
    CHECK_MSG(maxRing <= static_cast<double>(peak) * 1.02, "鏡面が上限を超えた（環の最大 %.3f / 上限 %.3f）", maxRing, static_cast<double>(peak));
    std::printf("  HDR: 環の最大 %.3f（SDR の白 %.3f / 上限 %.3f）。SDR の部分の最大差 %.4f\n", maxRing, static_cast<double>(white * lin1), static_cast<double>(peak), maxErrSdrPart);
}

// 周期的な明滅の検査（BA-4: 0.3〜5Hz の輝度の振動）: ベゼルの環の平均輝度の時系列（60fps）が、0.3〜5Hz の周期的な振動を持たない。
// 光の方位角は単調にしか動かさないので、環の輝度は高々なだらかな山を作るだけ。局所的な極値の数で見張る（上下を繰り返す明滅は極値が増える）。
void Test_NoFlicker(const fs::path& root)
{
    using namespace sp;
    const std::wstring font = SplashFontPath((root / "assets").wstring());
    const GaugeLayout lay = PickGaugeLayout(1e9, 1e9);
    GaugeSurface rich;
    if (!rich.Init(1.0f, lay, true)) { CHECK_MSG(false, "Init"); return; }
    rich.SetRich(true);
    std::vector<double> series;
    const GaugeGeo& g = lay.geo;
    for (double t = 700.0; t <= 1600.0; t += 1000.0 / 60.0)   // 文字盤が出て、うなりが落ち着いたあとロックの前まで（方位角は止まっている）
    {
        const GaugeFrame f = EvaluateGauge(GaugePath::Fast, t, 0.f);
        Image im;
        CHECK(Render(rich, f, FrameInfo(font, f), im));
        double sum = 0; long n = 0;
        for (int y = 0; y < im.h; ++y)
            for (int x = 0; x < im.w; ++x)
            {
                const double dx = x + 0.5 - g.dcx, dy = y + 0.5 - g.dcy, r = std::sqrt(dx * dx + dy * dy);
                if (r < g.rBezel - 11.0 || r > g.rBezel) continue;
                const size_t i = (static_cast<size_t>(y) * im.w + x) * 4;
                sum += 0.2126 * im.bgra[i + 2] + 0.7152 * im.bgra[i + 1] + 0.0722 * im.bgra[i];
                ++n;
            }
        series.push_back(n ? sum / static_cast<double>(n) : 0.0);
    }
    // 方位角が止まっている区間では、環の輝度は（指針が回って目盛りが点灯しても）ほぼ一定。振幅が平均の 2% 以内（0.3〜5Hz の明滅は数十 % の振幅で起きる）
    const double mn = *std::min_element(series.begin(), series.end()), mx = *std::max_element(series.begin(), series.end());
    CHECK_MSG(mx - mn <= mx * 0.02, "環の輝度が動いている min=%.3f max=%.3f", mn, mx);
    // うなりの区間（108〜600ms）の環の輝度: 単調な方位角で動くだけ。極値の数（ヒステリシス 0.1）が 2 以下
    series.clear();
    for (double t = 148.0; t <= 700.0; t += 1000.0 / 60.0)
    {
        const GaugeFrame f = EvaluateGauge(GaugePath::Fast, t, 0.f);
        Image im;
        CHECK(Render(rich, f, FrameInfo(font, f), im));
        double sum = 0; long n = 0;
        for (int y = 0; y < im.h; ++y)
            for (int x = 0; x < im.w; ++x)
            {
                const double dx = x + 0.5 - g.dcx, dy = y + 0.5 - g.dcy, r = std::sqrt(dx * dx + dy * dy);
                if (r < g.rBezel - 11.0 || r > g.rBezel) continue;
                const size_t i = (static_cast<size_t>(y) * im.w + x) * 4;
                sum += 0.2126 * im.bgra[i + 2] + 0.7152 * im.bgra[i + 1] + 0.0722 * im.bgra[i];
                ++n;
            }
        series.push_back(n ? sum / static_cast<double>(n) : 0.0);
    }
    int extrema = 0;
    double last = series.front(), dir = 0.0;
    for (double v : series)
    {
        const double d = v - last;
        if (std::abs(d) < 0.1) continue;
        const double nd = d > 0 ? 1.0 : -1.0;
        if (dir != 0.0 && nd != dir) ++extrema;
        dir = nd;
        last = v;
    }
    CHECK_MSG(extrema <= 2, "うなりの区間の環の輝度の極値 %d 個", extrema);
}

// ---------------------------------------------------------------- (4) GPU の増分
void Test_GpuCost(const fs::path& root)
{
    using namespace sp;
    const std::wstring font = SplashFontPath((root / "assets").wstring());
    const GaugeLayout lay = PickGaugeLayout(1e9, 1e9);
    GaugeSurface std_, rich;
    if (!std_.Init(2.0f, lay, false) || !rich.Init(2.0f, lay, false)) { CHECK_MSG(false, "Init"); return; }
    if (std_.UsedWarp() || rich.UsedWarp()) { std::printf("  GPU の増分: ハードウェアのアダプタが無い（WARP では計らない）ので省略\n"); return; }
    rich.SetRich(true);
    CHECK(std_.EnableGpuTiming(true) && rich.EnableGpuTiming(true));
    auto measure = [&](GaugeSurface& s, double t0, double dt) {
        std::vector<double> v;
        for (int i = 0; i < 90; ++i)
        {
            const GaugeFrame f = EvaluateGauge(GaugePath::Fast, t0 + i * dt, 0.f);
            Image im;
            if (!Render(s, f, FrameInfo(font, f), im)) { CHECK(false); break; }
            const double ms = s.LastGpuMs();
            if (i >= 10 && ms >= 0.0) v.push_back(ms);
        }
        std::sort(v.begin(), v.end());
        return v.empty() ? -1.0 : v[v.size() / 2];
    };
    struct Range { const char* name; double t0, dt; };
    const Range ranges[3] = { { "hum 108-600", 108.0, 5.5 }, { "trail 700-1350", 700.0, 7.2 }, { "sweep 1648-1848", 1648.0, 2.2 } };
    for (const Range& rg : ranges)
    {
        const double a = measure(std_, rg.t0, rg.dt), b = measure(rich, rg.t0, rg.dt);
        std::printf("  GPU (dpi 2.0, 3200x1800, %s): 標準 %.3f ms / リッチ %.3f ms / 増分 %.3f ms\n", rg.name, a, b, b - a);
        CHECK_MSG(a >= 0.0 && b >= 0.0, "GPU の時間が読めない");
        CHECK_MSG(b - a <= 0.6, "GPU の増分 %.3f ms > 0.6 ms (%s)", b - a, rg.name);
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: SplashMaterialTests <repo-root> [--update-golden] [--dump <dir>] [--gpu-timing]\n"); return 2; }
    const fs::path root = argv[1];
    sp::SetUiV2Pref(false);   // v3.8.0: UI v2 が既定。このテストは従来の（標準・ゴールデンの）見た目を見る
    bool update = false;
    fs::path dump;
    bool gpuTiming = false;
    for (int i = 2; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--gpu-timing") == 0) gpuTiming = true;
        else if (std::strcmp(argv[i], "--update-golden") == 0) update = true;
        else if (std::strcmp(argv[i], "--dump") == 0 && i + 1 < argc) dump = argv[++i];
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (gpuTiming)
    {
        // GPU の増分の測定だけ（実 GPU を使うので ctest は別エントリ SplashMaterialGpuTiming・LABELS gpu）
        Test_GpuCost(root);
    }
    else
    {
        Test_Pure();
        Test_Render(root, update, dump);
        if (!update)
        {
            Test_NoFlicker(root);
            Test_Tiers(root);
            Test_Hdr(root);
        }
    }
    if (g_fail) { std::printf("SplashMaterialTests: %d 件失敗\n", g_fail); return 1; }
    std::printf("SplashMaterialTests: OK\n");
    return 0;
}
