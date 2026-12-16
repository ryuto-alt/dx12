#include "core/SplashGaugeRenderer.h"

#include <Windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite_3.h>
#include <dxgi1_4.h>
#include <d2d1effects_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <functional>
#include <unordered_map>

#include "core/SplashBrandGeometry.h"
#include "core/SplashCommon.h"
#include "core/SplashDiag.h"
#include "core/SplashInfoText.h"
#include "core/SplashFonts.h"
#include "core/SplashHandoff.h"
#include "core/SplashMaterialLayer.h"

#include <filesystem>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dxguid.lib")

namespace dx12e::splash
{
using Microsoft::WRL::ComPtr;

namespace
{
namespace brand = uno::brand;
namespace L = gauge_layout;

D2D1_COLOR_F Col(const GaugeRgba& c, double alpha = 1.0)
{
    return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, static_cast<float>(c.a / 255.0 * alpha));
}
float F(double v) { return static_cast<float>(v); }

// 起動画面の文字（等幅 Light 1 本。Uno Splash Mono = PlemolJP Light のサブセット）。実寸は DIP。
// 文字は段階 M / S でも小さくしない（最小: 等幅 11 / 和文 12）。
struct TextSpec
{
    float size;        // DIP
    float lineH;       // 行の高さ DIP
    float trackEm;     // 字間（em）
    bool bold = false; // UI v2 のみ。太め（SemiBold）。OFF の経路は false のまま
};

// 点（brand::Pt）の配列から閉じた多角形の図形を足す
void AddPoly(ID2D1GeometrySink* sink, const brand::Pt* pts, size_t n)
{
    if (n < 3) return;
    sink->BeginFigure(D2D1::Point2F(pts[0].x, pts[0].y), D2D1_FIGURE_BEGIN_FILLED);
    for (size_t i = 1; i < n; ++i) sink->AddLine(D2D1::Point2F(pts[i].x, pts[i].y));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}
template <size_t N> void AddPolyArr(ID2D1GeometrySink* sink, const brand::Pt (&a)[N]) { AddPoly(sink, a, N); }

const wchar_t kFontFamilyCustom[] = L"Uno Splash Mono";
} // namespace

// ===========================================================================
// GaugeRenderer
// ===========================================================================
struct GaugeRenderer::Impl
{
    ID2D1DeviceContext* dc = nullptr;
    IDWriteFactory* dw = nullptr;
    float dpi = 1.0f;
    GaugeLayout layout = PickGaugeLayout(1e9, 1e9);
    std::string err;
    int pxW = 0, pxH = 0;
    unsigned bakes = 0;

    ComPtr<ID2D1SolidColorBrush> solid;
    ComPtr<ID2D1StrokeStyle> dash, roundJoin;
    ComPtr<ID2D1RadialGradientBrush> radBig, radSmall;
    ComPtr<ID2D1PathGeometry> markU, wordmark, needle;
    ComPtr<ID2D1GeometryGroup> hubGroup;
    ComPtr<ID2D1Bitmap1> layerBg, layerGrid, layerDial, layerUi;
    bool layersDirty = true;
    bool v2 = false;             // UI v2（A+）の見た目（方眼・トンボ・中心線なし、平らな地、黄の弧）。Init で UiV2Requested() を読む
    std::uint64_t uiKey = 0;    // 静的な UI の層の作り直しの鍵
    GaugeColors pal = kGaugeColors;   // 今の色。既定はトークンのまま。配布ゲーム（SplashInfo::hasAccent）だけが accent を差し替える（W2-GR1）

    // 書体
    SplashFontSet fonts;                       // メモリから読んだ Uno Splash Mono + システムのフォールバック（BD10）
    ComPtr<IDWriteFontCollection1> collection; // fonts のコレクション（無ければ null = システム書体）
    std::wstring family = L"Consolas";
    std::wstring triedFontFile;
    std::unordered_map<std::wstring, ComPtr<IDWriteTextFormat>> formats;
    std::unordered_map<std::wstring, ComPtr<IDWriteTextLayout>> layouts;

    // 表題欄の固定幅（静的な UI の層と動く値で共有する）
    std::vector<float> cellW;
    float blockX0 = 0.f, blockY0 = 0.f, blockH = 0.f;

    float Sc() const { return dpi * layout.fit; }
    const GaugeGeo& G() const { return layout.geo; }

    bool Init(ID2D1DeviceContext* d, IDWriteFactory* w, float dpiScale);
    bool BuildGeometries();
    void LoadFont(const std::wstring& file);
    void ResetFonts() { formats.clear(); layouts.clear(); }
    IDWriteTextFormat* Format(float size, float lineH, bool bold = false);
    bool RenderV2(const GaugeFrame& f, const SplashInfo& info);   // UI v2（A+）の描き方（見本 aplus/splash.png・loading.png）
    IDWriteTextLayout* Layout(const std::wstring& s, const TextSpec& ts, float maxW, DWRITE_TEXT_ALIGNMENT al);
    float TextW(const std::wstring& s, const TextSpec& ts);
    float Baseline(const std::wstring& s, const TextSpec& ts);
    void Text(const std::wstring& s, const TextSpec& ts, float x, float y, const GaugeRgba& c, double a = 1.0,
              float maxW = 2000.f, DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING);

    void Line(float x0, float y0, float x1, float y1, const GaugeRgba& c, double a, float w, ID2D1StrokeStyle* ss = nullptr);
    void Polar(float x, float y, double ang, float r, float& ox, float& oy) const
    {
        const double a = ang * kPi / 180.0;
        ox = x + static_cast<float>(std::sin(a) * r);
        oy = y - static_cast<float>(std::cos(a) * r);
    }

    TextSpec Ts(float size, float trackEm = 0.f, float minSize = 11.f, float lineMul = 1.4f) const
    {
        const float k = G().k;
        const float s = std::max(size * k, std::min(size, minSize));
        return TextSpec{ s, s * lineMul, trackEm };
    }

    bool NeedBake(const SplashInfo& info);
    bool BakeLayer(ComPtr<ID2D1Bitmap1>& bmp, const std::function<void()>& draw);
    bool BakeAll(const SplashInfo& info);
    void DrawBg();
    void DrawGrid();
    void DrawDialStatic();
    void DrawUiStatic(const SplashInfo& info);
    void ComputeCells(const SplashInfo& info);

    void DrawLabels(double alpha);
    void DrawDynamic(const GaugeFrame& f, const GaugeReveal& rv, const SplashInfo& info);
    void DrawTicks(std::uint32_t lit, double alpha, const GaugeFrame& f);
    void DrawBezelSweep(const GaugeFrame& f);
    // スイープの弧（2 度刻みの固定の格子）のジオメトリのキャッシュ。[リング 0/1][格子の番号]
    ComPtr<ID2D1PathGeometry> sweepGeo[2][180];
    float sweepCx = -1.f, sweepCy = -1.f, sweepR = -1.f, sweepRIn = -1.f;
    void DrawUiDynamic(const GaugeFrame& f, const GaugeReveal& rv, const SplashInfo& info);
    void DrawLayer(ID2D1Bitmap1* bmp, double opacity);
    bool Render(const GaugeFrame& f, const SplashInfo& info);
    bool RenderFlight(const GaugeFrame& f, float offX, float offY);
    int trailLimit = gauge::kTrailMaxLines;

    // ---- 「リッチ」の質感の層（W2 BD-B8）。rich が false の間は、下のメンバに 1 度も触れない（「標準」はビット一致）。
    bool rich = false;
    bool hdrSpec = false;                  // FP16（BD-B3）: 鏡面は 8bit へ描かず、DrawHdrSpecular が scRGB へ足す
    float hdrPeak = 1.0f;                  // 鏡面の上限（scRGB。min(MaxLuminance, 300nit) / 80）
    material::MaterialLayer mat;
    std::wstring materialDir;
    D2D1_MATRIX_3X2_F dialXf = D2D1::Matrix3x2F::Identity();    // 文字盤（目盛り・数字・軌跡）の変換 = Scale(Sc) + 視差
    D2D1_MATRIX_3X2_F handsXf = D2D1::Matrix3x2F::Identity();   // 指針・ハブ・残像の変換
    float curAz = 0.f, curHeight = 1.f;
    float handsOffX = 0.f, handsOffY = 0.f;                     // 物理 px
    float lastAz = 0.f, lastBezelOp = 0.f, lastEngraveOp = 0.f, lastDialOffX = 0.f, lastDialOffY = 0.f;
    void BuildMaterial();
};

static std::uint64_t HashStr(std::uint64_t h, const std::wstring& s)
{
    for (wchar_t c : s) { h ^= static_cast<std::uint64_t>(c); h *= 1099511628211ull; }
    h ^= 0xFFull; h *= 1099511628211ull;
    return h;
}

bool GaugeRenderer::Impl::Init(ID2D1DeviceContext* d, IDWriteFactory* w, float dpiScale)
{
    dc = d; dw = w;
    v2 = UiV2Requested();
    // 弧のジオメトリは作った factory に属するので、別の dc で Init し直したら捨てる
    for (auto& row : sweepGeo) for (auto& p : row) p.Reset();
    sweepCx = sweepCy = sweepR = sweepRIn = -1.f;
    dpi = dpiScale < 0.5f ? 1.0f : (dpiScale > 4.0f ? 4.0f : dpiScale);
    if (FAILED(dc->CreateSolidColorBrush(Col(kGaugeColors.t1), &solid))) { err = "CreateSolidColorBrush"; return false; }
    ComPtr<ID2D1Factory> fac;
    dc->GetFactory(&fac);
    {
        const float dashes[4] = { 12.f, 3.f, 2.f, 3.f };
        D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10.f, D2D1_DASH_STYLE_CUSTOM, 0.f);
        if (FAILED(fac->CreateStrokeStyle(sp, dashes, 4, &dash))) { err = "CreateStrokeStyle(dash)"; return false; }
        D2D1_STROKE_STYLE_PROPERTIES rj = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_ROUND);
        if (FAILED(fac->CreateStrokeStyle(rj, nullptr, 0, &roundJoin))) { err = "CreateStrokeStyle(round)"; return false; }
    }
    if (!BuildGeometries()) return false;
    layersDirty = true;
    return true;
}

bool GaugeRenderer::Impl::BuildGeometries()
{
    ComPtr<ID2D1Factory> fac;
    dc->GetFactory(&fac);
    // 主マークの U（100 グリッド → 文字盤の中心へ。K 倍）
    {
        if (FAILED(fac->CreatePathGeometry(&markU))) { err = "CreatePathGeometry(U)"; return false; }
        ComPtr<ID2D1GeometrySink> s;
        if (FAILED(markU->Open(&s))) return false;
        AddPolyArr(s.Get(), brand::kMarkU_L2);
        if (FAILED(s->Close())) return false;
    }
    // ワードマーク（キャップ 100。O は外周と内周を ALTERNATE で）
    {
        if (FAILED(fac->CreatePathGeometry(&wordmark))) { err = "CreatePathGeometry(wm)"; return false; }
        ComPtr<ID2D1GeometrySink> s;
        if (FAILED(wordmark->Open(&s))) return false;
        s->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
        AddPolyArr(s.Get(), brand::kWmStd_0_U);
        AddPolyArr(s.Get(), brand::kWmStd_1_N);
        AddPolyArr(s.Get(), brand::kWmStd_2_O_Outer);
        AddPolyArr(s.Get(), brand::kWmStd_2_O_Inner);
        AddPolyArr(s.Get(), brand::kWmStd_3_E);
        AddPolyArr(s.Get(), brand::kWmStd_4_N);
        AddPolyArr(s.Get(), brand::kWmStd_5_G);
        AddPolyArr(s.Get(), brand::kWmStd_6_I);
        AddPolyArr(s.Get(), brand::kWmStd_7_N);
        AddPolyArr(s.Get(), brand::kWmStd_8_E);
        if (FAILED(s->Close())) return false;
    }
    // 指針（ハブを原点、真上 = -y。長さは rTickOut - 6、根元はピン穴の外）。段階ごとに寸法が違うので BakeAll で作り直す
    return true;
}

// ---------------------------------------------------------------- 書体

void GaugeRenderer::Impl::LoadFont(const std::wstring& file)
{
    if (file == triedFontFile) return;
    triedFontFile = file;
    // TextFormat / TextLayout は loader のバッファを参照するので、先に捨ててから SplashFontSet を作り直す
    ResetFonts();
    collection.Reset();
    fonts.Reset();
    family = L"Consolas";
    const bool ok = fonts.Load(dw, file, kFontFamilyCustom);
    SplashDiag(std::string("splash font: ") + (ok ? "in-memory " : "system fallback (") + (ok ? std::to_string(fonts.Bytes()) + " bytes, " : fonts.Error() + "), ") +
               std::to_string(fonts.LoadMs()) + " ms");
    if (!ok) return;
    collection = fonts.Collection();
    family = kFontFamilyCustom;
}

IDWriteTextFormat* GaugeRenderer::Impl::Format(float size, float lineH, bool bold)
{
    wchar_t key[48];
    swprintf(key, 48, L"%.3f|%.3f|%d", size, lineH, bold ? 1 : 0);
    auto it = formats.find(key);
    if (it != formats.end()) return it->second.Get();
    ComPtr<IDWriteTextFormat> f;
    // 太さは Light だけ（収録しているのが Light 1 本。太字を頼むと擬似ボールドが掛かるので頼まない）。
    // UI v2（A+）は薄い字を嫌うので、和文のフォールバック（システム書体）が Regular / SemiBold で出るよう頼む。
    const DWRITE_FONT_WEIGHT wt = v2 ? (bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR) : DWRITE_FONT_WEIGHT_LIGHT;
    if (FAILED(dw->CreateTextFormat(family.c_str(), collection.Get(), wt, DWRITE_FONT_STYLE_NORMAL,
                                    DWRITE_FONT_STRETCH_NORMAL, size, L"ja-jp", &f)))
    {
        if (FAILED(dw->CreateTextFormat(L"Segoe UI", nullptr, wt, DWRITE_FONT_STYLE_NORMAL,
                                        DWRITE_FONT_STRETCH_NORMAL, size, L"ja-jp", &f)))
            return nullptr;
    }
    if (ComPtr<IDWriteTextFormat1> f1; fonts.Fallback() && SUCCEEDED(f.As(&f1))) f1->SetFontFallback(fonts.Fallback());
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineH, lineH * 0.8f);
    auto* raw = f.Get();
    formats.emplace(key, std::move(f));
    return raw;
}

IDWriteTextLayout* GaugeRenderer::Impl::Layout(const std::wstring& s, const TextSpec& ts, float maxW, DWRITE_TEXT_ALIGNMENT al)
{
    wchar_t head[96];
    swprintf(head, 96, L"%.3f|%.3f|%.3f|%.1f|%d|%d|", ts.size, ts.lineH, ts.trackEm, maxW, static_cast<int>(al), ts.bold ? 1 : 0);
    const std::wstring key = std::wstring(head) + s;
    auto it = layouts.find(key);
    if (it != layouts.end()) return it->second.Get();
    if (layouts.size() > 512) layouts.clear();
    IDWriteTextFormat* fmt = Format(ts.size, ts.lineH, ts.bold);
    if (!fmt) return nullptr;
    ComPtr<IDWriteTextLayout> l;
    if (FAILED(dw->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, maxW, ts.lineH * 2.0f, &l))) return nullptr;
    l->SetTextAlignment(al);
    if (ts.trackEm != 0.f)
    {
        ComPtr<IDWriteTextLayout1> l1;
        if (SUCCEEDED(l.As(&l1)))
            l1->SetCharacterSpacing(0.f, ts.trackEm * ts.size, 0.f, DWRITE_TEXT_RANGE{ 0, static_cast<UINT32>(s.size()) });
    }
    auto* raw = l.Get();
    layouts.emplace(key, std::move(l));
    return raw;
}

float GaugeRenderer::Impl::TextW(const std::wstring& s, const TextSpec& ts)
{
    IDWriteTextLayout* l = Layout(s, ts, 4000.f, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!l) return 0.f;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

float GaugeRenderer::Impl::Baseline(const std::wstring& s, const TextSpec& ts)
{
    IDWriteTextLayout* l = Layout(s, ts, 4000.f, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!l) return ts.size;
    UINT32 n = 0;
    l->GetLineMetrics(nullptr, 0, &n);
    if (n == 0) return ts.size;
    std::vector<DWRITE_LINE_METRICS> lm(n);
    l->GetLineMetrics(lm.data(), n, &n);
    return lm[0].baseline;
}

void GaugeRenderer::Impl::Text(const std::wstring& s, const TextSpec& ts, float x, float y, const GaugeRgba& c, double a, float maxW,
                               DWRITE_TEXT_ALIGNMENT al)
{
    if (s.empty() || a <= 0.0) return;
    IDWriteTextLayout* l = Layout(s, ts, maxW, al);
    if (!l) return;
    solid->SetColor(Col(c, a));
    dc->DrawTextLayout(D2D1::Point2F(x, y), l, solid.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

void GaugeRenderer::Impl::Line(float x0, float y0, float x1, float y1, const GaugeRgba& c, double a, float w, ID2D1StrokeStyle* ss)
{
    if (a <= 0.0) return;
    solid->SetColor(Col(c, a));
    dc->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), solid.Get(), w, ss);
}

// ---------------------------------------------------------------- 静的な層

bool GaugeRenderer::Impl::BakeLayer(ComPtr<ID2D1Bitmap1>& bmp, const std::function<void()>& draw)
{
    if (!bmp)
    {
        const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        if (FAILED(dc->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(pxW), static_cast<UINT32>(pxH)), nullptr, 0,
                                    D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf), &bmp)))
        { err = "CreateBitmap(layer)"; return false; }
    }
    ComPtr<ID2D1Image> prev;
    dc->GetTarget(&prev);
    dc->SetTarget(bmp.Get());
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
    dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));
    draw();
    const HRESULT hr = dc->EndDraw();
    dc->SetTarget(prev.Get());
    if (FAILED(hr)) { err = "EndDraw(layer)"; return false; }
    return true;
}

void GaugeRenderer::Impl::DrawBg()
{
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    if (v2)
    {
        dc->Clear(Col(GaugeHex(0x121211u)));   // UI v2（A+）: 平らな S0。放射状の明かりは使わない
        return;
    }
    dc->Clear(Col(c.groove));
    auto radial = [&](D2D1_POINT_2F center, float rx, float ry, const D2D1_GRADIENT_STOP* st, UINT n, ComPtr<ID2D1RadialGradientBrush>& out) {
        ComPtr<ID2D1GradientStopCollection> gs;
        if (FAILED(dc->CreateGradientStopCollection(st, n, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &gs))) return false;
        return SUCCEEDED(dc->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(center, D2D1::Point2F(0, 0), rx, ry), gs.Get(), &out));
    };
    // 地: radial-gradient(1500px 900px at 800px 420px, bg0, groove 78%)
    const D2D1_GRADIENT_STOP s1[3] = { { 0.0f, Col(c.bg0) }, { 0.78f, Col(c.groove) }, { 1.0f, Col(c.groove) } };
    if (radial(D2D1::Point2F(800.f * g.k, 420.f * g.k), 1500.f * g.k, 900.f * g.k, s1, 3, radBig))
        dc->FillRectangle(D2D1::RectF(0, 0, g.W, g.H), radBig.Get());
    // 文字盤の周りの明かり: radial-gradient(640px 560px at 520px 450px, bg2, transparent 72%)
    const D2D1_GRADIENT_STOP s2[3] = { { 0.0f, Col(c.bg2) }, { 0.72f, Col(c.bg2, 0.0) }, { 1.0f, Col(c.bg2, 0.0) } };
    if (radial(D2D1::Point2F(g.dcx, g.dcy), 640.f * g.k, 560.f * g.k, s2, 3, radSmall))
        dc->FillRectangle(D2D1::RectF(0, 0, g.W, g.H), radSmall.Get());
}

void GaugeRenderer::Impl::DrawGrid()
{
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    const float in = L::kFrameInset;
    if (g.grid && !v2)   // UI v2（A+）: 方眼は敷かない
    {
        for (float x = in + L::kGridStep; x < g.W - in; x += L::kGridStep) Line(std::floor(x) + 0.5f, in, std::floor(x) + 0.5f, g.H - in, c.gridMinor, L::kGridOpacity, 1.f);
        for (float y = in + L::kGridStep; y < g.H - in; y += L::kGridStep) Line(in, std::floor(y) + 0.5f, g.W - in, std::floor(y) + 0.5f, c.gridMinor, L::kGridOpacity, 1.f);
    }
    // 枠（1DIP の border）
    solid->SetColor(Col(c.border));
    dc->DrawRectangle(D2D1::RectF(in + 0.5f, in + 0.5f, g.W - in - 0.5f, g.H - in - 0.5f), solid.Get(), 1.f);
}

void GaugeRenderer::Impl::DrawDialStatic()
{
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    const D2D1_POINT_2F ctr = D2D1::Point2F(g.dcx, g.dcy);
    solid->SetColor(Col(c.borderStrong));
    dc->DrawEllipse(D2D1::Ellipse(ctr, g.rBezel, g.rBezel), solid.Get(), 2.f);
    solid->SetColor(Col(c.border));
    dc->DrawEllipse(D2D1::Ellipse(ctr, g.rBezel - 7.f * g.k, g.rBezel - 7.f * g.k), solid.Get(), 1.f);
    solid->SetColor(Col(c.bg0));
    dc->FillEllipse(D2D1::Ellipse(ctr, g.rDisc, g.rDisc), solid.Get());
    solid->SetColor(Col(c.border));
    dc->DrawEllipse(D2D1::Ellipse(ctr, g.rDisc, g.rDisc), solid.Get(), 1.f);
    // U（文字盤の中央。マーク座標の (50,60) = ハブの中心を文字盤の中心へ）
    solid->SetColor(Col(c.t1));
    dc->SetTransform(D2D1::Matrix3x2F::Translation(-brand::kHubCenter.x, -brand::kHubCenter.y) * D2D1::Matrix3x2F::Scale(g.K, g.K) *
                     D2D1::Matrix3x2F::Translation(g.dcx, g.dcy) * D2D1::Matrix3x2F::Scale(Sc(), Sc()));
    dc->FillGeometry(markU.Get(), solid.Get());
    dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));
    // 中心線（一点鎖線。L だけ）
    if (g.labels && !v2)
    {
        const float R = g.rBezel;
        solid->SetColor(Col(c.t4, 0.6));
        auto dl = [&](float x0, float y0, float x1, float y1) { dc->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), solid.Get(), 1.f, dash.Get()); };
        dl(g.dcx - R - 18.f, g.dcy, g.dcx - R + 26.f, g.dcy);
        dl(g.dcx + R - 26.f, g.dcy, g.dcx + R + 18.f, g.dcy);
        dl(g.dcx, g.dcy + R - 26.f, g.dcx, g.dcy + R + 18.f);
    }
}

namespace { const std::wstring kStatusWorking = L"校正中", kStatusDone = L"校正済"; }

// 表題欄の列幅（静的な層と動く値で同じ幅を使う）
void GaugeRenderer::Impl::ComputeCells(const SplashInfo&)
{
    cellW.clear();
    const GaugeGeo& g = G();
    if (!g.titleBlock) return;
    const TextSpec lab = Ts(11.f, 0.f, 11.f), val = Ts(12.f, 0.f, 11.f);
    struct C { const wchar_t* label; const wchar_t* reserve; bool full; };
    static const C cells[5] = { { L"図番", L"UN-00.00.00", false }, { L"尺度", L"1 : 1", true }, { L"公差", L"±0.01", true },
                                { L"工程", L"04 / 05", false }, { L"状態", L"校正済", false } };
    for (const C& c : cells)
    {
        if (c.full && !g.titleBlockFull) { cellW.push_back(0.f); continue; }
        cellW.push_back(std::max(TextW(c.label, lab), TextW(c.reserve, val)) + 26.f);
    }
    float total = 0.f;
    for (float w : cellW) total += w;
    blockH = 8.f + 14.f + 6.f + 14.f + 9.f;
    blockX0 = g.W - 52.f - total;
    blockY0 = g.H - 46.f - blockH;
}

void GaugeRenderer::Impl::DrawUiStatic(const SplashInfo& info)
{
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    const float k = g.k;
    const float colX = L::kColX * k;
    const float colW = L::kColW * k;

    // 眉書き（28DIP の線 + 説明）
    {
        const float y = L::kEyebrowTop * k;
        Line(colX, y + 8.5f, colX + 28.f, y + 8.5f, c.t3, 1.0, 1.f);
        std::wstring eb = info.projectMode ? (info.isNew ? L"新規プロジェクト" : L"プロジェクト") : L"DX12 リアルタイムエンジン · エディタ";
        if (info.gameMode) eb = L"起動中";   // 配布ゲーム: エンジン名・「エディタ」は出さない（W2-GR1）
        if (!info.eyebrowText.empty()) eb = info.eyebrowText;   // 差し替え（ロード画面）
        Text(eb, Ts(13.f, 0.12f, 12.f), colX + 42.f, y, c.t3, 1.0);
    }
    if (!info.projectMode && !info.gameMode)
    {
        // ワードマーク（キャップ 60。1 色 t1）
        const float cap = L::kWordmarkCap * k;
        solid->SetColor(Col(c.t1));
        dc->SetTransform(D2D1::Matrix3x2F::Scale(cap / 100.f, cap / 100.f) * D2D1::Matrix3x2F::Translation(colX, L::kWordmarkTop * k + 2.f) *
                         D2D1::Matrix3x2F::Scale(Sc(), Sc()));
        dc->FillGeometry(wordmark.Get(), solid.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));
        Text(L"精度で、世界をつくる。", Ts(17.f, 0.34f, 12.f), colX, L::kCatchTop * k, c.t2, 1.0);
    }
    else
    {
        // ワードマークの代わりにプロジェクト名
        Text(info.projectName, Ts(38.f, 0.f, 12.f, 1.3f), colX, L::kWordmarkTop * k + 4.f, c.t1, 1.0, colW);
        if (!info.sceneName.empty()) Text(L"シーン  " + info.sceneName, Ts(13.f, 0.04f, 12.f), colX, L::kCatchTop * k, c.t3, 1.0, colW);
    }

    // 左下の版情報
    {
        const TextSpec ts = Ts(12.f, 0.04f, 11.f, 1.75f);
        const int n = std::min<int>(g.verLines, static_cast<int>(info.verLines.size()) + 1);
        const float top = g.H - 46.f - n * ts.lineH;
        for (int i = 0; i < n; ++i)
        {
            const float y = top + i * ts.lineH;
            if (i == 0)
            {
                Text(info.version, ts, 52.f, y, c.t1, 1.0);
                const float w = TextW(info.version + L"  ", ts);
                if (!info.verLines.empty()) Text(info.verLines[0], ts, 52.f + w, y, c.t3, 1.0);
            }
            else if (static_cast<size_t>(i) < info.verLines.size()) Text(info.verLines[static_cast<size_t>(i)], ts, 52.f, y, c.t3, 1.0);
        }
    }

    // 表題欄（枠・仕切り・見出し）
    if (g.titleBlock)
    {
        float total = 0.f;
        for (float w : cellW) total += w;
        const float h = blockH, x0 = blockX0, y0 = blockY0;
        solid->SetColor(Col(c.bg0));
        dc->FillRectangle(D2D1::RectF(x0, y0, x0 + total, y0 + h), solid.Get());
        solid->SetColor(Col(c.borderStrong));
        dc->DrawRectangle(D2D1::RectF(x0 + 0.5f, y0 + 0.5f, x0 + total - 0.5f, y0 + h - 0.5f), solid.Get(), 1.f);
        static const wchar_t* const labels[5] = { L"図番", L"尺度", L"公差", L"工程", L"状態" };
        float x = x0;
        for (size_t i = 0; i < cellW.size(); ++i)
        {
            if (cellW[i] <= 0.f) continue;
            if (x > x0 + 1.f) Line(std::floor(x) + 0.5f, y0 + 1.f, std::floor(x) + 0.5f, y0 + h - 1.f, c.border, 1.0, 1.f);
            Text(labels[i], Ts(11.f, 0.f, 11.f), x + 13.f, y0 + 8.f, c.t3, 1.0);
            if (i == 1) Text(L"1 : 1", Ts(12.f, 0.f, 11.f), x + 13.f, y0 + 8.f + 14.f + 6.f, c.t1, 1.0);
            if (i == 2) Text(L"±0.01", Ts(12.f, 0.f, 11.f), x + 13.f, y0 + 8.f + 14.f + 6.f, c.t1, 1.0);
            x += cellW[i];
        }
    }
}

bool GaugeRenderer::Impl::NeedBake(const SplashInfo& info)
{
    std::uint64_t h = 1469598103934665603ull;
    h = HashStr(h, info.version);
    for (const auto& s : info.verLines) h = HashStr(h, s);
    h = HashStr(h, info.projectName);
    h = HashStr(h, info.sceneName);
    h = HashStr(h, info.eyebrowText);
    h = HashStr(h, std::wstring(1, info.projectMode ? L'P' : (info.gameMode ? L'G' : L'S')));
    h = HashStr(h, std::wstring(1, info.isNew ? L'N' : L'O'));
    h = HashStr(h, family);
    if (h != uiKey) { uiKey = h; return true; }
    return layersDirty;
}

bool GaugeRenderer::Impl::BakeAll(const SplashInfo& info)
{
    const GaugeGeo& g = G();
    GaugeWindowPixels(layout, dpi, pxW, pxH);
    const bool geoChanged = layersDirty;
    if (geoChanged) { layerBg.Reset(); layerGrid.Reset(); layerDial.Reset(); layerUi.Reset(); }
    // 指針の形（段階ごとに寸法が違う）。原点 = ハブ、真上 = -y
    {
        ComPtr<ID2D1Factory> fac;
        dc->GetFactory(&fac);
        needle.Reset();
        if (FAILED(fac->CreatePathGeometry(&needle))) { err = "CreatePathGeometry(needle)"; return false; }
        ComPtr<ID2D1GeometrySink> s;
        if (FAILED(needle->Open(&s))) return false;
        const float len = g.rTickOut - 6.f;
        const float root = brand::kPinR * g.K + 1.2f;
        const float w0 = L::kNeedleW0 * g.K * L::kNeedleWScaleRoot, w1 = L::kNeedleW1 * g.K * L::kNeedleWScaleTip;
        s->BeginFigure(D2D1::Point2F(-w0 / 2.f, -root), D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine(D2D1::Point2F(-w1 / 2.f, -len));
        s->AddLine(D2D1::Point2F(w1 / 2.f, -len));
        s->AddLine(D2D1::Point2F(w0 / 2.f, -root));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (FAILED(s->Close())) return false;
        // ハブとピン穴（ALTERNATE の穴あき円）
        ComPtr<ID2D1EllipseGeometry> eo, ei;
        if (FAILED(fac->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(0, 0), brand::kHubR * g.K, brand::kHubR * g.K), &eo))) return false;
        if (FAILED(fac->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(0, 0), brand::kPinR * g.K, brand::kPinR * g.K), &ei))) return false;
        ID2D1Geometry* gs[2] = { eo.Get(), ei.Get() };
        ComPtr<ID2D1GeometryGroup> grp;
        if (FAILED(fac->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, gs, 2, &grp))) return false;
        hubGroup = grp;
    }
    ComputeCells(info);
    if (!BakeLayer(layerBg, [&] { DrawBg(); })) return false;
    if (!BakeLayer(layerGrid, [&] { DrawGrid(); })) return false;
    if (!BakeLayer(layerDial, [&] { DrawDialStatic(); })) return false;
    if (!BakeLayer(layerUi, [&] { DrawUiStatic(info); })) return false;
    if (rich)
    {
        // エフェクトのグラフは Init と DPI・段階の変更のときだけ作る（geoChanged）。文言だけの焼き直しでは作り直さない
        if (geoChanged || !mat.Ready()) BuildMaterial();
        mat.SetDialLayer(layerDial.Get());
    }
    layersDirty = false;
    ++bakes;
    return true;
}

void GaugeRenderer::Impl::BuildMaterial()
{
    const GaugeGeo& g = G();
    material::MaterialParams mp;
    mp.dcx = g.dcx; mp.dcy = g.dcy; mp.k = g.k; mp.rBezel = g.rBezel; mp.sc = Sc();
    mp.engrave = g.labels;
    mp.needleLen = g.rTickOut - 6.f;
    mp.needleW0 = L::kNeedleW0 * g.K * L::kNeedleWScaleRoot;
    mp.needleW1 = L::kNeedleW1 * g.K * L::kNeedleWScaleTip;
    mp.needleRoot = brand::kPinR * g.K + 1.2f;
    mp.hubR = brand::kHubR * g.K + 1.5f;
    if (!mat.Init(dc, mp, materialDir)) SplashDiag("rich material layer init failed (continuing without it): " + mat.LastError());
}

// ---------------------------------------------------------------- 動く層

void GaugeRenderer::Impl::DrawLayer(ID2D1Bitmap1* bmp, double opacity)
{
    if (!bmp || opacity <= 0.0) return;
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->DrawBitmap(bmp, nullptr, F(opacity), D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));
}

void GaugeRenderer::Impl::DrawTicks(std::uint32_t lit, double alpha, const GaugeFrame& f)
{
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    const float kk = std::max(g.k, 0.8f);
    for (std::uint32_t i = 0; i < 100 && i < lit; ++i)
    {
        const bool major = i % 10 == 0, mid = i % 5 == 0;
        if (!g.minor && !mid) continue;
        const float ln = (major ? 18.f : (mid ? 12.f : 7.f)) * kk;
        const GaugeRgba& col = major ? c.t2 : (mid ? c.t3 : c.t4);
        double op = major ? 1.0 : (mid ? 0.75 : 0.45);
        // 整列波（BD6）: 反射が通る目盛りは t1 へ寄せて濃くする（線の色の切り替えだけ。光らせない）。通り抜けたあとは元に戻る
        const double gl = gauge::AlignGlintMax(f.alignT, i * 3.6);
        GaugeRgba cc = col;
        if (gl > 0.0)
        {
            auto mix = [&](std::uint8_t a, std::uint8_t b) { return static_cast<std::uint8_t>(std::lround(a + (b - a) * gl)); };
            cc = GaugeRgba{ mix(col.r, c.t1.r), mix(col.g, c.t1.g), mix(col.b, c.t1.b), col.a };
            op = op + (1.0 - op) * gl;
        }
        float x0, y0, x1, y1;
        Polar(g.dcx, g.dcy, i * 3.6, g.rTickOut, x0, y0);
        Polar(g.dcx, g.dcy, i * 3.6, g.rTickOut - ln, x1, y1);
        Line(x0, y0, x1, y1, cc, op * alpha, major ? 2.f : 1.f);
    }
}

// ベゼルの鏡面スイープ（BD6）: 縁（外の 2px の線と内側の 1px の線）に沿って、細い弧の重ね描きで反射を動かす。ぼかし・グロー・面は使わない。
void GaugeRenderer::Impl::DrawBezelSweep(const GaugeFrame& f)
{
    if (!(f.bellT > 0.f && f.bellT < 1.f)) return;
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    ComPtr<ID2D1Factory> fac;
    dc->GetFactory(&fac);
    const double step = gauge::kSweepStepDeg;
    struct Ring { float r; float w; double scale; };
    const Ring rings[2] = { { g.rBezel, 2.f, 1.0 }, { g.rBezel - 7.f * g.k, 1.f, 0.6 } };
    if (sweepCx != g.dcx || sweepCy != g.dcy || sweepR != g.rBezel || sweepRIn != rings[1].r)
    {
        for (auto& row : sweepGeo) for (auto& p : row) p.Reset();
        sweepCx = g.dcx; sweepCy = g.dcy; sweepR = g.rBezel; sweepRIn = rings[1].r;
    }
    const int cells = static_cast<int>(std::lround(360.0 / step));
    for (int second = 0; second < 2; ++second)
    {
        const double centre = gauge::SweepCentreDeg(f.bellT) + (second ? 180.0 : 0.0);
        // 固定の格子（step 度刻み）に沿って描く。弧の形は格子ごとに 1 度だけ作ってキャッシュする（フレームごとに作らない）
        const int k0 = static_cast<int>(std::floor((centre - gauge::kSweepHalfWidthDeg) / step));
        const int k1 = static_cast<int>(std::ceil((centre + gauge::kSweepHalfWidthDeg) / step));
        for (int k = k0; k < k1; ++k)
        {
            const double a0 = k * step;
            const double p = gauge::SweepProfileAt(f.bellT, std::fmod(a0 + step * 0.5 + 720.0, 360.0), second != 0);
            if (p <= 0.004) continue;
            const int ci = ((k % cells) + cells) % cells;
            for (int ri = 0; ri < 2; ++ri)
            {
                const Ring& rg = rings[ri];
                ComPtr<ID2D1PathGeometry>& pg = sweepGeo[ri][ci];
                if (!pg)
                {
                    if (FAILED(fac->CreatePathGeometry(&pg))) continue;
                    ComPtr<ID2D1GeometrySink> s;
                    if (FAILED(pg->Open(&s))) { pg.Reset(); continue; }
                    float sx, sy, ex, ey;
                    // 継ぎ目は重ねない（半透明を二重に塗ると継ぎ目だけ明るい玉になる）。弧は隣と ちょうど接する
                    Polar(g.dcx, g.dcy, ci * step, rg.r, sx, sy);
                    Polar(g.dcx, g.dcy, ci * step + step, rg.r, ex, ey);
                    s->BeginFigure(D2D1::Point2F(sx, sy), D2D1_FIGURE_BEGIN_HOLLOW);
                    s->AddArc(D2D1::ArcSegment(D2D1::Point2F(ex, ey), D2D1::SizeF(rg.r, rg.r), 0.f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    s->EndFigure(D2D1_FIGURE_END_OPEN);
                    s->Close();
                }
                solid->SetColor(Col(c.t1, gauge::kSweepPeakAlpha * p * rg.scale));
                dc->DrawGeometry(pg.Get(), solid.Get(), rg.w);
            }
        }
    }
}

void GaugeRenderer::Impl::DrawLabels(double alpha)
{
    const GaugeGeo& g = G();
    if (!g.labels || alpha <= 0.0) return;
    const GaugeColors& c = pal;
    const TextSpec ts = Ts(11.f, 0.f, 11.f, 1.2f);
    for (int i = 0; i < 10; ++i)
    {
        float x, y;
        Polar(g.dcx, g.dcy, i * 36.0, g.rLabel, x, y);
        wchar_t buf[8];
        if (i == 0)
        {
            // 真上は 0% と 100% が重なる点: 左に 100、右に 000
            swprintf(buf, 8, L"100");
            Text(buf, ts, x - 7.f - TextW(buf, ts), y - ts.lineH / 2.f, c.t2, alpha);
            Line(x, y - 6.f, x, y + 6.f, c.t4, 0.8 * alpha, 1.f);
            Text(L"000", ts, x + 7.f, y - ts.lineH / 2.f, c.t3, alpha);
        }
        else
        {
            swprintf(buf, 8, L"%03d", i * 10);
            Text(buf, ts, x - TextW(buf, ts) / 2.f, y - ts.lineH / 2.f, c.t3, alpha);
        }
    }
}

void GaugeRenderer::Impl::DrawDynamic(const GaugeFrame& f, const GaugeReveal& rv, const SplashInfo&)
{
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    const D2D1_POINT_2F ctr = D2D1::Point2F(g.dcx, g.dcy);
    ComPtr<ID2D1Factory> fac;
    dc->GetFactory(&fac);
    const D2D1_MATRIX_3X2_F base = dialXf;   // 標準 = Scale(Sc) そのもの。リッチは視差の平行移動つき

    // 引き継ぎ（BD-B5）: 飛行の間、目盛りを外周からリング単位で消す（0 = 目盛りと校正三角 / 1 = 数字 / 2 = 進捗の軌跡 / 3 = 指針）。f.handoffT = 0 なら 1.0（従来と同じ）
    const double ra0 = handoff::RingAlpha(f.handoffT, 0), ra1 = handoff::RingAlpha(f.handoffT, 1);
    const double ra2 = handoff::RingAlpha(f.handoffT, 2), ra3 = handoff::RingAlpha(f.handoffT, 3);
    DrawTicks(rv.litTicks, (rv.dial > 0.f ? 1.0 : 0.0) * ra0, f);
    DrawLabels(rv.labels * ra1);

    if (rv.ring)
    {
        solid->SetColor(Col(c.border, ra2));
        dc->DrawEllipse(D2D1::Ellipse(ctr, g.rArc, g.rArc), solid.Get(), 1.f);
        // 進捗の軌跡（無彩色。進捗の主役は指針なので弧は黄にしない）
        const double deg = std::min(static_cast<double>(f.needleDeg), 359.99);
        if (deg > 0.2 && ra2 > 0.0)
        {
            ComPtr<ID2D1PathGeometry> pg;
            if (SUCCEEDED(fac->CreatePathGeometry(&pg)))
            {
                ComPtr<ID2D1GeometrySink> s;
                if (SUCCEEDED(pg->Open(&s)))
                {
                    float ex, ey;
                    Polar(g.dcx, g.dcy, deg, g.rArc, ex, ey);
                    s->BeginFigure(D2D1::Point2F(g.dcx, g.dcy - g.rArc), D2D1_FIGURE_BEGIN_HOLLOW);
                    s->AddArc(D2D1::ArcSegment(D2D1::Point2F(ex, ey), D2D1::SizeF(g.rArc, g.rArc), 0.f, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                               deg > 180.0 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                    s->EndFigure(D2D1_FIGURE_END_OPEN);
                    s->Close();
                    // UI v2（A+）: 進捗の弧は黄（見本の splash は弧・指針とも黄。ロゴの針は黄にしない）
                    solid->SetColor(v2 ? Col(c.accent, 0.95 * ra2) : Col(c.t3, 0.85 * ra2));
                    dc->DrawGeometry(pg.Get(), solid.Get(), v2 ? 2.0f : 1.5f);
                }
            }
        }
    }

    DrawBezelSweep(f);

    // 校正三角（ベゼルの真上）。ロックの前は輪郭だけ、ロックで面になる
    if (rv.litTicks >= 100 && ra0 > 0.0)
    {
        ComPtr<ID2D1PathGeometry> pg;
        if (SUCCEEDED(fac->CreatePathGeometry(&pg)))
        {
            ComPtr<ID2D1GeometrySink> s;
            if (SUCCEEDED(pg->Open(&s)))
            {
                const float R = g.rBezel;
                s->BeginFigure(D2D1::Point2F(g.dcx - 7.f, g.dcy - R - 14.f), D2D1_FIGURE_BEGIN_FILLED);
                s->AddLine(D2D1::Point2F(g.dcx + 7.f, g.dcy - R - 14.f));
                s->AddLine(D2D1::Point2F(g.dcx, g.dcy - R - 3.f));
                s->EndFigure(D2D1_FIGURE_END_CLOSED);
                s->Close();
                solid->SetColor(Col(c.accent, ra0));
                if (f.locked) dc->FillGeometry(pg.Get(), solid.Get());
                else dc->DrawGeometry(pg.Get(), solid.Get(), 1.5f, roundJoin.Get());
            }
        }
    }

    // 指針の影（リッチ。BD-B8）: 文字盤の上、指針と残像の下。高さ h が高いほど半影が広い。物理 px の変換（Identity）で描く
    if (rich && mat.Ready() && f.needleShown && ra3 > 0.0)
    {
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        mat.DrawNeedleShadow(static_cast<float>(f.needleDeg + gauge::OvershootDegOf(f.overshootPx)), curHeight, curAz, static_cast<float>(ra3),
                             g.dcx * Sc() + handsOffX, g.dcy * Sc() + handsOffY);
        dc->SetTransform(base);
    }
    dc->SetTransform(handsXf);
    // 指針の残像（重ね描きのモーションブラー。面にしない。1px の線を blurDeg に応じて 1.2 度刻みで最大 12 本。BD6）
    if (f.needleShown && !f.locked)
    {
        const int n = std::min(gauge::TrailLineCount(f.blurDeg), trailLimit);
        const float len = g.rTickOut - 6.f;
        const double ang = f.needleDeg + gauge::OvershootDegOf(f.overshootPx);
        for (int i = 0; i < n; ++i)
        {
            const gauge::TrailLine tl = gauge::TrailLineAt(i, n, f.blurDeg);
            float x1, y1;
            Polar(g.dcx, g.dcy, ang - tl.offsetDeg, len, x1, y1);
            Line(g.dcx, g.dcy, x1, y1, c.accent, tl.alpha, 1.f);
        }
    }

    // 指針（外周に bg0 の縁）
    if (f.needleShown && ra3 > 0.0)
    {
        const double ang = f.needleDeg + gauge::OvershootDegOf(f.overshootPx);
        dc->SetTransform(D2D1::Matrix3x2F::Rotation(F(ang), D2D1::Point2F(0, 0)) * D2D1::Matrix3x2F::Translation(g.dcx, g.dcy) * handsXf);
        solid->SetColor(Col(c.bg0, ra3));
        dc->DrawGeometry(needle.Get(), solid.Get(), L::kNeedleHaloW, roundJoin.Get());
        solid->SetColor(Col(c.accent, ra3));
        dc->FillGeometry(needle.Get(), solid.Get());
        dc->SetTransform(handsXf);
    }
    // ハブとピン穴
    if (rv.dial > 0.f)
    {
        solid->SetColor(Col(c.bg0, rv.dial));
        dc->FillEllipse(D2D1::Ellipse(ctr, brand::kHubR * g.K + 1.5f, brand::kHubR * g.K + 1.5f), solid.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Translation(g.dcx, g.dcy) * handsXf);
        solid->SetColor(Col(c.accent, rv.dial));
        dc->FillGeometry(hubGroup.Get(), solid.Get());
    }
    dc->SetTransform(base);

    // 四隅のトンボ（黄 2DIP）と、辺の中点の細い印
    if (f.tomboT > 0.f && !v2)   // UI v2（A+）: 四隅のトンボと辺の印は出さない（枠は 1px の線だけ）
    {
        dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));   // 窓の四隅は視差で動かさない（窓の枠。標準では base と同じ）
        const float kk = std::max(g.k, 0.8f);
        const float arm = L::kTomboArm * f.tomboT * kk;
        const float W = g.W, H = g.H, in = L::kTomboInset;
        const float cx[4] = { in, W - in, in, W - in }, cy[4] = { in, in, H - in, H - in };
        const float sx[4] = { 1, -1, 1, -1 }, sy[4] = { 1, 1, -1, -1 };
        solid->SetColor(Col(c.accent));
        for (int i = 0; i < 4; ++i)
        {
            ComPtr<ID2D1PathGeometry> pg;
            if (FAILED(fac->CreatePathGeometry(&pg))) continue;
            ComPtr<ID2D1GeometrySink> s;
            if (FAILED(pg->Open(&s))) continue;
            s->BeginFigure(D2D1::Point2F(cx[i] + sx[i] * arm, cy[i]), D2D1_FIGURE_BEGIN_HOLLOW);
            s->AddLine(D2D1::Point2F(cx[i], cy[i]));
            s->AddLine(D2D1::Point2F(cx[i], cy[i] + sy[i] * arm));
            s->EndFigure(D2D1_FIGURE_END_OPEN);
            s->Close();
            dc->DrawGeometry(pg.Get(), solid.Get(), L::kTomboWidth);
        }
        if (f.tomboT >= 1.f)
        {
            Line(W / 2.f, in, W / 2.f, in + 14.f, c.t4, 0.55, 1.f);
            Line(W / 2.f, H - in - 14.f, W / 2.f, H - in, c.t4, 0.55, 1.f);
            Line(in, H / 2.f, in + 14.f, H / 2.f, c.t4, 0.55, 1.f);
            Line(W - in - 14.f, H / 2.f, W - in, H / 2.f, c.t4, 0.55, 1.f);
        }
    }
}

void GaugeRenderer::Impl::DrawUiDynamic(const GaugeFrame& f, const GaugeReveal& rv, const SplashInfo& info)
{
    const GaugeGeo& g = G();
    const GaugeColors& c = pal;
    const double a = rv.ui;
    if (a <= 0.0) return;
    const float k = g.k;
    const float colX = L::kColX * k, colW = L::kColW * k;
    const int n = static_cast<int>(info.steps.size());
    const int cur = std::max(0, std::min(info.stepCur, std::max(0, n - 1)));

    // 上端: 工程の位置だけ（製品名はワードマークが担う）
    {
        const TextSpec lab = Ts(12.f, 0.04f, 12.f, 1.34f), mono = Ts(12.f, 0.08f, 11.f, 1.34f);
        std::wstring head = info.projectMode ? (info.isNew ? L"新しいプロジェクトを作成" : L"プロジェクトを開く") : L"起動シーケンス";
        if (!info.headText.empty()) head = info.headText;
        Text(head, lab, 52.f, 46.f, c.t3, a);
        wchar_t seq[24];
        swprintf(seq, 24, L"%02d / %02d", cur + 1, std::max(n, 1));
        Text(seq, mono, 52.f + TextW(head, lab) + 12.f, 46.f, c.t2, a);
    }

    // 実進捗の読み取り
    {
        const TextSpec big{ 58.f * k, 58.f * k, -0.02f }, smallTs{ 22.f * k, 22.f * k, 0.f };
        const float top = L::kLoadTop * k + 2.f * k;
        const std::wstring num = GaugePercentText(info.progress);
        Text(num, big, colX, top, c.t1, a);
        const float w = TextW(num, big);
        Text(L"%", smallTs, colX + w + 6.f, top + Baseline(num, big) - Baseline(L"%", smallTs), c.t3, a);
        const float bottom = L::kLoadTop * k + 60.f * k - 3.f;
        Text(info.stepTitle, Ts(14.f, 0.f, 12.f, 1.43f), colX, bottom - 40.f, c.t1, a, colW, DWRITE_TEXT_ALIGNMENT_TRAILING);
        Text(info.stepDetail, Ts(12.f, 0.f, 11.f, 1.5f), colX, bottom - 18.f, c.t3, a, colW, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    // 工程の帯
    if (n > 0)
    {
        const float y = L::kStepsTop * k;
        if (g.stepBands)
        {
            const float gap = 10.f;
            const float cw = (colW - gap * (n - 1)) / static_cast<float>(n);
            for (int i = 0; i < n; ++i)
            {
                const float x = colX + i * (cw + gap);
                const SplashStepCell& s = info.steps[static_cast<size_t>(i)];
                const bool done = i < cur, now = i == cur;
                if (now) { solid->SetColor(Col(c.accent, a)); dc->FillRectangle(D2D1::RectF(x, y, x + cw, y + 2.f), solid.Get()); }
                else Line(x, y + 0.5f, x + cw, y + 0.5f, done ? c.inLineHover : c.borderStrong, a, 1.f);
                const TextSpec nt = Ts(11.5f, 0.f, 11.f, 1.4f), nm = Ts(13.f, 0.f, 12.f, 1.55f);
                const float ty = y + (now ? 7.f : 8.f) + 1.f;
                Text(s.no, nt, x, ty, now ? c.t1 : (done ? c.t3 : c.t4), a);
                if (done && s.sec >= 0.0)
                {
                    wchar_t t[16];
                    swprintf(t, 16, L"%.2f s", s.sec);
                    Text(t, nt, x, ty, c.t3, a, cw, DWRITE_TEXT_ALIGNMENT_TRAILING);
                }
                Text(s.name, nm, x, ty + 19.f, now ? c.t1 : (done ? c.t2 : c.t4), a);
            }
        }
        else
        {
            const SplashStepCell& s = info.steps[static_cast<size_t>(cur)];
            wchar_t t[24];
            swprintf(t, 24, L"%02d / %02d", cur + 1, n);
            solid->SetColor(Col(c.accent, a));
            dc->FillRectangle(D2D1::RectF(colX, y, colX + colW, y + 2.f), solid.Get());
            const TextSpec nt = Ts(11.5f, 0.f, 11.f, 1.4f), nm = Ts(13.f, 0.f, 12.f, 1.55f);
            Text(t, nt, colX, y + 9.f, c.t1, a);
            Text(s.name, nm, colX + TextW(t, nt) + 12.f, y + 6.f, c.t1, a);
        }
    }

    // 表題欄の値（図番は登録のピンで刻印が出る）
    if (g.titleBlock && !cellW.empty())
    {
        const TextSpec vt = Ts(12.f, 0.f, 11.f);
        const float vy = blockY0 + 8.f + 14.f + 6.f;
        float x = blockX0;
        for (size_t i = 0; i < cellW.size(); ++i)
        {
            if (cellW[i] <= 0.f) continue;
            if (i == 0) Text(info.drawingNo, vt, x + 13.f, vy, c.t1, a * f.pinT);
            if (i == 3)
            {
                wchar_t t[24];
                swprintf(t, 24, L"%02d / %02d", cur + 1, std::max(n, 1));
                Text(t, vt, x + 13.f, vy, c.t1, a);
            }
            if (i == 4)
            {
                const std::wstring& done = info.statusDone.empty() ? kStatusDone : info.statusDone;
                const std::wstring& work = info.statusWorking.empty() ? kStatusWorking : info.statusWorking;
                Text(f.seated ? done : work, vt, x + 13.f, vy, f.seated ? c.t1 : c.t2, a);
            }
            x += cellW[i];
        }
    }
}

bool GaugeRenderer::Impl::Render(const GaugeFrame& f, const SplashInfo& info)
{
    if (!dc) { err = "not initialized"; return false; }
    LoadFont(info.fontFile);
    pal = kGaugeColors;
    if (info.hasAccent) pal.accent =GaugeHex(info.accentRgb);   // 配布ゲームのアクセント色（読みやすさは SplashGame.h が検査済み）
    if (rich && materialDir.empty() && !info.fontFile.empty())   // <assets>/editor/splash/fonts/x.ttf の隣の material/
        materialDir = (std::filesystem::path(info.fontFile).parent_path().parent_path() / L"material").wstring();
    if (v2) return RenderV2(f, info);   // UI v2（A+）: 別の描き方（OFF の経路は下をそのまま通る）
    if (NeedBake(info))
    {
        if (!BakeAll(info)) return false;
    }
    const GaugeReveal rv = EvaluateReveal(f);
    const bool useMat = rich && mat.Ready();
    const D2D1_MATRIX_3X2_F scaleXf = D2D1::Matrix3x2F::Scale(Sc(), Sc());
    dialXf = scaleXf;
    handsXf = scaleXf;
    float offBg[2] = { 0.f, 0.f }, offDial[2] = { 0.f, 0.f }, offGlass[2] = { 0.f, 0.f };
    handsOffX = handsOffY = 0.f;
    if (useMat)
    {
        // 層ごとの視差（タイムラインに沿って 1.5px から 0。方向は固定。カーソルは読まない）と、光の方位角（うなりの包絡 → スイープ）
        namespace mt = material;
        const double tl = static_cast<double>(f.timelineMs);
        const float dirX = 0.894427f, dirY = 0.447214f;
        auto off = [&](mt::ParallaxLayer l, float* o) {
            const float px = static_cast<float>(mt::ParallaxPx(tl, l)) * Sc();
            o[0] = px * dirX; o[1] = px * dirY;
        };
        off(mt::ParallaxLayer::Background, offBg);
        off(mt::ParallaxLayer::Dial, offDial);
        off(mt::ParallaxLayer::Glass, offGlass);
        float offHands[2];
        off(mt::ParallaxLayer::Hands, offHands);
        handsOffX = offHands[0]; handsOffY = offHands[1];
        dialXf = scaleXf * D2D1::Matrix3x2F::Translation(offDial[0], offDial[1]);
        handsXf = scaleXf * D2D1::Matrix3x2F::Translation(offHands[0], offHands[1]);
        curAz = static_cast<float>(mt::LightAzimuthDeg(tl, f.bellT));
        curHeight = static_cast<float>(mt::NeedleHeight(tl));
        mat.PrepareLighting(curAz);   // 方位角が変わったときだけ照明を焼き直す（自分の BeginDraw の外で）
    }
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    DrawLayer(layerBg.Get(), 1.0);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());   // DrawLayer は終わりに Scale(Sc) へ戻す。質感の層は物理 px（Identity）で描く
    if (useMat && rv.grid > 0.f && layerGrid)
    {
        // 背景（方眼）の視差。層は窓いっぱいで、下の bg の層（不透明）がずらした端を埋める
        const D2D1_RECT_F dst = D2D1::RectF(offBg[0], offBg[1], offBg[0] + static_cast<float>(pxW), offBg[1] + static_cast<float>(pxH));
        dc->DrawBitmap(layerGrid.Get(), &dst, rv.grid, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
    }
    else DrawLayer(layerGrid.Get(), rv.grid);
    if (useMat)
    {
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        const double ra1 = handoff::RingAlpha(f.handoffT, 1);
        mat.DrawDial(rv.dial, offDial[0], offDial[1]);
        mat.DrawBezel(rv.dial, offDial[0], offDial[1], hdrSpec);
        mat.DrawEngrave(static_cast<float>(rv.labels * ra1), offDial[0], offDial[1], hdrSpec);
        lastAz = curAz; lastBezelOp = rv.dial; lastEngraveOp = static_cast<float>(rv.labels * ra1);
        lastDialOffX = offDial[0]; lastDialOffY = offDial[1];
    }
    else DrawLayer(layerDial.Get(), rv.dial);
    dc->SetTransform(dialXf);
    if (f.handoffPhase >= 1 && f.logoRectPx[2] > 0.f)   // 箱が無い（Reduce Motion は飛ばない）ときは U を残す
    {
        // 引き継ぎ（BD-B5）: 文字盤の U は飛行窓へ移った。静的な層に焼いた U は、円盤の地（bg0）で塗って消す（円盤の縁の 1 本線は残す。層を 2 枚焼かない）
        const GaugeGeo& g = G();
        solid->SetColor(Col(kGaugeColors.bg0));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(g.dcx, g.dcy), g.rDisc - 1.0f, g.rDisc - 1.0f), solid.Get());
    }
    DrawDynamic(f, rv, info);
    if (useMat)
    {
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        mat.DrawGlass(rv.dial, offGlass[0], offGlass[1]);
    }
    dc->SetTransform(scaleXf);
    DrawLayer(layerUi.Get(), rv.ui);
    DrawUiDynamic(f, rv, info);
    const HRESULT hr = dc->EndDraw();
    if (FAILED(hr)) { err = "EndDraw"; return false; }
    return true;
}

// ===========================================================================
// UI v2（A+）の起動画面 / ロード表示（見本 aplus/splash.png・loading.png）。
//   ・270° の文字盤（000 が左下、100 が右下。目盛りの帯・数字・進捗の弧・黄の針は 1 本だけ・真上の校正三角）
//   ・右に眉書き・ロゴ + ワードマーク・大きな % の数字・目盛りの進捗帯・工程の 5 本の帯・下の情報欄
//   ・文字は 14 以上（補助）/ 15 以上（本文）。色は tokens の t1〜t3 だけ
//   ・動きは今までの GaugeFrame（出現・ロック・引き継ぎ）に従う。針と弧は実進捗（info.progress）で動く
// 静的な層のキャッシュは使わず、毎フレーム全部描く（図形は数百個）。ui.v2 が OFF のときはここを通らない。
// ===========================================================================
bool GaugeRenderer::Impl::RenderV2(const GaugeFrame& f, const SplashInfo& info)
{
    const GaugeGeo& g = G();
    const float k = g.k;
    const GaugeRgba kS0 = GaugeHex(0x121211), kS1 = GaugeHex(0x1B1A19), kT1 = GaugeHex(0xEDE9E1), kT2 = GaugeHex(0xD2CDC4), kT3 = GaugeHex(0xB4AFA6);
    const GaugeRgba kHair = GaugeHex(0x2A2926), kStrong = GaugeHex(0x3D3B37), kRing = GaugeHex(0x4A4843);
    const GaugeRgba acc = pal.accent;
    const GaugeReveal rv = EvaluateReveal(f);
    ComPtr<ID2D1Factory> fac;
    dc->GetFactory(&fac);

    // 文字: 補助でも 14 以上。大きい字は k で縮めるが、14 を割らない
    auto Tv = [&](float size, float trackEm = 0.f, float lineMul = 1.35f, bool bold = false) {
        const float s = std::max(size * k, std::min(size, 14.f));
        return TextSpec{ s, s * lineMul, trackEm, bold };
    };
    auto TextC = [&](const std::wstring& s, const TextSpec& ts, float x, float cy, const GaugeRgba& c, double a,
                     float maxW = 2000.f, DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING) {
        Text(s, ts, x, cy - ts.lineH * 0.5f, c, a, maxW, al);   // 行の中央を cy に置く
    };
    auto Arc = [&](float cx, float cy, float r, double a0, double a1, const GaugeRgba& c, double al, float w) {
        if (a1 - a0 < 0.05 || al <= 0.0) return;
        ComPtr<ID2D1PathGeometry> pg;
        if (FAILED(fac->CreatePathGeometry(&pg))) return;
        ComPtr<ID2D1GeometrySink> sk;
        if (FAILED(pg->Open(&sk))) return;
        float sx, sy, ex, ey;
        Polar(cx, cy, a0, r, sx, sy);
        Polar(cx, cy, a1, r, ex, ey);
        sk->BeginFigure(D2D1::Point2F(sx, sy), D2D1_FIGURE_BEGIN_HOLLOW);
        sk->AddArc(D2D1::ArcSegment(D2D1::Point2F(ex, ey), D2D1::SizeF(r, r), 0.f, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                    (a1 - a0) > 180.0 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
        sk->EndFigure(D2D1_FIGURE_END_OPEN);
        sk->Close();
        solid->SetColor(Col(c, al));
        dc->DrawGeometry(pg.Get(), solid.Get(), w);
    };
    auto Circle = [&](float cx, float cy, float r, const GaugeRgba& c, double al, float w) {
        solid->SetColor(Col(c, al));
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), solid.Get(), w);
    };
    auto Disc = [&](float cx, float cy, float r, const GaugeRgba& c, double al) {
        solid->SetColor(Col(c, al));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), solid.Get());
    };
    auto FillRect = [&](float x0, float y0, float x1, float y1, const GaugeRgba& c, double al) {
        solid->SetColor(Col(c, al));
        dc->FillRectangle(D2D1::RectF(x0, y0, x1, y1), solid.Get());
    };
    auto Mark = [&](float hubX, float hubY, float K, const GaugeRgba& c, double al) {
        solid->SetColor(Col(c, al));
        dc->SetTransform(D2D1::Matrix3x2F::Translation(-brand::kHubCenter.x, -brand::kHubCenter.y) * D2D1::Matrix3x2F::Scale(K, K) *
                         D2D1::Matrix3x2F::Translation(hubX, hubY) * D2D1::Matrix3x2F::Scale(Sc(), Sc()));
        dc->FillGeometry(markU.Get(), solid.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));
    };

    // 270° の文字盤。angle(frac) = -135 + 270 * frac（0 = 真上、時計回り）。
    struct DialIn { float cx, cy, R, u; double frac; bool labels, minor; bool needle; float markK; bool showMark; };
    auto Dial = [&](const DialIn& d) {
        const double ra0 = handoff::RingAlpha(f.handoffT, 0), ra1 = handoff::RingAlpha(f.handoffT, 1);
        const double ra2 = handoff::RingAlpha(f.handoffT, 2), ra3 = handoff::RingAlpha(f.handoffT, 3);
        const float u = d.u;
        const double dial = rv.dial;
        auto ang = [](double fr) { return -135.0 + 270.0 * fr; };
        Circle(d.cx, d.cy, d.R, kRing, dial * ra0, 1.5f);
        // 目盛りの帯（101 本。000〜100）
        const float rOut = d.R - 8.f * u;
        for (std::uint32_t i = 0; i <= 100; ++i)
        {
            if (i > rv.litTicks) break;
            const bool major = i % 10 == 0, mid = i % 5 == 0;
            if (!d.minor && !mid) continue;
            const float ln = (major ? 24.f : (mid ? 15.f : 8.f)) * u;
            float x0, y0, x1, y1;
            Polar(d.cx, d.cy, ang(i / 100.0), rOut, x0, y0);
            Polar(d.cx, d.cy, ang(i / 100.0), rOut - ln, x1, y1);
            Line(x0, y0, x1, y1, major ? kT2 : (mid ? kT3 : kRing), (major ? 1.0 : (mid ? 0.8 : 0.9)) * dial * ra0, major ? 2.f : 1.f);
        }
        // 数字（000〜100 を 10 刻み。14 以上）
        if (d.labels)
        {
            const TextSpec ts = Tv(14.f, 0.f, 1.2f);
            for (int i = 0; i <= 10; ++i)
            {
                float x, y;
                Polar(d.cx, d.cy, ang(i / 10.0), d.R - 44.f * u, x, y);
                wchar_t buf[8];
                swprintf(buf, 8, L"%03d", i * 10);
                Text(buf, ts, x - TextW(buf, ts) * 0.5f, y - ts.lineH * 0.5f, i % 5 == 0 ? kT2 : kT3, rv.labels * ra1);
            }
        }
        // 弧の軌道と進捗
        const float rArc = d.R - 70.f * u;
        Arc(d.cx, d.cy, rArc, ang(0.0), ang(1.0), kStrong, dial * ra2, 1.5f);
        const double fr = std::max(0.0, std::min(d.frac, 1.0));
        if (f.needleShown && fr > 0.0) Arc(d.cx, d.cy, rArc, ang(0.0), ang(fr), acc, 0.95 * ra2, 2.5f);
        // 中央の円盤とロゴ
        Disc(d.cx, d.cy, 87.f * u, kS1, dial);
        Circle(d.cx, d.cy, 87.f * u, kHair, dial, 1.f);
        Circle(d.cx, d.cy, 80.f * u, kHair, dial * 0.7, 1.f);
        if (d.showMark && f.handoffPhase < 1) Mark(d.cx, d.cy, d.markK, kT1, dial);
        // 黄の針は 1 本だけ（円盤の縁から目盛りの手前まで）
        if (d.needle && f.needleShown && ra3 > 0.0)
        {
            float x0, y0, x1, y1;
            Polar(d.cx, d.cy, ang(fr), 87.f * u, x0, y0);
            Polar(d.cx, d.cy, ang(fr), d.R - 5.f * u, x1, y1);
            Line(x0, y0, x1, y1, acc, ra3, 1.6f);
        }
        // 校正三角（真上の外側。ロックで面になる）
        if (rv.litTicks >= 100 && ra0 > 0.0)
        {
            ComPtr<ID2D1PathGeometry> pg;
            if (SUCCEEDED(fac->CreatePathGeometry(&pg)))
            {
                ComPtr<ID2D1GeometrySink> s;
                if (SUCCEEDED(pg->Open(&s)))
                {
                    s->BeginFigure(D2D1::Point2F(d.cx - 7.f * u, d.cy - d.R - 15.f * u), D2D1_FIGURE_BEGIN_FILLED);
                    s->AddLine(D2D1::Point2F(d.cx + 7.f * u, d.cy - d.R - 15.f * u));
                    s->AddLine(D2D1::Point2F(d.cx, d.cy - d.R - 3.f * u));
                    s->EndFigure(D2D1_FIGURE_END_CLOSED);
                    s->Close();
                    solid->SetColor(Col(acc, ra0));
                    if (f.locked) dc->FillGeometry(pg.Get(), solid.Get());
                    else dc->DrawGeometry(pg.Get(), solid.Get(), 1.5f, roundJoin.Get());
                }
            }
        }
    };

    // 目盛りの進捗帯（100 本。点灯 = 黄、残り = 灰。今の位置だけ長い）
    auto TickBar = [&](float x0, float x1, float yBottom, float u, double prog, double al) {
        const float step = (x1 - x0) / 100.f;
        const int cur = static_cast<int>(std::floor(std::max(0.0, std::min(prog, 1.0)) * 100.0));
        for (int i = 0; i <= 100; ++i)
        {
            const bool major = i % 10 == 0;
            const float h = (major ? 20.f : 13.f) * u;
            const bool lit = i <= cur && prog > 0.0;
            const float x = x0 + i * step;
            if (i == cur && prog > 0.0) Line(x, yBottom - 27.f * u, x, yBottom, acc, al, 2.f);
            else Line(x, yBottom - h, x, yBottom, lit ? acc : kRing, (lit ? 0.9 : 0.8) * al, major ? 1.5f : 1.f);
        }
    };

    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));
    dc->Clear(Col(kS0));
    GaugeWindowPixels(layout, dpi, pxW, pxH);
    const double ui = rv.ui;
    const double prog = std::max(0.0, std::min(info.progress, 1.0));
    const int n = static_cast<int>(info.steps.size());
    const int cur = std::max(0, std::min(info.stepCur, std::max(0, n - 1)));

    // 枠（1px の線だけ。トンボ・方眼は無し）
    {
        const float in = 24.f * k;
        solid->SetColor(Col(kHair, std::max(rv.grid, 0.f)));
        dc->DrawRectangle(D2D1::RectF(in + 0.5f, in + 0.5f, g.W - in - 0.5f, g.H - in - 0.5f), solid.Get(), 1.f);
    }

    if (info.loadingMode)
    {
        // ---------------- ロード表示: 中央 1 列（見本 loading.png）----------------
        const float W = g.W, H = g.H, u = H / 900.f, cx = W * 0.5f;
        const float R = 125.f * u;
        const float dcy = H * 0.37f;
        // 眉書き（両側に線）
        if (!info.eyebrowText.empty())
        {
            const TextSpec ts = Tv(14.f, 0.22f, 1.3f);
            const float tw = TextW(info.eyebrowText, ts);
            const float ey = dcy - R - 52.f * u;
            TextC(info.eyebrowText, ts, cx - tw * 0.5f, ey, kT3, ui);
            Line(cx - tw * 0.5f - 18.f - 40.f * u, ey, cx - tw * 0.5f - 18.f, ey, kRing, ui, 1.f);
            Line(cx + tw * 0.5f + 18.f, ey, cx + tw * 0.5f + 18.f + 40.f * u, ey, kRing, ui, 1.f);
        }
        DialIn d{ cx, dcy, R, 0.47f * u, prog, false, true, true, 0.f, false };
        // 小さな文字盤: 数字は 14 では混むので出さず、目盛りと弧と針（黄 1 本）+ 中央の黄の点
        Dial(d);
        Disc(cx, dcy, 87.f * d.u, kS1, 0.0);
        Disc(cx, dcy, 6.f, acc, rv.dial);
        // 大きな % と文言
        const TextSpec big{ std::max(70.f * u, 40.f), std::max(70.f * u, 40.f), -0.02f };
        wchar_t pc[16];
        swprintf(pc, 16, L"%d", static_cast<int>(std::lround(prog * 100.0)));
        const std::wstring num = pc;
        const TextSpec pctTs{ 26.f * std::max(u, 0.6f), 26.f * std::max(u, 0.6f), 0.f };
        const float nw = TextW(num, big), pw = TextW(L"%", pctTs);
        const float ny = dcy + R + 22.f * u;
        Text(num, big, cx - (nw + pw + 6.f) * 0.5f, ny, kT1, ui);
        Text(L"%", pctTs, cx - (nw + pw + 6.f) * 0.5f + nw + 6.f, ny + Baseline(num, big) - Baseline(L"%", pctTs), kT3, ui);
        const float ty = ny + big.lineH + 10.f * u;
        TextC(info.stepTitle, Tv(20.f, 0.f, 1.4f, true), cx - 300.f * u, ty + 12.f, kT1, ui, 600.f * u, DWRITE_TEXT_ALIGNMENT_CENTER);
        const float barW = 426.f * u;
        TickBar(cx - barW * 0.5f, cx + barW * 0.5f, ty + 62.f * u, u, prog, ui);
        if (!info.stepDetail.empty())
        {
            const float hy = ty + 100.f * u;
            Line(cx - 270.f * u, hy - 18.f * u, cx + 270.f * u, hy - 18.f * u, kHair, ui, 1.f);
            const TextSpec lab = Tv(14.f, 0.04f, 1.4f), body = Tv(15.f, 0.f, 1.4f);
            TextC(L"ヒント", lab, cx - 270.f * u, hy + 6.f, kT3, ui);
            TextC(info.stepDetail, body, cx - 270.f * u + TextW(L"ヒント", lab) + 16.f, hy + 6.f, kT2, ui, 540.f * u - 90.f);
        }
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        const HRESULT hrl = dc->EndDraw();
        if (FAILED(hrl)) { err = "EndDraw"; return false; }
        return true;
    }

    // ---------------- 起動画面（見本 splash.png）----------------
    {
        // v3.8.0: 文字盤の中央に U は出さない（右のロゴだけ。2 か所に出るという指摘）
        DialIn d{ g.dcx, g.dcy, g.rBezel, k, prog, g.labels, g.minor, true, g.K, false };
        Dial(d);
    }
    const float colX = L::kColX * k, colW = L::kColW * k;
    // 上端の左: UNO ENGINE – 起動シーケンス 04 / 05
    {
        const TextSpec brandTs = Tv(14.f, 0.28f, 1.3f, true), head = Tv(14.f, 0.04f, 1.3f), mono = Tv(14.f, 0.08f, 1.3f);
        const float y = 52.f * k;
        TextC(L"UNO ENGINE", brandTs, 52.f, y, kT1, ui);
        float x = 52.f + TextW(L"UNO ENGINE", brandTs) + 14.f;
        std::wstring hd = info.projectMode ? (info.isNew ? L"新しいプロジェクトを作成" : L"プロジェクトを開く") : L"起動シーケンス";
        if (!info.headText.empty()) hd = info.headText;
        TextC(L"—", head, x, y, kT3, ui);   // 起動画面の書体（splash_subset）にある字（en dash は無い）
        x += TextW(L"—", head) + 10.f;
        TextC(hd, head, x, y, kT2, ui);
        x += TextW(hd, head) + 10.f;
        wchar_t seq[24];
        swprintf(seq, 24, L"%02d / %02d", cur + 1, std::max(n, 1));
        TextC(seq, mono, x, y, kT1, ui);
        // 上端の右: CALIBRATION 校正中
        const std::wstring& done = info.statusDone.empty() ? kStatusDone : info.statusDone;
        const std::wstring& work = info.statusWorking.empty() ? kStatusWorking : info.statusWorking;
        const std::wstring st = f.seated ? done : work;
        const TextSpec cal = Tv(14.f, 0.28f, 1.3f), stTs = Tv(15.f, 0.f, 1.3f, true);
        const float right = g.W - 52.f;
        const float sw = TextW(st, stTs), cw = TextW(L"CALIBRATION", cal);
        TextC(st, stTs, right - sw, y, kT1, ui);
        TextC(L"CALIBRATION", cal, right - sw - 14.f - cw, y, kT3, ui);
        Line(right - sw - 14.f - cw - 14.f, y - 9.f, right - sw - 14.f - cw - 14.f, y + 9.f, kRing, ui, 1.f);
    }
    // 眉書き（線 + 説明）
    {
        const float y = 251.f * k;
        Line(colX, y, colX + 28.f, y, kRing, ui, 1.f);
        std::wstring eb = info.projectMode ? (info.isNew ? L"新規プロジェクト" : L"プロジェクト") : L"PRECISION REAL-TIME ENGINE";
        if (info.gameMode) eb = L"起動中";
        if (!info.eyebrowText.empty()) eb = info.eyebrowText;
        TextC(eb, Tv(14.f, 0.3f, 1.3f), colX + 42.f, y, kT3, ui);
    }
    // ロゴ + ワードマーク / プロジェクト名
    if (!info.projectMode && !info.gameMode)
    {
        const float K1 = 1.16f * k;
        Mark(colX + 59.5f * k, 367.f * k, K1, kT1, ui * (f.handoffPhase >= 1 ? 0.0 : 1.0));
        const float cap = 52.f * k;
        solid->SetColor(Col(kT1, ui));
        dc->SetTransform(D2D1::Matrix3x2F::Scale(cap / 100.f, cap / 100.f) * D2D1::Matrix3x2F::Translation(colX + 135.f * k, 350.f * k) *
                         D2D1::Matrix3x2F::Scale(Sc(), Sc()));
        dc->FillGeometry(wordmark.Get(), solid.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Scale(Sc(), Sc()));
        TextC(L"精度で、世界をつくる。", Tv(18.f, 0.34f, 1.4f), colX, 460.f * k, kT2, ui);
    }
    else
    {
        TextC(info.projectName, Tv(38.f, 0.f, 1.3f, true), colX, 350.f * k, kT1, ui, colW);
        if (!info.sceneName.empty()) TextC(L"シーン  " + info.sceneName, Tv(15.f, 0.04f, 1.4f), colX, 460.f * k, kT2, ui, colW);
    }
    // 実進捗の大きな数字
    {
        const TextSpec big{ 92.f * k, 92.f * k, -0.02f }, smallTs{ 28.f * k, 28.f * k, 0.f };
        const std::wstring num = GaugePercentText(info.progress);
        const float top = 639.f * k - Baseline(num, big);
        Text(num, big, colX, top, kT1, ui);
        const float w = TextW(num, big);
        Text(L"%", smallTs, colX + w + 8.f, 639.f * k - Baseline(L"%", smallTs), kT3, ui);
        TextC(info.stepTitle, Tv(20.f, 0.f, 1.4f, true), colX, 595.f * k, kT1, ui, colW, DWRITE_TEXT_ALIGNMENT_TRAILING);
        TextC(info.stepDetail, Tv(14.5f, 0.02f, 1.4f), colX, 622.f * k, kT3, ui, colW, DWRITE_TEXT_ALIGNMENT_TRAILING);
        TickBar(colX, colX + colW, 699.f * k, k, prog, ui);
    }
    // 工程の帯
    if (n > 0)
    {
        const float y = 724.f * k;
        if (g.stepBands)
        {
            const float gap = 8.f;
            const float cw = (colW - gap * (n - 1)) / static_cast<float>(n);
            for (int i = 0; i < n; ++i)
            {
                const float x = colX + i * (cw + gap);
                const SplashStepCell& s = info.steps[static_cast<size_t>(i)];
                const bool done = i < cur, now = i == cur;
                if (now) FillRect(x, y, x + cw, y + 2.f, acc, ui);
                else Line(x, y + 0.5f, x + cw, y + 0.5f, done ? kRing : kStrong, ui, 1.f);
                const TextSpec nt = Tv(14.f, 0.f, 1.3f), nm = Tv(16.f, 0.f, 1.4f, true);
                TextC(s.no, nt, x, y + 17.f, now ? kT1 : kT3, ui);
                if (done && s.sec >= 0.0)
                {
                    wchar_t t[16];
                    swprintf(t, 16, L"%.2f s", s.sec);
                    TextC(t, nt, x, y + 17.f, kT3, ui, cw, DWRITE_TEXT_ALIGNMENT_TRAILING);
                }
                TextC(s.name, nm, x, y + 41.f, now ? kT1 : (done ? kT2 : kT3), ui, cw);
            }
        }
        else
        {
            const SplashStepCell& s = info.steps[static_cast<size_t>(cur)];
            wchar_t t[24];
            swprintf(t, 24, L"%02d / %02d", cur + 1, n);
            FillRect(colX, y, colX + colW, y + 2.f, acc, ui);
            const TextSpec nt = Tv(14.f, 0.f, 1.3f), nm = Tv(16.f, 0.f, 1.4f, true);
            TextC(t, nt, colX, y + 18.f, kT1, ui);
            TextC(s.name, nm, colX + TextW(t, nt) + 12.f, y + 18.f, kT1, ui);
        }
    }
    // 左下の版情報
    {
        const TextSpec ts = Tv(14.5f, 0.02f, 1.0f);
        const float lh = std::max(20.5f * k, 20.f);
        const int nl = std::min<int>(g.verLines, static_cast<int>(info.verLines.size()) + 1);
        const float y0 = g.H - 97.f * k;
        for (int i = 0; i < nl; ++i)
        {
            const float y = y0 + i * lh;
            if (i == 0)
            {
                TextC(info.version, Tv(14.5f, 0.02f, 1.3f, true), 52.f, y, kT1, ui);
                const float w = TextW(info.version + L"  ", Tv(14.5f, 0.02f, 1.3f, true));
                if (!info.verLines.empty()) TextC(info.verLines[0], ts, 52.f + w, y, kT2, ui);
            }
            else if (static_cast<size_t>(i) < info.verLines.size()) TextC(info.verLines[static_cast<size_t>(i)], ts, 52.f, y, kT2, ui);
        }
    }
    // 右下の表題欄
    if (g.titleBlock)
    {
        struct Cell { std::wstring label, value; bool full; };
        std::vector<Cell> cells;
        cells.push_back({ L"図番", info.drawingNo, false });
        cells.push_back({ L"尺度", L"1 : 1", true });
        cells.push_back({ L"公差", L"±0.01", true });
        wchar_t seq[24];
        swprintf(seq, 24, L"%02d / %02d", cur + 1, std::max(n, 1));
        if (!info.projectName.empty()) cells.push_back({ L"プロジェクト", info.projectName, false });
        else cells.push_back({ L"工程", seq, false });
        const std::wstring& done = info.statusDone.empty() ? kStatusDone : info.statusDone;
        const std::wstring& work = info.statusWorking.empty() ? kStatusWorking : info.statusWorking;
        cells.push_back({ L"状態", f.seated ? done : work, false });
        const TextSpec lab = Tv(14.f, 0.f, 1.3f), val = Tv(15.f, 0.f, 1.3f);
        std::vector<float> cw;
        float total = 0.f;
        for (const Cell& c : cells)
        {
            if (c.full && !g.titleBlockFull) { cw.push_back(0.f); continue; }
            cw.push_back(std::max(TextW(c.label, lab), TextW(c.value, val)) + 28.f);
            total += cw.back();
        }
        const float h = 47.f * k + (k < 1.f ? 6.f : 0.f);
        const float x0 = g.W - 52.f - total, y0 = g.H - 43.f - h;
        FillRect(x0, y0, x0 + total, y0 + h, kS1, ui);
        solid->SetColor(Col(kStrong, ui));
        dc->DrawRectangle(D2D1::RectF(x0 + 0.5f, y0 + 0.5f, x0 + total - 0.5f, y0 + h - 0.5f), solid.Get(), 1.f);
        float x = x0;
        for (size_t i = 0; i < cells.size(); ++i)
        {
            if (cw[i] <= 0.f) continue;
            if (x > x0 + 1.f) Line(std::floor(x) + 0.5f, y0 + 1.f, std::floor(x) + 0.5f, y0 + h - 1.f, kHair, ui, 1.f);
            TextC(cells[i].label, lab, x + 14.f, y0 + h * 0.30f, kT3, ui);
            const bool pin = i == 0;
            TextC(cells[i].value, val, x + 14.f, y0 + h * 0.72f, kT1, ui * (pin ? f.pinT : 1.0));
            x += cw[i];
        }
    }
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    const HRESULT hr = dc->EndDraw();
    if (FAILED(hr)) { err = "EndDraw"; return false; }
    return true;
}

// 飛行窓の絵（BD-B5）: 透明な地に、ロゴの U だけ。箱 f.logoRectPx（スプラッシュの窓の左上が原点）を (offX, offY) だけずらして、現在のターゲットへ描く。
// マーク座標 (mx, my) → (x + sz/2 + (mx - 50) k, y + my k)、k = sz / 94（EditorChrome の DrawGgLogoMark と同じ規約）。dc の DPI は 96（座標は物理 px）。
bool GaugeRenderer::Impl::RenderFlight(const GaugeFrame& f, float offX, float offY)
{
    if (!dc) { err = "not initialized"; return false; }
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    if (f.handoffPhase >= 1 && f.logoRectPx[2] > 0.f)
    {
        const float sz = f.logoRectPx[2];
        const float k = sz / 94.0f;
        solid->SetColor(Col(kGaugeColors.t1));
        dc->SetTransform(D2D1::Matrix3x2F::Translation(-50.f, 0.f) * D2D1::Matrix3x2F::Scale(k, k) *
                         D2D1::Matrix3x2F::Translation(f.logoRectPx[0] + sz * 0.5f + offX, f.logoRectPx[1] + offY));
        dc->FillGeometry(markU.Get(), solid.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }
    if (FAILED(dc->EndDraw())) { err = "EndDraw(flight)"; return false; }
    return true;
}

GaugeRenderer::GaugeRenderer() : p_(std::make_unique<Impl>()) {}
bool GaugeRenderer::RenderFlight(const GaugeFrame& frame, float offX, float offY) { return p_->RenderFlight(frame, offX, offY); }
GaugeRenderer::~GaugeRenderer() = default;
void GaugeRenderer::SetLayout(const GaugeLayout& layout) { p_->layout = layout; p_->layersDirty = true; }
bool GaugeRenderer::Init(ID2D1DeviceContext* dc, IDWriteFactory* dw, float dpi) { return p_->Init(dc, dw, dpi); }
bool GaugeRenderer::Render(const GaugeFrame& frame, const SplashInfo& info) { return p_->Render(frame, info); }
double GaugeRenderer::FontLoadMs() const { return p_->fonts.LoadMs(); }
void GaugeRenderer::SetTrailLimit(int maxLines) { p_->trailLimit = std::max(0, std::min(maxLines, gauge::kTrailMaxLines)); }
void GaugeRenderer::OnDpiChanged(float dpi) { p_->dpi = dpi < 0.5f ? 1.0f : (dpi > 4.0f ? 4.0f : dpi); p_->layersDirty = true; }
const std::string& GaugeRenderer::LastError() const { return p_->err; }
unsigned GaugeRenderer::StaticBakeCount() const { return p_->bakes; }
void GaugeRenderer::SetRich(bool rich)
{
    if (p_->v2) rich = false;   // UI v2（A+）: 質感の層は使わない（平らな面）
    if (p_->rich == rich) return;
    p_->rich = rich;
    if (!rich) p_->mat.Release();
    p_->layersDirty = true;
}
bool GaugeRenderer::IsRich() const { return p_->rich; }
unsigned GaugeRenderer::MaterialGraphBuilds() const { return p_->mat.GraphBuildCount(); }
bool GaugeRenderer::MaterialReady() const { return p_->rich && p_->mat.Ready(); }
void GaugeRenderer::SetHdrSpecular(bool on, float peakScRgb) { p_->hdrSpec = on; p_->hdrPeak = peakScRgb > 0.f ? peakScRgb : 1.0f; }
void GaugeRenderer::DrawHdrSpecular()
{
    Impl& s = *p_;
    if (!s.rich || !s.hdrSpec || !s.mat.Ready() || !s.dc) return;
    s.dc->SetTransform(D2D1::Matrix3x2F::Identity());
    s.mat.DrawSpecularHdr(s.lastBezelOp, s.lastEngraveOp, s.lastDialOffX, s.lastDialOffY, s.hdrPeak);
}

// ===========================================================================
// GaugeSurface
// ===========================================================================
struct GaugeSurface::Impl
{
    float dpi = 1.0f;
    GaugeLayout layout;
    int W = 0, H = 0;
    std::string err;
    bool warp = false, comInit = false;
    double driverQueryMs = 0.0;   // CheckInterfaceSupport（UMD の版の取得）の所要。selftest が 5ms 以内を検査する
    std::wstring adapter;
    std::wstring gpuLine;      // "<名前> · <VRAM> GB · Driver <版>"
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID2D1Factory1> factory;
    ComPtr<ID2D1Device> d2dDev;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<ID2D1Bitmap1> target, readback;
    ComPtr<IDWriteFactory> dw;
    // ---- DirectComposition 用（BindSwapChain）
    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapterObj;
    ComPtr<IDXGISwapChain1> swap;
    HANDLE waitable = nullptr;           // swapchain が所有（閉じない）
    bool scMode = false, hdr = false;
    float whiteScale = 1.0f;
    ComPtr<ID2D1Bitmap1> scTarget;       // バックバッファ（GetBuffer(0)）から作ったビットマップ。ResizeBuffers の前に解放する
    ComPtr<ID2D1Effect> hdrCm, hdrFx;    // HDR: 8bit の絵（sRGB）を線形 scRGB へ換算（hdrCm）し、SDR の白レベルの倍率（hdrFx）を掛けて FP16 のバックバッファへ載せる
    ComPtr<ID2D1ColorContext> ctxSrgb, ctxScrgb;
    // ---- 飛行窓（BD-B5）
    ComPtr<IDXGISwapChain1> fswap;
    ComPtr<ID2D1Bitmap1> ftarget;
    int fw = 0, fh = 0;
    GaugeRenderer renderer;
    // GPU タイマ（検証用。EnableGpuTiming）
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Query> qDisjoint, qBegin, qEnd;
    bool timing = false, timingPending = false;

    DXGI_FORMAT ScFormat() const { return hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM; }
    UINT ScFlags() const { return DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT; }

    // スワップチェーンのバックバッファを D2D のターゲットにする（読み戻しのビットマップは作らない）
    bool MakeSwapTarget()
    {
        target.Reset(); readback.Reset(); scTarget.Reset();
        GaugeWindowPixels(layout, dpi, W, H);
        ComPtr<IDXGISurface> surf;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&surf)))) { err = "GetBuffer(0)"; return false; }
        float dx = 96.f, dy = 96.f;
        dc->GetDpi(&dx, &dy);
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                                    D2D1::PixelFormat(ScFormat(), D2D1_ALPHA_MODE_PREMULTIPLIED), dx, dy);
        if (FAILED(dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &scTarget))) { err = "CreateBitmapFromDxgiSurface"; return false; }
        if (!hdr)
        {
            target = scTarget;   // SDR: 直接描く
        }
        else
        {
            const D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(W), static_cast<UINT32>(H));
            const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            if (FAILED(dc->CreateBitmap(sz, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf), &target))) { err = "CreateBitmap(target8)"; return false; }
            if (!hdrFx)
            {
                if (FAILED(dc->CreateColorContext(D2D1_COLOR_SPACE_SRGB, nullptr, 0, &ctxSrgb)) || FAILED(dc->CreateColorContext(D2D1_COLOR_SPACE_SCRGB, nullptr, 0, &ctxScrgb)))
                { err = "CreateColorContext"; return false; }
                if (FAILED(dc->CreateEffect(CLSID_D2D1ColorManagement, &hdrCm)) || FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &hdrFx)))
                { err = "CreateEffect(hdr)"; return false; }
                hdrCm->SetValue(D2D1_COLORMANAGEMENT_PROP_SOURCE_COLOR_CONTEXT, ctxSrgb.Get());
                hdrCm->SetValue(D2D1_COLORMANAGEMENT_PROP_DESTINATION_COLOR_CONTEXT, ctxScrgb.Get());
                hdrFx->SetInputEffect(0, hdrCm.Get());
            }
            const float k = whiteScale;
            const D2D1_MATRIX_5X4_F m = D2D1::Matrix5x4F(k, 0, 0, 0,  0, k, 0, 0,  0, 0, k, 0,  0, 0, 0, 1,  0, 0, 0, 0);
            hdrFx->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
        }
        dc->SetTarget(target.Get());
        return true;
    }

    bool BindSwapChain(bool wantHdr, float white, float specPeak)
    {
        if (scMode) return true;
        if (!dxgiDev || !adapterObj) { err = "no IDXGIDevice"; return false; }
        hdr = wantHdr;
        whiteScale = white > 0.f ? white : 1.0f;
        ComPtr<IDXGIFactory2> fac;
        if (FAILED(adapterObj->GetParent(IID_PPV_ARGS(&fac)))) { err = "IDXGIFactory2"; hdr = false; return false; }
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = static_cast<UINT>(W);
        d.Height = static_cast<UINT>(H);
        d.Format = ScFormat();
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        d.Flags = ScFlags();
        if (FAILED(fac->CreateSwapChainForComposition(d3d.Get(), &d, nullptr, &swap))) { err = "CreateSwapChainForComposition"; hdr = false; return false; }
        ComPtr<IDXGISwapChain2> sc2;
        if (SUCCEEDED(swap.As(&sc2)))
        {
            sc2->SetMaximumFrameLatency(1);
            waitable = sc2->GetFrameLatencyWaitableObject();
        }
        if (hdr)
        {
            ComPtr<IDXGISwapChain3> sc3;
            if (FAILED(swap.As(&sc3)) || FAILED(sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)))
            { err = "SetColorSpace1"; swap.Reset(); waitable = nullptr; hdr = false; return false; }
        }
        dc->SetTarget(nullptr);
        scMode = true;
        if (!MakeSwapTarget())
        {
            scMode = false; swap.Reset(); waitable = nullptr; hdr = false;
            const std::string keep = err;
            MakeTarget();
            err = keep;
            return false;
        }
        renderer.SetHdrSpecular(hdr, specPeak > 0.f ? specPeak : static_cast<float>(material::HdrSpecularPeakScRgb(0.0, whiteScale)));
        return true;
    }

    bool MakeTarget()
    {
        if (scMode) return MakeSwapTarget();
        target.Reset(); readback.Reset();
        GaugeWindowPixels(layout, dpi, W, H);
        const D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(W), static_cast<UINT32>(H));
        const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        if (FAILED(dc->CreateBitmap(sz, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf), &target))) { err = "CreateBitmap(target)"; return false; }
        if (FAILED(dc->CreateBitmap(sz, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, pf), &readback)))
        { err = "CreateBitmap(readback)"; return false; }
        dc->SetTarget(target.Get());
        return true;
    }

    bool Init(float dpiScale, const GaugeLayout& lay, bool forceWarp)
    {
        dpi = dpiScale < 0.5f ? 1.0f : (dpiScale > 4.0f ? 4.0f : dpiScale);
        layout = lay;
        const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        comInit = SUCCEEDED(hrCom);
        const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
        HRESULT hr = E_FAIL;
        if (!forceWarp)
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &d3d, nullptr, nullptr);
        if (FAILED(hr))
        {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &d3d, nullptr, nullptr);
            warp = SUCCEEDED(hr);
        }
        if (FAILED(hr)) { err = "D3D11CreateDevice"; return false; }
        ComPtr<IDXGIDevice>& dxgi = dxgiDev;
        if (FAILED(d3d.As(&dxgi))) { err = "IDXGIDevice"; return false; }
        dxgi->GetAdapter(&adapterObj);
        {
            ComPtr<IDXGIAdapter> ad;
            DXGI_ADAPTER_DESC d{};
            if (SUCCEEDED(dxgi->GetAdapter(&ad)) && SUCCEEDED(ad->GetDesc(&d)))
            {
                adapter = d.Description;
                LARGE_INTEGER umd{};
                std::wstring drv = L"unknown";
                LARGE_INTEGER q0{}, q1{}, qf{};
                QueryPerformanceCounter(&q0);
                const bool umdOk = SUCCEEDED(ad->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd));
                QueryPerformanceCounter(&q1);
                QueryPerformanceFrequency(&qf);
                if (qf.QuadPart > 0) driverQueryMs = 1000.0 * static_cast<double>(q1.QuadPart - q0.QuadPart) / static_cast<double>(qf.QuadPart);
                if (umdOk)
                    drv = FormatDriverVersion(d.VendorId, static_cast<unsigned>((umd.HighPart >> 16) & 0xFFFF), static_cast<unsigned>(umd.HighPart & 0xFFFF),
                                              static_cast<unsigned>((umd.LowPart >> 16) & 0xFFFF), static_cast<unsigned>(umd.LowPart & 0xFFFF));
                gpuLine = FormatGpuLine(adapter, static_cast<std::uint64_t>(d.DedicatedVideoMemory), drv);
            }
        }
        D2D1_FACTORY_OPTIONS fo{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, reinterpret_cast<void**>(factory.GetAddressOf()))))
        { err = "D2D1CreateFactory"; return false; }
        if (FAILED(factory->CreateDevice(dxgi.Get(), &d2dDev))) { err = "ID2D1Factory1::CreateDevice"; return false; }
        if (FAILED(d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) { err = "CreateDeviceContext"; return false; }
        ComPtr<IDWriteFactory5> f5;
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5), reinterpret_cast<IUnknown**>(f5.GetAddressOf()))))
            dw = f5;
        else if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dw.GetAddressOf()))))
        { err = "DWriteCreateFactory"; return false; }
        if (!MakeTarget()) return false;
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);   // 検査（黄の画素）はグレースケール AA 前提
        dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        renderer.SetLayout(layout);
        if (!renderer.Init(dc.Get(), dw.Get(), dpi)) { err = renderer.LastError(); return false; }
        return true;
    }
};

GaugeSurface::GaugeSurface() : p_(std::make_unique<Impl>()) {}
GaugeSurface::~GaugeSurface()
{
    const bool ci = p_->comInit;
    p_.reset();
    if (ci) CoUninitialize();
}
bool GaugeSurface::Init(float dpiScale, const GaugeLayout& layout, bool forceWarp) { return p_->Init(dpiScale, layout, forceWarp); }
int GaugeSurface::Width() const { return p_->W; }
int GaugeSurface::Height() const { return p_->H; }
bool GaugeSurface::Draw(const GaugeFrame& frame, const SplashInfo& info)
{
    Impl& s = *p_;
    const bool t = s.timing && s.ctx && s.qDisjoint && s.qBegin && s.qEnd;
    if (t) { s.ctx->Begin(s.qDisjoint.Get()); s.ctx->End(s.qBegin.Get()); }
    const bool ok = s.renderer.Render(frame, info);
    if (t) { s.ctx->End(s.qEnd.Get()); s.ctx->End(s.qDisjoint.Get()); s.timingPending = true; }
    if (!ok) { s.err = s.renderer.LastError(); return false; }
    if (s.scMode && s.hdr)
    {
        // 8bit の絵（sRGB）を SDR の白レベルの倍率つきで FP16 のバックバッファへ載せる（D2D が sRGB → 線形 scRGB へ換算する）
        s.dc->SetTarget(s.scTarget.Get());
        s.dc->BeginDraw();
        s.dc->SetTransform(D2D1::Matrix3x2F::Identity());
        s.dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        s.hdrCm->SetInput(0, s.target.Get());
        s.dc->DrawImage(s.hdrFx.Get());
        s.renderer.DrawHdrSpecular();   // 「リッチ」の鏡面だけ SDR の白レベルを超えて足す（標準・SDR では何もしない）
        const HRESULT hr = s.dc->EndDraw();
        s.hdrCm->SetInput(0, nullptr);
        s.dc->SetTarget(s.target.Get());
        if (FAILED(hr)) { s.err = "EndDraw(hdr)"; return false; }
    }
    return true;
}
bool GaugeSurface::EnableGpuTiming(bool on)
{
    Impl& s = *p_;
    s.timing = false;
    if (!on) return true;
    if (!s.ctx) s.d3d->GetImmediateContext(&s.ctx);
    D3D11_QUERY_DESC d{};
    d.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    if (FAILED(s.d3d->CreateQuery(&d, &s.qDisjoint))) return false;
    d.Query = D3D11_QUERY_TIMESTAMP;
    if (FAILED(s.d3d->CreateQuery(&d, &s.qBegin)) || FAILED(s.d3d->CreateQuery(&d, &s.qEnd))) return false;
    s.timing = s.ctx != nullptr;
    return s.timing;
}
double GaugeSurface::LastGpuMs() const
{
    const Impl& s = *p_;
    if (!s.timing || !s.timingPending) return -1.0;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    UINT64 t0 = 0, t1 = 0;
    // フラグ 0 で 1 回だけ読む（待たない。CopyPixels の同期の後なので通常は読める）
    if (s.ctx->GetData(s.qDisjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || dj.Disjoint || dj.Frequency == 0) return -1.0;
    if (s.ctx->GetData(s.qBegin.Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return -1.0;
    if (s.ctx->GetData(s.qEnd.Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return -1.0;
    return static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(dj.Frequency);
}
bool GaugeSurface::CopyPixels(std::uint8_t* dst, int dstPitch)
{
    Impl& s = *p_;
    if (s.scMode || !s.readback) return false;   // スワップチェーンのモードでは読み戻さない
    if (FAILED(s.readback->CopyFromBitmap(nullptr, s.target.Get(), nullptr))) return false;
    D2D1_MAPPED_RECT m{};
    if (FAILED(s.readback->Map(D2D1_MAP_OPTIONS_READ, &m))) return false;
    const size_t rowBytes = static_cast<size_t>(s.W) * 4;
    for (int y = 0; y < s.H; ++y)
        std::memcpy(dst + static_cast<size_t>(y) * static_cast<size_t>(dstPitch), m.bits + static_cast<size_t>(y) * m.pitch, rowBytes);
    s.readback->Unmap();
    return true;
}
bool GaugeSurface::OnDpiChanged(float dpiScale)
{
    Impl& s = *p_;
    s.dpi = dpiScale < 0.5f ? 1.0f : (dpiScale > 4.0f ? 4.0f : dpiScale);
    s.dc->SetTarget(nullptr);
    bool ok = false;
    if (s.scMode)
    {
        // D2D のターゲット（バックバッファのビットマップ）を ResizeBuffers の前に必ず解放する
        s.scTarget.Reset(); s.target.Reset();
        if (!s.ctx) s.d3d->GetImmediateContext(&s.ctx);
        if (s.ctx) { s.ctx->ClearState(); s.ctx->Flush(); }
        GaugeWindowPixels(s.layout, s.dpi, s.W, s.H);
        ok = SUCCEEDED(s.swap->ResizeBuffers(0, static_cast<UINT>(s.W), static_cast<UINT>(s.H), DXGI_FORMAT_UNKNOWN, s.ScFlags())) && s.MakeSwapTarget();
        if (!ok) s.err = "ResizeBuffers";
    }
    else ok = s.MakeTarget();   // 失敗したら描けない（呼び側が従来の経路へ切り替える。次の Draw も失敗を返す）
    s.renderer.OnDpiChanged(s.dpi);
    return ok;
}
const std::string& GaugeSurface::LastError() const { return p_->err; }
bool GaugeSurface::UsedWarp() const { return p_->warp; }
std::wstring GaugeSurface::AdapterName() const { return p_->adapter; }
std::wstring GaugeSurface::GpuInfoLine() const
{
    // WARP（ソフトウェア）はアダプタ名もドライバ版も意味を持たないので "WARP · Driver —" に固定する
    if (p_->warp) return FormatGpuLine(L"WARP", 0, L"—");
    return p_->gpuLine.empty() ? FormatGpuLine(p_->adapter, 0, L"unknown") : p_->gpuLine;
}
double GaugeSurface::DriverQueryMs() const { return p_->driverQueryMs; }
unsigned GaugeSurface::StaticBakeCount() const { return p_->renderer.StaticBakeCount(); }
double GaugeSurface::FontLoadMs() const { return p_->renderer.FontLoadMs(); }
void GaugeSurface::SetTrailLimit(int maxLines) { p_->renderer.SetTrailLimit(maxLines); }
bool GaugeSurface::BindSwapChain(bool hdr, float sdrWhiteScale, float specularPeakScRgb) { return p_->BindSwapChain(hdr, sdrWhiteScale, specularPeakScRgb); }
void GaugeSurface::SetRich(bool rich) { p_->renderer.SetRich(rich); }
bool GaugeSurface::IsRich() const { return p_->renderer.IsRich(); }
bool GaugeSurface::MaterialReady() const { return p_->renderer.MaterialReady(); }
unsigned GaugeSurface::MaterialGraphBuilds() const { return p_->renderer.MaterialGraphBuilds(); }
bool GaugeSurface::HasSwapChain() const { return p_->scMode; }
bool GaugeSurface::IsHdr() const { return p_->scMode && p_->hdr; }
IUnknown* GaugeSurface::SwapChain() const { return p_->swap.Get(); }
void* GaugeSurface::FrameLatencyWaitable() const { return p_->waitable; }
void* GaugeSurface::DxgiDevice() const { return p_->dxgiDev.Get(); }
void* GaugeSurface::Adapter() const { return p_->adapterObj.Get(); }
bool GaugeSurface::PresentSwapChain()
{
    Impl& s = *p_;
    if (!s.scMode) return false;
    const HRESULT hr = s.swap->Present(1, 0);
    if (FAILED(hr)) { s.err = "Present"; return false; }
    return true;   // DXGI_STATUS_OCCLUDED などの成功コードは通す
}
// ---------------------------------------------------------------- 飛行窓（BD-B5）

bool GaugeSurface::CreateFlight(int w, int h)
{
    Impl& s = *p_;
    if (s.fswap) return true;
    if (!s.scMode || !s.adapterObj || w <= 0 || h <= 0) { s.err = "CreateFlight: no swapchain mode"; return false; }
    ComPtr<IDXGIFactory2> fac;
    if (FAILED(s.adapterObj->GetParent(IID_PPV_ARGS(&fac)))) { s.err = "IDXGIFactory2(flight)"; return false; }
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = static_cast<UINT>(w);
    d.Height = static_cast<UINT>(h);
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.Scaling = DXGI_SCALING_STRETCH;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(fac->CreateSwapChainForComposition(s.d3d.Get(), &d, nullptr, &s.fswap))) { s.err = "CreateSwapChainForComposition(flight)"; return false; }
    ComPtr<IDXGISurface> surf;
    float dx = 96.f, dy = 96.f;
    s.dc->GetDpi(&dx, &dy);
    const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dx, dy);
    if (FAILED(s.fswap->GetBuffer(0, IID_PPV_ARGS(&surf))) || FAILED(s.dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &s.ftarget)))
    {
        s.err = "flight target";
        s.fswap.Reset();
        return false;
    }
    s.fw = w; s.fh = h;
    return true;
}
bool GaugeSurface::HasFlight() const { return p_->fswap != nullptr; }
IUnknown* GaugeSurface::FlightSwapChain() const { return p_->fswap.Get(); }
bool GaugeSurface::DrawFlight(const GaugeFrame& frame, float offX, float offY)
{
    Impl& s = *p_;
    if (!s.fswap || !s.ftarget) return false;
    s.dc->SetTarget(s.ftarget.Get());
    const bool ok = s.renderer.RenderFlight(frame, offX, offY);
    s.dc->SetTarget(s.target.Get());
    if (!ok) s.err = s.renderer.LastError();
    return ok;
}
bool GaugeSurface::PresentFlight()
{
    Impl& s = *p_;
    if (!s.fswap) return false;
    const HRESULT hr = s.fswap->Present(0, 0);
    if (FAILED(hr)) { s.err = "Present(flight)"; return false; }
    return true;
}
void GaugeSurface::ReleaseFlight()
{
    Impl& s = *p_;
    if (!s.fswap) return;
    s.ftarget.Reset();
    s.fswap.Reset();
    s.fw = s.fh = 0;
    if (!s.ctx) s.d3d->GetImmediateContext(&s.ctx);
    if (s.ctx) { s.ctx->ClearState(); s.ctx->Flush(); }   // バッファの解放を GPU に促す（VRAM が引き継ぎのあとで 0 に戻る）
}
bool GaugeSurface::DumpFlight(const GaugeFrame& frame, int w, int h, float offX, float offY, std::vector<std::uint8_t>& bgra)
{
    Impl& s = *p_;
    if (w <= 0 || h <= 0) return false;
    const D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(h));
    const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    ComPtr<ID2D1Bitmap1> tgt, rb;
    if (FAILED(s.dc->CreateBitmap(sz, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf), &tgt))) { s.err = "CreateBitmap(flight target)"; return false; }
    if (FAILED(s.dc->CreateBitmap(sz, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, pf), &rb))) { s.err = "CreateBitmap(flight readback)"; return false; }
    s.dc->SetTarget(tgt.Get());
    const bool ok = s.renderer.RenderFlight(frame, offX, offY);
    s.dc->SetTarget(s.target.Get());
    if (!ok) { s.err = s.renderer.LastError(); return false; }
    if (FAILED(rb->CopyFromBitmap(nullptr, tgt.Get(), nullptr))) return false;
    D2D1_MAPPED_RECT m{};
    if (FAILED(rb->Map(D2D1_MAP_OPTIONS_READ, &m))) return false;
    bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    for (int y = 0; y < h; ++y) std::memcpy(bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4, m.bits + static_cast<size_t>(y) * m.pitch, static_cast<size_t>(w) * 4);
    rb->Unmap();
    return true;
}
double GaugeSurface::LocalVramMb() const
{
    const Impl& s = *p_;
    if (!s.adapterObj) return -1.0;
    ComPtr<IDXGIAdapter3> a3;
    if (FAILED(s.adapterObj.As(&a3))) return -1.0;
    DXGI_QUERY_VIDEO_MEMORY_INFO vi{};
    if (FAILED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vi))) return -1.0;
    return static_cast<double>(vi.CurrentUsage) / (1024.0 * 1024.0);
}

bool GaugeSurface::DebugReadBackbuffer(void* dst, int dstPitch)
{
    Impl& s = *p_;
    if (!s.scMode) return false;
    ComPtr<ID3D11Texture2D> buf;
    if (FAILED(s.swap->GetBuffer(0, IID_PPV_ARGS(&buf)))) return false;
    D3D11_TEXTURE2D_DESC d{};
    buf->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(s.d3d->CreateTexture2D(&d, nullptr, &st))) return false;
    if (!s.ctx) s.d3d->GetImmediateContext(&s.ctx);
    s.ctx->CopyResource(st.Get(), buf.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(s.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    const size_t row = static_cast<size_t>(s.W) * (s.hdr ? 8 : 4);
    for (int y = 0; y < s.H; ++y)
        std::memcpy(static_cast<std::uint8_t*>(dst) + static_cast<size_t>(y) * static_cast<size_t>(dstPitch),
                    static_cast<const std::uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, row);
    s.ctx->Unmap(st.Get(), 0);
    return true;
}

} // namespace dx12e::splash
