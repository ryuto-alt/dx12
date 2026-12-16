#include "core/loading/LoadingOverlay.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>

#include "core/SplashGame.h"
#include "core/SplashGaugeRenderer.h"
#include "core/SplashInfoText.h"
#include "core/vfs/Vfs.h"

namespace dx12e::loading
{
namespace
{
using Microsoft::WRL::ComPtr;
namespace sp = dx12e::splash;

constexpr float kStyleFadeInMs = 180.0f;   // 重ね窓を出してから、様式の絵が下地（覆い切った絵）の上に現れるまで
constexpr float kRevealFadeMs  = 250.0f;   // 新シーンの最初のフレームのあとの不透明度の下げ
constexpr double kFirstPresentTimeoutMs = 1500.0;

double QpcMs()
{
    static const double freq = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return static_cast<double>(f.QuadPart); }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / freq;
}

std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

D2D1_COLOR_F Rgb(uint32_t rgb, float a = 1.0f)
{
    return D2D1::ColorF(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                        static_cast<float>(rgb & 0xFF) / 255.0f, a);
}

std::vector<uint8_t> DefaultLoader(const std::string& rel) { return vfs::ReadAsset(rel); }

// ---------------------------------------------------------------- D3D11 + D2D + DWrite + WIC

struct Gfx
{
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<IDWriteFactory> dw;
    ComPtr<IWICImagingFactory> wic;
    std::string adapterName;
    bool warp = false;

    bool Init(bool forceWarp, std::string& err)
    {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = E_FAIL;
        if (!forceWarp)
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 3, D3D11_SDK_VERSION, &d3d, nullptr, &ctx);
        if (FAILED(hr))
        {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 3, D3D11_SDK_VERSION, &d3d, nullptr, &ctx);
            warp = true;
        }
        if (FAILED(hr)) { err = "D3D11CreateDevice"; return false; }
        if (FAILED(d3d.As(&dxgi))) { err = "IDXGIDevice"; return false; }
        ComPtr<IDXGIAdapter> ad;
        if (FAILED(dxgi->GetAdapter(&ad))) { err = "GetAdapter"; return false; }
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(ad->GetDesc(&desc)))
        {
            char buf[256]{};
            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, buf, sizeof(buf) - 1, nullptr, nullptr);
            adapterName = warp ? "WARP" : buf;
        }
        if (FAILED(ad->GetParent(IID_PPV_ARGS(&factory)))) { err = "IDXGIFactory2"; return false; }
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, reinterpret_cast<void**>(d2dFactory.GetAddressOf())))) { err = "D2D1CreateFactory"; return false; }
        if (FAILED(d2dFactory->CreateDevice(dxgi.Get(), &d2dDevice))) { err = "ID2D1Device"; return false; }
        if (FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) { err = "ID2D1DeviceContext"; return false; }
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dw.GetAddressOf())))) { err = "DWriteCreateFactory"; return false; }
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) { err = "WICImagingFactory"; return false; }
        return true;
    }

    ComPtr<ID2D1Bitmap1> MakeTargetBitmap(UINT w, UINT h)
    {
        ComPtr<ID2D1Bitmap1> bmp;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &bp, &bmp);
        return bmp;
    }

    ComPtr<ID2D1Bitmap1> DecodeImage(const std::vector<uint8_t>& bytes)
    {
        ComPtr<ID2D1Bitmap1> out;
        if (bytes.empty() || bytes.size() > (256u << 20)) return out;
        ComPtr<IWICStream> stream;
        if (FAILED(wic->CreateStream(&stream))) return out;
        if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size())))) return out;
        ComPtr<IWICBitmapDecoder> dec;
        if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return out;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(dec->GetFrame(0, &frame))) return out;
        UINT w = 0, h = 0;
        frame->GetSize(&w, &h);
        if (w == 0 || h == 0 || w > 8192 || h > 8192) return out;
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wic->CreateFormatConverter(&conv))) return out;
        if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return out;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        dc->CreateBitmapFromWicBitmap(conv.Get(), &bp, &out);
        return out;
    }

    ComPtr<ID2D1Bitmap1> BitmapFromBgra(const uint8_t* bgra, int w, int h)
    {
        ComPtr<ID2D1Bitmap1> out;
        if (!bgra || w <= 0 || h <= 0) return out;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        dc->CreateBitmap(D2D1::SizeU(static_cast<UINT>(w), static_cast<UINT>(h)), bgra, static_cast<UINT>(w) * 4, &bp, &out);
        return out;
    }
};

// ---------------------------------------------------------------- 描画（様式ごと）

struct PaintInput
{
    double tMs = 0.0;            // 重ね窓を出してからの経過
    float progress = 0.0f;       // 表示用（イージング済み・単調）
    bool finishing = false;
    std::wstring label;          // 段の名前
    std::wstring tip;
    float styleAlpha = 1.0f;     // 様式の絵の濃さ（下地からのフェードイン）
    float outAlpha = 1.0f;       // 全体の濃さ（クロスフェードの不透明度）
    uint32_t itemsDone = 0, itemsTotal = 0;
    int stage = 0;               // LoadStage（0..6）。ゲージの工程の名前と位置になる
};

// ロード画面の工程（S0〜S6 を 4 つにまとめる）。起動画面の工程名（コア / デバイス…）は使わない。
constexpr int kLoadStepCount = 4;
const wchar_t* LoadStepName(int step)
{
    static const wchar_t* const k[kLoadStepCount] = {L"シーン", L"アセット", L"構築", L"仕上げ"};
    return step >= 0 && step < kLoadStepCount ? k[step] : L"";
}
int LoadStepOfStage(int stage)
{
    switch (stage)
    {
    case 0: case 1: return 0;   // 受付・覆い
    case 2: return 1;           // 準備（読み出し・デコード）
    case 3: case 4: return 2;   // 登録・構築
    default: return 3;          // 仕上げ・開く
    }
}

class Painter
{
public:
    bool Init(Gfx& g, int w, int h, ImageLoader loader, std::function<void(const std::string&)> log)
    {
        m_g = &g;
        m_loader = loader ? std::move(loader) : ImageLoader(DefaultLoader);
        m_log = std::move(log);
        return Resize(w, h);
    }

    bool Resize(int w, int h)
    {
        m_w = std::max(16, w);
        m_h = std::max(16, h);
        m_scene = m_g->MakeTargetBitmap(static_cast<UINT>(m_w), static_cast<UINT>(m_h));
        if (!m_scene) return false;
        m_g->dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &m_brush);
        m_formats.clear();
        m_gaugeReady = false;   // レイアウトが変わる
        return m_brush != nullptr;
    }

    void SetConfig(const LoadingConfig& cfg, uint32_t seed)
    {
        m_cfg = cfg;
        m_bg.Reset();
        m_images.clear();
        m_gaugeReady = false;
        m_drv = std::make_unique<sp::GaugeSlowDriver>();
        m_seed = seed;
        // 背景画像（複数ならランダム）
        if (!cfg.images.empty() && cfg.style != LoadingStyle::Gauge && cfg.style != LoadingStyle::Minimal)
        {
            const size_t i = static_cast<size_t>(seed % cfg.images.size());
            m_bg = LoadImage(cfg.images[i]);
        }
        if (cfg.style == LoadingStyle::Custom)
            for (const CustomElement& e : cfg.elements)
                if (e.kind == CustomElement::Kind::Image) LoadImage(e.image);
    }

    // 1 枚だけ捨て描きする（静的な層・書体・画像のキャッシュを、窓を出す前に作っておく。最初の Present の遅れを防ぐ）
    bool Warm()
    {
        PaintInput in;
        in.styleAlpha = 0.0f;
        const bool ok = Paint(in);
        m_gaugeReady = m_gaugeReady && m_cfg.style == LoadingStyle::Gauge;
        if (m_drv) m_drv = std::make_unique<sp::GaugeSlowDriver>();   // 動きの時計は本番の最初から
        m_drvStartMs = 0.0;
        return ok;
    }

    void SetCover(const uint8_t* bgra, int w, int h) { m_cover = m_g->BitmapFromBgra(bgra, w, h); }
    void ClearCover() { m_cover.Reset(); }
    ID2D1Bitmap1* Scene() const { return m_scene.Get(); }
    int Width() const { return m_w; }
    int Height() const { return m_h; }

    // 1 枚描く。結果は m_scene（premultiplied）。false = デバイス消失など
    bool Paint(const PaintInput& in)
    {
        ID2D1DeviceContext* dc = m_g->dc.Get();
        float styleA = std::clamp(in.styleAlpha, 0.0f, 1.0f);
        // 下地（覆い切った絵 / 設定の地色）
        dc->SetTarget(m_scene.Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        const bool gauge = m_cfg.style == LoadingStyle::Gauge;
        const uint32_t baseRgb = gauge ? 0x131312u : m_cfg.backgroundRgb;
        dc->Clear(Rgb(baseRgb));
        if (m_cover) dc->DrawBitmap(m_cover.Get(), D2D1::RectF(0, 0, static_cast<float>(m_w), static_cast<float>(m_h)), 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
        HRESULT hr = dc->EndDraw();
        if (FAILED(hr)) return false;

        bool ok = true;
        switch (m_cfg.style)
        {
        case LoadingStyle::Gauge:   ok = PaintGauge(in, styleA); break;
        case LoadingStyle::KeyArt:  ok = PaintKeyArt(in, styleA); break;
        case LoadingStyle::Minimal: ok = PaintMinimal(in, styleA); break;
        case LoadingStyle::Custom:  ok = PaintCustom(in, styleA); break;
        }
        return ok;
    }

private:
    ComPtr<ID2D1Bitmap1> LoadImage(const std::string& rel)
    {
        auto it = m_images.find(rel);
        if (it != m_images.end()) return it->second;
        ComPtr<ID2D1Bitmap1> bmp = m_g->DecodeImage(m_loader(rel));
        if (!bmp && m_log) m_log("ロード画面: 画像を読めません: " + rel);
        m_images[rel] = bmp;
        return bmp;
    }

    float Ui() const { return std::clamp(static_cast<float>(m_h) / 720.0f, 0.6f, 3.0f); }

    IDWriteTextFormat* Format(float size, bool bold, DWRITE_TEXT_ALIGNMENT al)
    {
        const uint32_t key = static_cast<uint32_t>(size * 4.0f) * 8u + (bold ? 4u : 0u) + static_cast<uint32_t>(al);
        auto it = m_formats.find(key);
        if (it != m_formats.end()) return it->second.Get();
        ComPtr<IDWriteTextFormat> f;
        if (FAILED(m_g->dw->CreateTextFormat(L"Yu Gothic UI", nullptr, bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"ja-JP", &f)))
            if (FAILED(m_g->dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f)))
                return nullptr;
        f->SetTextAlignment(al);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        m_formats[key] = f;
        return f.Get();
    }

    void Text(const std::wstring& s, float size, bool bold, uint32_t rgb, float a, float x, float y, float maxW, DWRITE_TEXT_ALIGNMENT al)
    {
        if (s.empty() || a <= 0.0f) return;
        IDWriteTextFormat* f = Format(size, bold, al);
        if (!f) return;
        m_brush->SetColor(Rgb(rgb, a));
        m_g->dc->DrawText(s.c_str(), static_cast<UINT32>(s.size()), f, D2D1::RectF(x, y, x + maxW, y + size * 4.0f), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
    }

    void FillRect(float x, float y, float w, float h, uint32_t rgb, float a)
    {
        m_brush->SetColor(Rgb(rgb, a));
        m_g->dc->FillRectangle(D2D1::RectF(x, y, x + w, y + h), m_brush.Get());
    }

    // 画面いっぱい（cover: 余白なし・中央切り抜き）
    void DrawCover(ID2D1Bitmap1* bmp, float a)
    {
        const D2D1_SIZE_F bs = bmp->GetSize();
        const float W = static_cast<float>(m_w), H = static_cast<float>(m_h);
        const float k = std::max(W / bs.width, H / bs.height);
        const float dw = bs.width * k, dh = bs.height * k;
        m_g->dc->DrawBitmap(bmp, D2D1::RectF((W - dw) * 0.5f, (H - dh) * 0.5f, (W + dw) * 0.5f, (H + dh) * 0.5f), a, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    }

    void DrawTipAndCaption(const PaintInput& in, uint32_t accent, float a, bool caption)
    {
        const float ui = Ui();
        const float W = static_cast<float>(m_w), H = static_cast<float>(m_h);
        if (!in.tip.empty()) Text(in.tip, 18.0f * ui, false, 0xE6E2DA, 0.92f * a, W * 0.1f, H - 96.0f * ui, W * 0.8f, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (caption)
        {
            const std::wstring c = !m_cfg.caption.empty() ? Widen(m_cfg.caption) : (in.label.empty() ? std::wstring(L"読み込み中") : in.label);
            Text(c, 16.0f * ui, true, accent, 0.95f * a, 40.0f * ui, H - 52.0f * ui, W * 0.6f, DWRITE_TEXT_ALIGNMENT_LEADING);
        }
    }

    bool PaintGauge(const PaintInput& in, float a)
    {
        ID2D1DeviceContext* dc = m_g->dc.Get();
        if (!m_gaugeReady)
        {
            m_layout = sp::PickGaugeLayout(static_cast<double>(m_w), static_cast<double>(m_h));
            sp::GaugeWindowPixels(m_layout, 1.0f, m_gw, m_gh);
            m_gaugeBmp = m_g->MakeTargetBitmap(static_cast<UINT>(m_gw), static_cast<UINT>(m_gh));
            if (!m_gaugeBmp) return false;
            m_gauge = std::make_unique<sp::GaugeRenderer>();
            m_gauge->SetLayout(m_layout);
            dc->SetTarget(m_gaugeBmp.Get());
            if (!m_gauge->Init(dc, m_g->dw.Get(), 1.0f)) { if (m_log) m_log("ロード画面: ゲージの初期化に失敗: " + m_gauge->LastError()); return false; }
            m_gaugeReady = true;
            m_info = sp::SplashInfo{};
            m_info.gameMode = true;
            m_info.loadingMode = true;   // UI v2 では中央 1 列の文字盤の並び（v2 OFF の描き方は見ない）
            m_info.projectName = L"";
            m_info.drawingNo = L"UN-LD";
            m_info.hasAccent = m_cfg.hasAccent;
            m_info.accentRgb = m_cfg.accentRgb;
            // 起動画面の文言は使わない（既定は「読み込み中」。loading.json の caption で変えられる）
            m_info.eyebrowText = m_cfg.caption.empty() ? L"読み込み中" : Widen(m_cfg.caption);
            m_info.headText = L"読み込み";
            m_info.statusWorking = L"読み込み中";
            m_info.statusDone = L"完了";
            for (int i = 0; i < kLoadStepCount; ++i)
            {
                sp::SplashStepCell c;
                wchar_t no[8];
                std::swprintf(no, 8, L"%02d", i + 1);
                c.no = no;
                c.name = LoadStepName(i);
                m_info.steps.push_back(std::move(c));
            }
            m_drvStartMs = in.tMs;
        }
        const double t = in.tMs - m_drvStartMs;
        m_drv->Update(t, in.progress, in.finishing);
        m_drv->TakeCues();   // 音は鳴らさない（キューを捨てる）
        const sp::GaugeFrame fr = m_drv->Frame(t);
        m_info.progress = in.progress;
        m_info.stepCur = LoadStepOfStage(in.stage);
        m_info.stepTitle = in.label.empty() ? std::wstring(LoadStepName(m_info.stepCur)) + L"を読み込み中" : in.label;
        m_info.stepDetail = in.tip;
        dc->SetTarget(m_gaugeBmp.Get());
        if (!m_gauge->Render(fr, m_info)) return false;
        dc->SetTarget(m_scene.Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        const float W = static_cast<float>(m_w), H = static_cast<float>(m_h);
        const float k = std::min(W / static_cast<float>(m_gw), H / static_cast<float>(m_gh));
        const float dw = static_cast<float>(m_gw) * k, dh = static_cast<float>(m_gh) * k;
        dc->DrawBitmap(m_gaugeBmp.Get(), D2D1::RectF((W - dw) * 0.5f, (H - dh) * 0.5f, (W + dw) * 0.5f, (H + dh) * 0.5f), a, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        return SUCCEEDED(dc->EndDraw());
    }

    bool PaintKeyArt(const PaintInput& in, float a)
    {
        ID2D1DeviceContext* dc = m_g->dc.Get();
        dc->SetTarget(m_scene.Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        const float ui = Ui();
        const float W = static_cast<float>(m_w), H = static_cast<float>(m_h);
        const uint32_t accent = m_cfg.hasAccent ? m_cfg.accentRgb : 0xF0C23Bu;
        if (m_bg) DrawCover(m_bg.Get(), a);
        else FillRect(0, 0, W, H, 0x131312u, a);
        // 下部の進捗バー（細い線 + 進み）
        const float bh = std::max(3.0f, 5.0f * ui);
        FillRect(0, H - bh, W, bh, 0xFFFFFFu, 0.16f * a);
        FillRect(0, H - bh, W * std::clamp(in.progress, 0.0f, 1.0f), bh, accent, a);
        DrawTipAndCaption(in, accent, a, true);
        return SUCCEEDED(dc->EndDraw());
    }

    bool PaintMinimal(const PaintInput& in, float a)
    {
        ID2D1DeviceContext* dc = m_g->dc.Get();
        dc->SetTarget(m_scene.Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        const float ui = Ui();
        const float W = static_cast<float>(m_w), H = static_cast<float>(m_h);
        const uint32_t accent = m_cfg.hasAccent ? m_cfg.accentRgb : 0xE6E2DAu;
        // 12 個の点が 1 秒で 1 周する回転マーク（右下）
        const float cx = W - 56.0f * ui, cy = H - 56.0f * ui, r = 14.0f * ui, dr = 2.4f * ui;
        const double phase = std::fmod(in.tMs / 1000.0, 1.0) * 12.0;
        for (int i = 0; i < 12; ++i)
        {
            const double ang = static_cast<double>(i) * 3.14159265358979 / 6.0;
            double d = phase - static_cast<double>(i);
            d = d - std::floor(d / 12.0) * 12.0;                  // 0..12（先頭が最も濃い）
            const float al = static_cast<float>(0.12 + 0.88 * std::exp(-d * 0.45)) * a;
            m_brush->SetColor(Rgb(accent, al));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + static_cast<float>(std::sin(ang)) * r, cy - static_cast<float>(std::cos(ang)) * r), dr, dr), m_brush.Get());
        }
        if (!in.tip.empty()) Text(in.tip, 16.0f * ui, false, 0xB4AFA6, 0.85f * a, W * 0.1f, H - 90.0f * ui, W * 0.8f, DWRITE_TEXT_ALIGNMENT_CENTER);
        return SUCCEEDED(dc->EndDraw());
    }

    bool PaintCustom(const PaintInput& in, float a)
    {
        ID2D1DeviceContext* dc = m_g->dc.Get();
        dc->SetTarget(m_scene.Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        const float ui = Ui();
        const float W = static_cast<float>(m_w), H = static_cast<float>(m_h);
        const uint32_t accent = m_cfg.hasAccent ? m_cfg.accentRgb : 0xF0C23Bu;
        if (m_bg) DrawCover(m_bg.Get(), a);
        for (const CustomElement& e : m_cfg.elements)
        {
            const KeyframeValue kv = EvalKeyframes(e.keys, static_cast<float>(in.tMs), e.loop);
            const float al = std::clamp(kv.opacity, 0.0f, 1.0f) * a;
            if (al <= 0.0f) continue;
            const float cx = kv.x * W, cy = kv.y * H;
            const float ew = e.width * W * kv.scale, eh = e.height * H * kv.scale;
            dc->SetTransform(D2D1::Matrix3x2F::Rotation(kv.rotationDeg, D2D1::Point2F(cx, cy)));
            switch (e.kind)
            {
            case CustomElement::Kind::Image:
                if (auto it = m_images.find(e.image); it != m_images.end() && it->second)
                    dc->DrawBitmap(it->second.Get(), D2D1::RectF(cx - ew * 0.5f, cy - eh * 0.5f, cx + ew * 0.5f, cy + eh * 0.5f), al, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                break;
            case CustomElement::Kind::Text:
            {
                std::wstring s = Widen(e.text);
                if (const size_t p = s.find(L"{percent}"); p != std::wstring::npos)
                {
                    wchar_t b[16];
                    std::swprintf(b, 16, L"%d", static_cast<int>(std::lround(in.progress * 100.0f)));
                    s.replace(p, 9, b);
                }
                Text(s, std::max(8.0f, eh), true, e.colorRgb, al, cx - ew * 0.5f, cy - eh * 0.5f, std::max(ew, 40.0f * ui), DWRITE_TEXT_ALIGNMENT_CENTER);
                break;
            }
            case CustomElement::Kind::Gauge:
                FillRect(cx - ew * 0.5f, cy - eh * 0.5f, ew, eh, 0xFFFFFFu, 0.16f * al);
                FillRect(cx - ew * 0.5f, cy - eh * 0.5f, ew * std::clamp(in.progress, 0.0f, 1.0f), eh, e.colorRgb != 0xFFFFFFu ? e.colorRgb : accent, al);
                break;
            }
            dc->SetTransform(D2D1::Matrix3x2F::Identity());
        }
        DrawTipAndCaption(in, accent, a, !m_cfg.caption.empty());
        return SUCCEEDED(dc->EndDraw());
    }

    Gfx* m_g = nullptr;
    ImageLoader m_loader;
    std::function<void(const std::string&)> m_log;
    LoadingConfig m_cfg;
    uint32_t m_seed = 0;
    int m_w = 0, m_h = 0;
    ComPtr<ID2D1Bitmap1> m_scene, m_bg, m_cover;
    ComPtr<ID2D1SolidColorBrush> m_brush;
    std::map<std::string, ComPtr<ID2D1Bitmap1>> m_images;
    std::map<uint32_t, ComPtr<IDWriteTextFormat>> m_formats;
    // ゲージ
    bool m_gaugeReady = false;
    sp::GaugeLayout m_layout;
    int m_gw = 0, m_gh = 0;
    ComPtr<ID2D1Bitmap1> m_gaugeBmp;
    std::unique_ptr<sp::GaugeRenderer> m_gauge;
    std::unique_ptr<sp::GaugeSlowDriver> m_drv;
    sp::SplashInfo m_info;
    double m_drvStartMs = 0.0;
};

// ---------------------------------------------------------------- 表示先

// DirectComposition の合成スワップチェーン（窓は WS_EX_NOREDIRECTIONBITMAP）
class DCompTarget
{
public:
    ~DCompTarget() { Release(); }

    bool Init(Gfx& g, HWND hwnd, int w, int h, std::string& err)
    {
        m_g = &g;
        m_mod = LoadLibraryW(L"dcomp.dll");
        if (!m_mod) { err = "dcomp.dll"; return false; }
        using PFN = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);
        auto create3 = reinterpret_cast<PFN>(GetProcAddress(m_mod, "DCompositionCreateDevice3"));
        if (!create3) { err = "DCompositionCreateDevice3"; return false; }
        if (FAILED(create3(g.dxgi.Get(), IID_PPV_ARGS(&m_dev)))) { err = "DCompositionCreateDevice3 failed"; return false; }
        if (FAILED(m_dev->CreateTargetForHwnd(hwnd, TRUE, &m_target))) { err = "CreateTargetForHwnd"; return false; }
        if (FAILED(m_dev->CreateVisual(&m_visual))) { err = "CreateVisual"; return false; }
        if (!CreateSwapChain(w, h, err)) return false;
        if (FAILED(m_visual->SetContent(m_sc.Get()))) { err = "SetContent"; return false; }
        if (FAILED(m_target->SetRoot(m_visual.Get()))) { err = "SetRoot"; return false; }
        if (FAILED(m_dev->Commit())) { err = "Commit"; return false; }
        return true;
    }

    bool Resize(int w, int h, std::string& err)
    {
        if (w == m_w && h == m_h) return true;
        m_g->dc->SetTarget(nullptr);
        m_bmp.Reset();
        if (FAILED(m_sc->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))) { err = "ResizeBuffers"; return false; }
        m_w = w; m_h = h;
        return BindBuffer(err);
    }

    ID2D1Bitmap1* Bitmap() const { return m_bmp.Get(); }
    HANDLE Waitable() const { return m_waitable; }
    bool Present() { return SUCCEEDED(m_sc->Present(1, 0)); }
    int Width() const { return m_w; }
    int Height() const { return m_h; }

    void Release()
    {
        if (m_g && m_g->dc) m_g->dc->SetTarget(nullptr);
        m_bmp.Reset();
        m_visual.Reset();
        m_target.Reset();
        m_dev.Reset();
        m_sc.Reset();
        m_waitable = nullptr;
        if (m_mod) { FreeLibrary(m_mod); m_mod = nullptr; }
    }

private:
    bool CreateSwapChain(int w, int h, std::string& err)
    {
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
        d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        ComPtr<IDXGISwapChain1> sc1;
        if (FAILED(m_g->factory->CreateSwapChainForComposition(m_g->d3d.Get(), &d, nullptr, &sc1))) { err = "CreateSwapChainForComposition"; return false; }
        if (FAILED(sc1.As(&m_sc))) { err = "IDXGISwapChain2"; return false; }
        m_sc->SetMaximumFrameLatency(1);
        m_waitable = m_sc->GetFrameLatencyWaitableObject();
        m_w = w; m_h = h;
        return BindBuffer(err);
    }

    bool BindBuffer(std::string& err)
    {
        ComPtr<IDXGISurface> surf;
        if (FAILED(m_sc->GetBuffer(0, IID_PPV_ARGS(&surf)))) { err = "GetBuffer"; return false; }
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(m_g->dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &m_bmp))) { err = "CreateBitmapFromDxgiSurface"; return false; }
        return true;
    }

    Gfx* m_g = nullptr;
    HMODULE m_mod = nullptr;
    ComPtr<IDCompositionDevice> m_dev;
    ComPtr<IDCompositionTarget> m_target;
    ComPtr<IDCompositionVisual> m_visual;
    ComPtr<IDXGISwapChain2> m_sc;
    ComPtr<ID2D1Bitmap1> m_bmp;
    HANDLE m_waitable = nullptr;
    int m_w = 0, m_h = 0;
};

// 窓なし: D3D11 のテクスチャへ描いて読み戻す（OffscreenPresenter 相当）
class OffscreenTarget
{
public:
    bool Init(Gfx& g, int w, int h, std::string& err)
    {
        m_g = &g;
        m_w = w; m_h = h;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = static_cast<UINT>(w);
        d.Height = static_cast<UINT>(h);
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(g.d3d->CreateTexture2D(&d, nullptr, &m_tex))) { err = "CreateTexture2D"; return false; }
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(g.d3d->CreateTexture2D(&d, nullptr, &m_stage))) { err = "CreateTexture2D(staging)"; return false; }
        ComPtr<IDXGISurface> surf;
        if (FAILED(m_tex.As(&surf))) { err = "IDXGISurface"; return false; }
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(g.dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &m_bmp))) { err = "CreateBitmapFromDxgiSurface"; return false; }
        return true;
    }
    ID2D1Bitmap1* Bitmap() const { return m_bmp.Get(); }
    bool Read(std::vector<uint8_t>& out)
    {
        m_g->ctx->CopyResource(m_stage.Get(), m_tex.Get());
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (FAILED(m_g->ctx->Map(m_stage.Get(), 0, D3D11_MAP_READ, 0, &ms))) return false;
        out.resize(static_cast<size_t>(m_w) * static_cast<size_t>(m_h) * 4);
        for (int y = 0; y < m_h; ++y)
            std::memcpy(out.data() + static_cast<size_t>(y) * static_cast<size_t>(m_w) * 4, static_cast<const uint8_t*>(ms.pData) + static_cast<size_t>(y) * ms.RowPitch, static_cast<size_t>(m_w) * 4);
        m_g->ctx->Unmap(m_stage.Get(), 0);
        return true;
    }
    void Release() { if (m_g && m_g->dc) m_g->dc->SetTarget(nullptr); m_bmp.Reset(); m_tex.Reset(); m_stage.Reset(); }
    ~OffscreenTarget() { Release(); }

private:
    Gfx* m_g = nullptr;
    ComPtr<ID3D11Texture2D> m_tex, m_stage;
    ComPtr<ID2D1Bitmap1> m_bmp;
    int m_w = 0, m_h = 0;
};

// scene を out へ濃さ alpha で転送する（premultiplied。クロスフェード）
bool Compose(Gfx& g, ID2D1Bitmap1* scene, ID2D1Bitmap1* out, float alpha)
{
    g.dc->SetTarget(out);
    g.dc->BeginDraw();
    g.dc->SetTransform(D2D1::Matrix3x2F::Identity());
    g.dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    if (alpha > 0.0f) g.dc->DrawBitmap(scene, nullptr, alpha, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    return SUCCEEDED(g.dc->EndDraw());
}

// 高精度の待ち（疑似ロード・窓なしの pacing 用）。高分解能の待ちタイマ（Windows 10 1803 以降。システムのタイマ刻み 15.6ms に縛られない）を使い、
// 無ければ Sleep。残り 1ms 未満は譲りながら回る。
void PreciseWaitUntil(double targetQpcMs)
{
    thread_local HANDLE timer = [] {
        return CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }();
    for (;;)
    {
        const double rem = targetQpcMs - QpcMs();
        if (rem <= 0.0) return;
        if (rem > 1.5)
        {
            if (timer)
            {
                LARGE_INTEGER due;
                due.QuadPart = -static_cast<LONGLONG>((rem - 1.0) * 10000.0);   // 100ns 単位の相対時刻
                if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) { WaitForSingleObject(timer, 100); continue; }
            }
            Sleep(static_cast<DWORD>(rem - 1.5));
        }
        else SwitchToThread();
    }
}

// 描画スレッドは、メインスレッドの CPU 負荷に押されないよう優先度を 1 段上げる（相対）
void RaiseRenderThreadPriority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); }

} // namespace

// ===========================================================================
// LoadingOverlay::Impl（スレッド・窓・状態）
// ===========================================================================
struct LoadingOverlay::Impl
{
    enum class Mode { Idle, Gating, Showing, Revealing };
    enum class CmdKind { Begin, Stage, End, FirstPresent, Cover, Viewport, Quit };
    struct Cmd
    {
        CmdKind kind;
        std::shared_ptr<const LoadingConfig> cfg;   // Begin
        uint32_t seq0 = 0;                          // Begin: Progress().Sequence()
        bool stale = false;
        std::wstring label;                         // Stage
        bool ok = true;                             // End
        std::vector<uint8_t> bgra;                  // Cover
        int w = 0, h = 0;
        OverlayRect rect;
    };

    LoadingOverlay* owner = nullptr;
    SceneLoadPipeline* pipeline = nullptr;
    HWND gameWnd = nullptr;
    std::mutex m;                                   // cmds / cfg / opts / viewport / ログ / 統計
    std::vector<Cmd> cmds;
    HANDLE evt = nullptr;
    std::thread th;
    std::atomic<bool> running{false};
    LoadingConfig baseCfg;
    LoadOptions nextOpt;
    bool hasNextOpt = false;
    LoadingConfig lastEffective;                    // 直近のロードの実効設定（遷移の問い合わせ用）
    OverlayRect viewport;
    ImageLoader loader;
    std::function<void(const std::string&)> log;
    bool waitFirstPresent = false;
    std::vector<double> intervals;
    uint64_t frames = 0;
    bool shownEver = false;
    std::string lastError, presenterName = "dcomp";
    uint32_t loadCounter = 0;

    void Log(const std::string& s) { std::function<void(const std::string&)> l; { std::lock_guard<std::mutex> lk(m); l = log; } if (l) l(s); }
    void Post(Cmd c) { { std::lock_guard<std::mutex> lk(m); cmds.push_back(std::move(c)); } SetEvent(evt); }

    void StartThread()
    {
        if (running.load()) return;
        running = true;
        th = std::thread([this] { ThreadMain(); });
    }
    void StopThread()
    {
        if (!th.joinable()) return;
        Post(Cmd{CmdKind::Quit});
        th.join();
        running = false;
    }

    // ---- 描画スレッド
    static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        return DefWindowProcW(h, msg, w, l);
    }

    void Fail(const std::string& why)
    {
        {
            std::lock_guard<std::mutex> lk(m);
            lastError = why;
        }
        owner->m_failed = true;
        owner->m_shown = false;
        owner->m_finished = true;
        Log("ロード画面: 描画スレッドで失敗しました。重ね窓を閉じて暗幕のまま続けます: " + why);
    }

    void ThreadMain()
    {
        const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool coInit = SUCCEEDED(coHr);
        RaiseRenderThreadPriority();
        try { Run(); }
        catch (const std::exception& e) { Fail(std::string("例外: ") + e.what()); }
        catch (...) { Fail("不明な例外"); }
        if (coInit) CoUninitialize();
    }

    void Run()
    {
        static const wchar_t* kClass = L"Dx12eLoadingOverlay";
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);

        std::unique_ptr<Gfx> gfx;
        std::unique_ptr<Painter> painter;
        std::unique_ptr<DCompTarget> dcomp;
        std::unique_ptr<OffscreenTarget> off;
        HWND win = nullptr;
        ComPtr<ID2D1Bitmap1> dummy;

        Mode mode = Mode::Idle;
        ShowGate gate;
        ProgressEaser easer;
        CrossfadeState xfade;
        std::shared_ptr<const LoadingConfig> cfg;
        std::wstring label, tip;
        uint32_t seq0 = 0;
        bool stale = false, ended = false, firstPresentSeen = false, loadOk = true;
        double beginMs = 0, shownMs = 0, endMs = 0, lastPresentMs = 0;
        // 1 回のロードの計測（ログの要約用。段 1 の受け入れ確認: 進捗が単調・描画スレッドが動き続けた）
        uint64_t loadFrames = 0;
        double loadMaxIntervalMs = 0.0;
        float loadPrevShown = 0.0f, loadFirstShown = -1.0f;
        int loadProgressRegress = 0;
        uint32_t seed = 0;
        bool needResize = false;
        OverlayRect rect;
        bool headless = false;

        auto positionWindow = [&](bool show) {
            if (!win) return;
            OverlayRect r;
            { std::lock_guard<std::mutex> lk(m); r = viewport; }
            if (gameWnd && (IsIconic(gameWnd) || !IsWindowVisible(gameWnd) || r.w <= 0 || r.h <= 0))
            {
                // 最小化・非表示のゲーム窓（--background の確認用）: 人の画面の外に置く（見えない）
                r = OverlayRect{-20000, -20000, r.w > 0 ? r.w : 1280, r.h > 0 ? r.h : 720};
            }
            rect = r;
            SetWindowPos(win, nullptr, r.x, r.y, r.w, r.h, SWP_NOACTIVATE | SWP_NOZORDER | (show ? SWP_SHOWWINDOW : 0));
        };

        auto teardownGfx = [&]() {
            painter.reset();
            dcomp.reset();
            off.reset();
            if (win) { DestroyWindow(win); win = nullptr; }
            gfx.reset();
        };

        auto ensureGfx = [&]() -> bool {
            if (gfx) return true;
            std::string err;
            gfx = std::make_unique<Gfx>();
            headless = (gameWnd == nullptr);   // 窓なし（テスト / MCP のヘッドレス）は WARP（GPU を借りない）
            if (!gfx->Init(headless, err)) { gfx.reset(); Fail(err); return false; }
            OverlayRect r;
            { std::lock_guard<std::mutex> lk(m); r = viewport; }
            const int w = std::max(64, r.w > 0 ? r.w : 1280), h = std::max(64, r.h > 0 ? r.h : 720);
            if (!headless)
            {
                win = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT, kClass, L"", WS_POPUP,
                                      -20000, -20000, w, h, gameWnd, nullptr, inst, nullptr);
                if (!win) { Fail("窓を作れません"); teardownGfx(); return false; }
                dcomp = std::make_unique<DCompTarget>();
                if (!dcomp->Init(*gfx, win, w, h, err)) { Fail("DirectComposition: " + err); teardownGfx(); return false; }
                presenterName = "dcomp";
            }
            else
            {
                off = std::make_unique<OffscreenTarget>();
                if (!off->Init(*gfx, w, h, err)) { Fail(err); teardownGfx(); return false; }
                presenterName = "offscreen";
            }
            painter = std::make_unique<Painter>();
            ImageLoader ld; { std::lock_guard<std::mutex> lk(m); ld = loader; }
            if (!painter->Init(*gfx, w, h, ld, [this](const std::string& s) { Log(s); })) { Fail("描画の初期化"); teardownGfx(); return false; }
            return true;
        };

        auto drain = [&]() -> bool {   // false = 終了
            std::vector<Cmd> local;
            { std::lock_guard<std::mutex> lk(m); local.swap(cmds); }
            for (Cmd& c : local)
            {
                switch (c.kind)
                {
                case CmdKind::Quit: return false;
                case CmdKind::Begin:
                {
                    cfg = c.cfg;
                    seq0 = c.seq0; stale = c.stale;
                    ended = false; firstPresentSeen = false; loadOk = true;
                    beginMs = QpcMs();
                    seed = static_cast<uint32_t>(beginMs) ^ (++loadCounter * 2654435761u);
                    gate.Begin(beginMs, cfg->skipBelowMs, cfg->minShowMs);
                    easer.Reset();
                    xfade.Reset();
                    label.clear();
                    mode = Mode::Gating;
                    loadFrames = 0; loadMaxIntervalMs = 0.0; loadPrevShown = 0.0f; loadFirstShown = -1.0f; loadProgressRegress = 0;
                    if (!owner->m_failed.load() && ensureGfx())
                    {
                        // 検証用の故障注入（DX12E_LOADING_FAULT=throw）: 描画スレッドで例外を起こし、重ね窓だけが閉じて読み込みは続くことを確かめる
                        static const bool kFaultThrow = [] { char b[16] = {}; return GetEnvironmentVariableA("DX12E_LOADING_FAULT", b, sizeof(b)) > 0 && std::string(b) == "throw"; }();
                        if (kFaultThrow) throw std::runtime_error("DX12E_LOADING_FAULT=throw（検証用の故障注入）");
                        painter->SetConfig(*cfg, seed);
                        painter->Warm();
                    }
                    break;
                }
                case CmdKind::Stage: label = c.label; break;
                case CmdKind::End:
                    ended = true; loadOk = c.ok; endMs = QpcMs();
                    gate.End(endMs);
                    easer.Finish();
                    break;
                case CmdKind::FirstPresent: firstPresentSeen = true; break;
                case CmdKind::Cover:
                    if (gfx && painter) painter->SetCover(c.bgra.data(), c.w, c.h);
                    break;
                case CmdKind::Viewport: needResize = true; break;
                }
            }
            return true;
        };

        for (;;)
        {
            if (owner->m_failed.load()) { mode = Mode::Idle; }
            // 待ち方: Idle は無期限、Gating は 3ms、描画中は swapchain の待ち（無ければ 16ms タイマ）
            DWORD waitMs = INFINITE;
            if (mode == Mode::Gating) waitMs = 3;
            if (mode == Mode::Showing || mode == Mode::Revealing)
            {
                waitMs = 0;
            }
            if (waitMs != 0) WaitForSingleObject(evt, waitMs);
            else if (dcomp && dcomp->Waitable()) { HANDLE hs[2] = {evt, dcomp->Waitable()}; WaitForMultipleObjects(2, hs, FALSE, 100); }
            else PreciseWaitUntil(lastPresentMs + 16.6);

            if (win)
            {
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            }
            if (!drain()) break;
            if (mode == Mode::Idle) continue;

            const double now = QpcMs();
            // 進捗（パイプラインから）
            float target = 0.0f;
            if (pipeline)
            {
                const auto& pr = pipeline->Progress();
                if (stale && pr.Sequence() != seq0) stale = false;
                else if (stale && pr.Overall() < 0.5f) stale = false;
                target = stale ? 0.0f : pr.Overall();
            }
            if (!ended) easer.SetTarget(target);
            const float shown = easer.Update(now);

            if (mode == Mode::Gating)
            {
                const ShowGate::Action a = gate.Poll(now);
                if (a == ShowGate::Action::None)   // 出す前に終わった（skipBelowMs 未満）
                {
                    mode = Mode::Idle; owner->m_finished = true;
                    Log("ロード画面: 出さずに終了（" + std::to_string(static_cast<int>(now - beginMs)) + "ms < " + std::to_string(cfg ? cfg->skipBelowMs : 0) + "ms）");
                    continue;
                }
                if (a == ShowGate::Action::Show)
                {
                    if (!gfx || !painter) { mode = Mode::Idle; owner->m_finished = true; continue; }
                    if (win) positionWindow(true);
                    needResize = true;
                    mode = Mode::Showing;
                    shownMs = now;
                    lastPresentMs = now;
                    owner->m_shown = true;
                    owner->m_finished = false;
                    {
                        std::lock_guard<std::mutex> lk(m);
                        shownEver = true;
                    }
                    Log("ロード画面: 表示（開始から " + std::to_string(static_cast<int>(now - beginMs)) + "ms、窓 "
                        + std::to_string(rect.x) + "," + std::to_string(rect.y) + " " + std::to_string(rect.w) + "x" + std::to_string(rect.h) + "）");
                }
                else continue;
            }

            // 窓の大きさの追従
            if (needResize && gfx && painter)
            {
                needResize = false;
                OverlayRect r;
                { std::lock_guard<std::mutex> lk(m); r = viewport; }
                if (win) positionWindow(false);
                const int w = std::max(64, r.w > 0 ? r.w : painter->Width()), h = std::max(64, r.h > 0 ? r.h : painter->Height());
                if (w != painter->Width() || h != painter->Height())
                {
                    std::string err;
                    if (dcomp) { if (!dcomp->Resize(w, h, err)) { Fail(err); mode = Mode::Idle; continue; } }
                    if (!painter->Resize(w, h)) { Fail("リサイズ"); mode = Mode::Idle; continue; }
                    painter->SetConfig(*cfg, seed);
                }
            }

            // Showing → Revealing（最小表示時間と最初の Present を待ったあと）
            if (mode == Mode::Showing && ended)
            {
                const bool minOk = gate.MinShowRemaining(now) <= 0.0;
                const bool progressOk = easer.Shown() >= 0.995f;
                const bool presentOk = !waitFirstPresent || firstPresentSeen || (now - endMs) >= kFirstPresentTimeoutMs;
                if (minOk && progressOk && presentOk)
                {
                    mode = Mode::Revealing;
                    xfade.MarkFirstFramePresented(now);
                }
            }

            // 1 枚描く
            PaintInput in;
            in.tMs = now - shownMs;
            in.progress = shown;
            in.finishing = ended;
            in.label = label;
            in.stage = pipeline ? static_cast<int>(pipeline->Progress().CurrentStage()) : 0;
            in.styleAlpha = std::min(1.0f, static_cast<float>(in.tMs) / kStyleFadeInMs);
            if (cfg && !cfg->tips.empty())
            {
                const int ti = TipIndexAt(cfg->tips.size(), cfg->tipIntervalSec, in.tMs, seed);
                if (ti >= 0) in.tip = Widen(cfg->tips[static_cast<size_t>(ti)]);
            }
            const float outAlpha = xfade.Alpha(now, kRevealFadeMs);
            in.outAlpha = outAlpha;
            if (!painter->Paint(in)) { Fail("描画に失敗（デバイス消失の可能性）"); if (win) ShowWindow(win, SW_HIDE); mode = Mode::Idle; continue; }
            ID2D1Bitmap1* outBmp = dcomp ? dcomp->Bitmap() : (off ? off->Bitmap() : nullptr);
            if (!outBmp || !Compose(*gfx, painter->Scene(), outBmp, outAlpha)) { Fail("合成に失敗"); if (win) ShowWindow(win, SW_HIDE); mode = Mode::Idle; continue; }
            if (dcomp)
            {
                if (!dcomp->Present()) { Fail("Present に失敗（デバイス消失の可能性）"); ShowWindow(win, SW_HIDE); mode = Mode::Idle; continue; }
            }
            const double after = QpcMs();
            {
                std::lock_guard<std::mutex> lk(m);
                if (frames > 0 && intervals.size() < 100000) intervals.push_back(after - lastPresentMs);
                ++frames;
            }
            if (loadFrames > 0) loadMaxIntervalMs = std::max(loadMaxIntervalMs, after - lastPresentMs);
            ++loadFrames;
            if (loadFirstShown < 0.0f) loadFirstShown = shown;
            if (shown + 1e-6f < loadPrevShown) ++loadProgressRegress;
            loadPrevShown = shown;
            lastPresentMs = after;

            if (mode == Mode::Revealing && xfade.Done(now, kRevealFadeMs))
            {
                if (win) ShowWindow(win, SW_HIDE);
                if (painter) painter->ClearCover();
                mode = Mode::Idle;
                owner->m_shown = false;
                owner->m_finished = true;
                char sum[256];
                snprintf(sum, sizeof(sum), "ロード画面: 終了（表示 %dms、%llu 枚、Present 間隔の最大 %.1fms、進捗 %.2f→%.2f、後戻り %d 回）",
                         static_cast<int>(now - shownMs), static_cast<unsigned long long>(loadFrames), loadMaxIntervalMs,
                         loadFirstShown < 0.0f ? 0.0f : loadFirstShown, loadPrevShown, loadProgressRegress);
                Log(sum);
            }
        }
        if (win) ShowWindow(win, SW_HIDE);
        teardownGfx();
        UnregisterClassW(kClass, inst);
        owner->m_shown = false;
    }
};

// ===========================================================================
// LoadingOverlay
// ===========================================================================
LoadingOverlay::LoadingOverlay() : p_(std::make_unique<Impl>())
{
    p_->owner = this;
    p_->evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    p_->loader = DefaultLoader;
}

LoadingOverlay::~LoadingOverlay()
{
    Detach();
    if (p_->evt) CloseHandle(p_->evt);
}

void LoadingOverlay::Attach(SceneLoadPipeline& pipeline, HWND gameWnd, OverlayRect viewport, const LoadingConfig& config)
{
    Detach();
    p_->pipeline = &pipeline;
    p_->gameWnd = gameWnd;
    {
        std::lock_guard<std::mutex> lk(p_->m);
        p_->viewport = viewport;
        p_->baseCfg = config;
    }
    m_failed = false;
    pipeline.AddListener(this);
}

void LoadingOverlay::Detach()
{
    if (p_->pipeline) { p_->pipeline->RemoveListener(this); p_->pipeline = nullptr; }
    p_->StopThread();
    m_shown = false;
    m_finished = true;
}

void LoadingOverlay::SetConfig(const LoadingConfig& config) { std::lock_guard<std::mutex> lk(p_->m); p_->baseCfg = config; }
void LoadingOverlay::SetViewport(OverlayRect viewport)
{
    { std::lock_guard<std::mutex> lk(p_->m); p_->viewport = viewport; }
    if (p_->running.load()) { Impl::Cmd c{Impl::CmdKind::Viewport}; c.rect = viewport; p_->Post(std::move(c)); }
}
void LoadingOverlay::SetNextLoadOptions(const LoadOptions& opt) { std::lock_guard<std::mutex> lk(p_->m); p_->nextOpt = opt; p_->hasNextOpt = !opt.empty(); }
void LoadingOverlay::SetCoverImage(const uint8_t* bgra, int w, int h)
{
    if (!bgra || w <= 0 || h <= 0 || !p_->running.load()) return;
    Impl::Cmd c{Impl::CmdKind::Cover};
    c.w = w; c.h = h;
    c.bgra.assign(bgra, bgra + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    p_->Post(std::move(c));
}
void LoadingOverlay::SetImageLoader(ImageLoader loader) { std::lock_guard<std::mutex> lk(p_->m); p_->loader = loader ? std::move(loader) : ImageLoader(DefaultLoader); }
void LoadingOverlay::SetLog(std::function<void(const std::string&)> log) { std::lock_guard<std::mutex> lk(p_->m); p_->log = std::move(log); }
void LoadingOverlay::SetWaitForFirstPresent(bool on) { std::lock_guard<std::mutex> lk(p_->m); p_->waitFirstPresent = on; }
void LoadingOverlay::NotifyFirstFramePresented() { if (p_->running.load()) p_->Post(Impl::Cmd{Impl::CmdKind::FirstPresent}); }

int LoadingOverlay::CloseTransition(int d) const { std::lock_guard<std::mutex> lk(p_->m); return p_->lastEffective.closeTransition >= 0 ? p_->lastEffective.closeTransition : (p_->baseCfg.closeTransition >= 0 ? p_->baseCfg.closeTransition : d); }
int LoadingOverlay::OpenTransition(int d) const { std::lock_guard<std::mutex> lk(p_->m); return p_->lastEffective.openTransition >= 0 ? p_->lastEffective.openTransition : (p_->baseCfg.openTransition >= 0 ? p_->baseCfg.openTransition : d); }
int LoadingOverlay::CloseMs(int d) const { std::lock_guard<std::mutex> lk(p_->m); const int v = p_->lastEffective.closeMs > 0 ? p_->lastEffective.closeMs : p_->baseCfg.closeMs; return v > 0 ? v : d; }
int LoadingOverlay::OpenMs(int d) const { std::lock_guard<std::mutex> lk(p_->m); const int v = p_->lastEffective.openMs > 0 ? p_->lastEffective.openMs : p_->baseCfg.openMs; return v > 0 ? v : d; }

OverlayStats LoadingOverlay::Stats() const
{
    OverlayStats s;
    std::lock_guard<std::mutex> lk(p_->m);
    s.presentIntervals = SummarizeFrameIntervals(p_->intervals);
    s.framesPresented = p_->frames;
    s.shownEver = p_->shownEver;
    s.deviceLost = m_failed.load();
    s.lastError = p_->lastError;
    s.presenterName = p_->presenterName;
    return s;
}
void LoadingOverlay::ResetStats() { std::lock_guard<std::mutex> lk(p_->m); p_->intervals.clear(); p_->frames = 0; }

void LoadingOverlay::OnBeginLoading(const LoadRequest& req)
{
    // エディタで「シーンを開く」（runtime == false）は出さない（エディタ自身の進捗 UI がある）。以後の通知も無視する。
    m_skipThisLoad = !req.runtime && !m_showForEditorOpen.load();
    if (m_skipThisLoad.load()) return;
    if (m_failed.load() || !p_->pipeline) return;
    LoadingConfig eff;
    {
        std::lock_guard<std::mutex> lk(p_->m);
        eff = p_->hasNextOpt ? ApplyLoadOptions(p_->baseCfg, p_->nextOpt) : p_->baseCfg;
        p_->hasNextOpt = false;
        p_->nextOpt = LoadOptions{};
        std::vector<std::string> w, e;
        ClampAndValidate(eff, w, e);
        FillDefaultKeyArtImage(eff);   // keyart で絵の指定が無ければ splash.json の image
        p_->lastEffective = eff;
    }
    m_finished = false;
    p_->StartThread();
    Impl::Cmd c{Impl::CmdKind::Begin};
    c.cfg = std::make_shared<const LoadingConfig>(std::move(eff));
    c.seq0 = p_->pipeline->Progress().Sequence();
    c.stale = p_->pipeline->Progress().Overall() >= 0.99f;
    p_->Post(std::move(c));
}

void LoadingOverlay::OnStageChanged(LoadState /*from*/, LoadState to)
{
    if (m_skipThisLoad.load() || !p_->running.load() || to == LoadState::Idle) return;
    Impl::Cmd c{Impl::CmdKind::Stage};
    if (p_->pipeline)
    {
        c.label = Widen(p_->pipeline->Progress().Label());   // 空ならゲージ側が工程名から作る（英語の段の名前は出さない）
    }
    p_->Post(std::move(c));
}

void LoadingOverlay::OnFirstFramePresented(const LoadRequest& /*req*/)
{
    if (!m_skipThisLoad.load()) NotifyFirstFramePresented();
}

void LoadingOverlay::OnEndLoading(const LoadRequest& /*req*/, bool ok)
{
    if (m_skipThisLoad.load() || !p_->running.load()) return;
    Impl::Cmd c{Impl::CmdKind::End};
    c.ok = ok;
    p_->Post(std::move(c));
}

// ===========================================================================
// ヘッドレスのプレビュー
// ===========================================================================
bool WritePng(const std::wstring& path, const PreviewImage& img)
{
    if (img.width <= 0 || img.height <= 0 || img.bgra.size() < static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * 4) return false;
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    {
        ComPtr<IWICImagingFactory> wic;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        {
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapEncoder> enc;
            ComPtr<IWICBitmapFrameEncode> frame;
            ComPtr<IPropertyBag2> props;
            if (SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
                SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&frame, &props)) && SUCCEEDED(frame->Initialize(props.Get())) &&
                SUCCEEDED(frame->SetSize(static_cast<UINT>(img.width), static_cast<UINT>(img.height))))
            {
                WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
                frame->SetPixelFormat(&fmt);
                if (SUCCEEDED(frame->WritePixels(static_cast<UINT>(img.height), static_cast<UINT>(img.width) * 4, static_cast<UINT>(img.bgra.size()), const_cast<BYTE*>(img.bgra.data()))) &&
                    SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit()))
                    ok = true;
            }
        }
    }
    if (SUCCEEDED(coHr)) CoUninitialize();
    return ok;
}

PreviewResult RenderPreviewFrames(const LoadingConfig& configIn, const PreviewOptions& opt, const ImageLoader& loader)
{
    PreviewResult res;
    LoadingConfig cfg = configIn;
    {
        std::vector<std::string> w, e;
        ClampAndValidate(cfg, w, e);
        if (!e.empty()) { res.error = e.front(); return res; }
    }
    std::atomic<bool> done{false};
    std::thread th([&] {
        const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        RaiseRenderThreadPriority();
        try
        {
            Gfx gfx;
            std::string err;
            if (!gfx.Init(opt.useWarp, err)) { res.error = err; done = true; return; }
            res.adapter = gfx.adapterName;
            const int w = std::max(64, opt.width), h = std::max(64, opt.height);
            OffscreenTarget off;
            if (!off.Init(gfx, w, h, err)) { res.error = err; done = true; return; }
            Painter painter;
            if (!painter.Init(gfx, w, h, loader, nullptr)) { res.error = "描画の初期化に失敗"; done = true; return; }
            painter.SetConfig(cfg, 0);
            painter.Warm();
            ProgressEaser easer;
            std::vector<double> frameMs;
            const double t0 = QpcMs();
            double next = t0;
            const double durMs = std::max(100, opt.durationMs);
            const int keepEvery = std::max(1, opt.keepEvery);
            int idx = 0;
            for (;;)
            {
                const double now = QpcMs();
                const double t = now - t0;
                const bool last = t >= durMs;
                const float raw = static_cast<float>(std::clamp(t / durMs, 0.0, 1.0));
                easer.SetTarget(raw);
                if (last) easer.Finish();
                const float shown = easer.Update(now);
                PaintInput in;
                in.tMs = t;
                in.progress = last ? 1.0f : shown;
                in.finishing = last;
                // 段の名前を重みどおりに切り替える
                {
                    float acc = 0.0f;
                    LoadStage st = LoadStage::S6_Reveal;
                    for (size_t i = 0; i < kLoadStageCount; ++i)
                    {
                        acc += kDefaultStageWeights[i];
                        if (raw < acc) { st = static_cast<LoadStage>(i); break; }
                    }
                    in.stage = static_cast<int>(st);
                }
                in.styleAlpha = std::min(1.0f, static_cast<float>(t) / kStyleFadeInMs);
                if (!cfg.tips.empty())
                {
                    const int ti = TipIndexAt(cfg.tips.size(), cfg.tipIntervalSec, t, 0);
                    if (ti >= 0) in.tip = Widen(cfg.tips[static_cast<size_t>(ti)]);
                }
                if (!painter.Paint(in) || !Compose(gfx, painter.Scene(), off.Bitmap(), 1.0f)) { res.error = "描画に失敗しました"; break; }
                const double after = QpcMs();
                frameMs.push_back(after);
                if (idx % keepEvery == 0 || last)
                {
                    if (static_cast<int>(res.images.size()) < opt.maxImages || last)
                    {
                        PreviewImage im;
                        im.tMs = t; im.progress = in.progress; im.width = w; im.height = h;
                        if (off.Read(im.bgra))
                        {
                            if (static_cast<int>(res.images.size()) >= opt.maxImages) res.images.pop_back();
                            res.images.push_back(std::move(im));
                        }
                    }
                }
                ++idx;
                if (last) break;
                if (opt.intervalMs > 0)
                {
                    next += opt.intervalMs;
                    if (next < after - 4.0 * opt.intervalMs) next = after;   // 大きく遅れたら取り戻さない（バースト描画しない）
                    PreciseWaitUntil(next);
                }
            }
            std::vector<double> d;
            for (size_t i = 1; i < frameMs.size(); ++i) d.push_back(frameMs[i] - frameMs[i - 1]);
            res.renderIntervals = SummarizeFrameIntervals(d);
            res.ok = res.error.empty();
            res.compositionNote = "no-window: 合成クロックは取れません（窓なし）。描画 1 枚ごとの完了時刻の間隔で代用";
        }
        catch (const std::exception& e) { res.error = std::string("例外: ") + e.what(); }
        catch (...) { res.error = "不明な例外"; }
        if (SUCCEEDED(coHr)) CoUninitialize();
        done = true;
    });
    if (opt.cpuHeavyMainThread)
    {
        // 呼び出しスレッドを CPU で塞ぐ（描画スレッドが影響されないことの検査）
        volatile uint64_t sink = 0;
        while (!done.load()) { for (int i = 0; i < 200000; ++i) sink += static_cast<uint64_t>(i) * 2654435761u; }
    }
    th.join();
    return res;
}

} // namespace dx12e::loading
