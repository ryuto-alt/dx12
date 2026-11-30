#pragma once

// ===========================================================================
// 起動画面 Graphite Gauge の描画器（W1-BD3。Direct2D + DirectWrite。D3D11 デバイス上のデバイスコンテキストで描く）
// ---------------------------------------------------------------------------
// ・入力は GaugeFrame（SplashGaugeMotion.h の純ロジックが出す 1 フレームぶんの値）と SplashInfo（文言・実進捗）だけ。
//   窓も時計も持たない。実窓（SplashScreen.cpp の UpdateLayeredWindow）・プレビュー（SplashPreview.cpp）・単体テストが同じコードを通る。
// ・描画は 2 つに分かれる:
//     GaugeRenderer … ISplashRenderer。渡されたデバイスコンテキストの現在のターゲット（窓全体）へ描く。静的な層（背景・方眼と枠・
//                     文字盤・UI の文字）は ID2D1Bitmap1 にキャッシュし、DPI・段階・静的な文言が変わったときだけ作り直す。
//     GaugeSurface  … D3D11（ハードウェア → WARP）+ D2D のデバイスとターゲット・読み戻しを持つ、窓なしの描画面（classic の
//                     SplashRenderer に相当）。実窓とプレビューが使う。
// ・色と寸法は SplashGaugeTokens.h（GG tokens.json の写し）。形は SplashBrandGeometry.h（GG の brand_geometry.h の写し）。
// ・classic（SplashRenderer.cpp）のコードは変えない（--splash-style classic で従来の見た目をビット一致で残す）。
// ===========================================================================

#include <cmath>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>

#include "core/SplashGaugeMotion.h"
#include "core/SplashGaugeTokens.h"
#include "core/SplashProgress.h"
#include "core/SplashRenderer.h"

struct IUnknown;

namespace dx12e::splash
{

// ---------------------------------------------------------------- 純関数（GPU 不要。単体テスト対象）

// 表示する工程（boot_impl_spec §3）。起動は 5 本、プロジェクトを開くは 4〜5 本。
inline int GaugeStepCount(bool projectMode, bool isNew) { return projectMode ? (isNew ? 5 : 4) : 5; }

// splash::Stage → 表示工程の添字（0 始まり）。計画に無い段階は -1。
inline int GaugeDisplayStep(Stage s, bool projectMode, bool isNew)
{
    if (projectMode)
    {
        const int o = isNew ? 1 : 0;
        switch (s)
        {
        case Stage::ProjectCreate: return 0;
        case Stage::ProjectScene: return o;
        case Stage::ProjectAssets: return o + 1;
        case Stage::ProjectMaterials: return o + 2;
        case Stage::ProjectFinalize: return o + 3;
        default: return -1;
        }
    }
    switch (s)
    {
    case Stage::UpdateCheck: case Stage::Window: return 0;
    case Stage::Graphics: case Stage::Audio: case Stage::Physics: return 1;
    case Stage::Shaders: return 2;
    case Stage::Assets: case Stage::Scripts: case Stage::ShadowMap: return 3;
    case Stage::EditorUi: case Stage::Renderer: case Stage::Thumbnails: case Stage::EnvMap: case Stage::Finalize: return 4;
    // --project 直開きでは起動の続きに並ぶ。6 本目の帯は作らず、最後の工程に含める
    case Stage::ProjectCreate: case Stage::ProjectScene: case Stage::ProjectAssets: case Stage::ProjectMaterials: case Stage::ProjectFinalize: return 4;
    default: return -1;
    }
}

// 工程の名前（日本語。charset_splash に収まる字だけ）
inline const wchar_t* GaugeStepName(bool projectMode, bool isNew, int i)
{
    static const wchar_t* const kStartup[5] = { L"コア", L"デバイス", L"シェーダー", L"アセット", L"エディタ UI" };
    static const wchar_t* const kProject[5] = { L"作成", L"シーン解析", L"アセット", L"マテリアル", L"仕上げ" };
    if (i < 0 || i >= 5) return L"";
    if (!projectMode) return kStartup[i];
    return isNew ? kProject[i] : kProject[i + 1 < 5 ? i + 1 : 4];
}

// 「確認済み 68.4」: 進捗 0..1 → 表示の数字（小数 1 桁）。0 未満と 1 超は丸める
inline std::wstring GaugePercentText(double progress01)
{
    const double v = progress01 < 0.0 ? 0.0 : (progress01 > 1.0 ? 1.0 : progress01);
    wchar_t buf[16];
    swprintf(buf, 16, L"%.1f", v * 100.0);
    return buf;
}

// 段階 L / M / S の窓の大きさ（物理 px）。dpiScale と fit（S の縮小）を掛ける。
inline void GaugeWindowPixels(const GaugeLayout& lay, float dpiScale, int& w, int& h)
{
    w = static_cast<int>(std::lround(lay.WindowW() * dpiScale));
    h = static_cast<int>(std::lround(lay.WindowH() * dpiScale));
}

// 論理 DIP のレイアウトで GaugeFrame が出す「見せる量」（描画器の中の判断を、テストできるように純関数にしたもの）
struct GaugeReveal
{
    float grid = 0.f;       // 方眼の濃さ 0..1（8〜408ms）
    float dial = 0.f;       // 文字盤（ベゼル・U）の濃さ
    float labels = 0.f;     // 目盛りの数字
    float ui = 0.f;         // 文字・表題欄・工程
    std::uint32_t litTicks = 0;   // 点灯している目盛り 0..100
    bool ring = false;      // 進捗の軌跡の円（指針が現れてから）
};
inline GaugeReveal EvaluateReveal(const GaugeFrame& f)
{
    GaugeReveal r;
    const double t = f.timelineMs;
    r.grid = static_cast<float>(Clamp01((t - 8.0) / 400.0));
    const double tickFrac = Clamp01(static_cast<double>(f.tickLit) / static_cast<double>(gauge::kDialTickCount));
    r.dial = static_cast<float>(Clamp01(tickFrac * 2.0));
    r.labels = static_cast<float>(tickFrac * tickFrac);
    r.ui = static_cast<float>(EaseOutCubic((t - 148.0) / 300.0));
    r.litTicks = static_cast<std::uint32_t>(std::lround(tickFrac * 100.0));
    r.ring = f.needleShown;
    return r;
}

// ---------------------------------------------------------------- 描画器

class GaugeRenderer final : public ISplashRenderer
{
public:
    GaugeRenderer();
    ~GaugeRenderer() override;
    GaugeRenderer(const GaugeRenderer&) = delete;
    GaugeRenderer& operator=(const GaugeRenderer&) = delete;

    // Init の前に呼ぶ（段階 L / M / S と fit）。作り直しが要るときは次の Render で静的な層を焼き直す。
    void SetLayout(const GaugeLayout& layout);

    bool Init(ID2D1DeviceContext* dc, IDWriteFactory* dw, float dpi) override;
    bool Render(const GaugeFrame& frame, const SplashInfo& info) override;
    void OnDpiChanged(float dpi) override;

    double FontLoadMs() const;   // 書体をメモリから読むのに掛かった時間（W1-BD10 の計測。--splash-selftest が出す）

    // 飛行窓の絵（W2 BD-B5）: 現在のターゲットへ、透明な地にロゴの U だけを描く。frame.logoRectPx（スプラッシュの窓の左上が原点）を (offX, offY) ずらす。
    bool RenderFlight(const GaugeFrame& frame, float offX, float offY);

    // 指針の残像の本数の上限（既定 kTrailMaxLines = 12。WARP と RDP では 3。W2 BD-B3）
    void SetTrailLimit(int maxLines);

    const std::string& LastError() const;
    // 直近に静的な層を焼き直した回数（キャッシュが効いているかのテスト用）
    unsigned StaticBakeCount() const;

    // ---- 質感の上乗せ層「リッチ」（W2 BD-B8。SplashMaterialLayer.h）。既定は false（標準）で、true にしない限りこの層は 1 命令も通らない。最初の Render の前に呼ぶ。
    void SetRich(bool rich);
    bool IsRich() const;
    bool MaterialReady() const;                // リッチで、素材と効果のグラフが作れている
    unsigned MaterialGraphBuilds() const;      // 効果のグラフを作った回数（Init と DPI の変更のときだけ増える。毎フレームは増えない）
    // HDR（FP16）: 鏡面は 8bit の絵へは描かず、DrawHdrSpecular が scRGB のターゲットへ SDR の白レベルを超えて足す（上限 peakScRgb）。
    void SetHdrSpecular(bool on, float peakScRgb);
    void DrawHdrSpecular();                    // 現在のターゲット（FP16 のバックバッファ）の BeginDraw ～ EndDraw の中で呼ぶ

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// ---------------------------------------------------------------- 窓なしの描画面（D3D11 + D2D + ターゲット + 読み戻し）

class GaugeSurface
{
public:
    GaugeSurface();
    ~GaugeSurface();
    GaugeSurface(const GaugeSurface&) = delete;
    GaugeSurface& operator=(const GaugeSurface&) = delete;

    // dpiScale: 表示倍率。layout: PickGaugeLayout の結果。forceWarp: 検証用（WARP で測る）。失敗なら false（LastError）。
    bool Init(float dpiScale, const GaugeLayout& layout, bool forceWarp = false);
    int Width() const;     // 物理 px
    int Height() const;
    bool Draw(const GaugeFrame& frame, const SplashInfo& info);
    // 検証用（--splash-dump の csv）: Draw を D3D11 のタイムスタンプ問い合わせで挟む。待ちは入れない
    // （結果は CopyPixels の同期の後で読む。まだ読めなければ負の値）。窓の本番経路では有効にしない。
    bool EnableGpuTiming(bool on);
    double LastGpuMs() const;   // 直近の Draw の GPU 時間（ms）。無効 / 取得不可は -1
    // 直近の Draw の結果を BGRA（premultiplied。アルファは全面 255）で dst へ（行間 dstPitch バイト）
    bool CopyPixels(std::uint8_t* dst, int dstPitch);
    // 別の DPI のモニターへ移ったとき（ターゲットを作り直す。失敗は false）。BD3 の窓側は未配線（起動中に窓を動かさない想定。BA-12 で扱う）
    bool OnDpiChanged(float dpiScale);
    const std::string& LastError() const;
    bool UsedWarp() const;
    std::wstring AdapterName() const;    // 例: L"NVIDIA GeForce RTX 5060"（版情報の 2 行目用）
    // 版情報の GPU 行 "<名前> · <VRAM> GB · Driver <版>"（WARP なら "WARP · Driver —"）。ドライバ版はアダプタの UMD バージョンから（取れなければ unknown）
    std::wstring GpuInfoLine() const;
    double DriverQueryMs() const;        // ドライバ版の取得にかかった時間（ms。selftest の計測用）
    unsigned StaticBakeCount() const;
    void SetTrailLimit(int maxLines);   // GaugeRenderer::SetTrailLimit へ
    double FontLoadMs() const;

    // ---- DirectComposition 用（W2 BD-B3）: 合成スワップチェーンのバックバッファへ直接描くモード。
    // 読み戻し（CopyPixels）と DIB は使わない。D2D のターゲットはバックバッファ（GetBuffer(0)）から 1 回だけ作り、毎フレーム作り直さない
    // （D3D11 のフリップモデルはランタイムがバッファ 0 を回す）。ResizeBuffers の前に必ず解放する。
    // hdr: R16G16B16A16_FLOAT + scRGB（G10_NONE_P709）。SDR の絵は sdrWhiteScale（= SDR の白レベル nit / 80）を掛けて載せる。
    // 失敗は false（LastError）。成功後の CopyPixels は使えない。
    // specularPeakScRgb: 「リッチ」の鏡面の上限（scRGB。HdrSpecularPeakScRgb = min(MaxLuminance, 300nit)/80）。0 なら 300nit。
    bool BindSwapChain(bool hdr, float sdrWhiteScale, float specularPeakScRgb = 0.f);
    // 「リッチ」（W2 BD-B8）。既定は標準（質感の層を通らない）。Init の後、最初の Draw の前に呼ぶ。
    void SetRich(bool rich);
    bool IsRich() const;
    bool MaterialReady() const;
    unsigned MaterialGraphBuilds() const;
    bool HasSwapChain() const;
    bool IsHdr() const;
    IUnknown* SwapChain() const;                // IDCompositionVisual::SetContent へ渡す
    void* FrameLatencyWaitable() const;         // HANDLE（SetMaximumFrameLatency(1)）。無ければ nullptr
    bool PresentSwapChain();                    // Present(1, 0)。デバイス消失は false
    // 検査用: 描き終えたバックバッファを BGRA8（SDR のとき）で読む。FP16 のときは dstPitch = W*8 の half 配列。本番の経路では呼ばない
    bool DebugReadBackbuffer(void* dst, int dstPitch);
    void* DxgiDevice() const;                   // IDXGIDevice*（DComp のデバイス作成用。参照は増やさない）
    void* Adapter() const;                      // IDXGIAdapter*（モニタの情報の問い合わせ用。参照は増やさない）

    // ---- 飛行窓（W2 BD-B5）: 2 枚目の合成スワップチェーン（BGRA8・premultiplied・バッファ 2 枚。2560x1440 で約 30MB）。引き継ぎの間だけ持つ。
    // 描くのは透明な地にロゴの U だけ。DComp の 2 つ目のターゲットへは IPresenter::AttachFlight で付ける。BindSwapChain の後に呼ぶ。
    bool CreateFlight(int w, int h);
    bool HasFlight() const;
    IUnknown* FlightSwapChain() const;
    // frame.logoRectPx はスプラッシュの窓の左上が原点。offX/offY = スプラッシュの窓の左上 - 飛行窓の左上（物理 px）
    bool DrawFlight(const GaugeFrame& frame, float offX, float offY);
    bool PresentFlight();                       // Present(0, 0)（垂直同期を待たない。主のスワップチェーンの Present の前に呼ぶ）
    void ReleaseFlight();                       // D2D のターゲットを解放してから、スワップチェーンを解放する
    // 窓なし（--splash-dump）: 飛行窓の絵を w x h の BGRA8（premultiplied）で読む。スワップチェーンは使わない。
    bool DumpFlight(const GaugeFrame& frame, int w, int h, float offX, float offY, std::vector<std::uint8_t>& bgra);
    double LocalVramMb() const;                 // このデバイスのアダプタのローカル VRAM のプロセス使用量（MB）。取れなければ負（引き継ぎの VRAM の検査）

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace dx12e::splash
