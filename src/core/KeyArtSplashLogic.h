#pragma once

// ===========================================================================
// 配布ゲームのキーアート起動スプラッシュの純ロジック（Win32 に依存しない。ヘッダオンリー）
// ---------------------------------------------------------------------------
//   ・ShowGate        : 「遅いときだけ出す」の状態遷移。時刻（ms）を引数で受けるので、窓なしで決定論的にテストできる。
//   ・ProbeImageSize  : PNG / JPEG のヘッダだけを読んで幅・高さを得る（デコードしない。ビルド時の検査と起動時の採否に使う）。
//   ・ComputeKeyArtSize / CenterOnWorkArea : 窓の大きさと位置（DPI の倍率を掛け、作業領域の 70% に収める）。
// GameKeyArtSplash.{h,cpp} と tests/key_art_splash_test.cpp が使う。他のレーンへ移すときは、このヘッダと GameKeyArtSplash.{h,cpp} を持っていけばよい。
// ===========================================================================

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace dx12e::keyart
{

// ---------------------------------------------------------------- 設定の範囲

inline constexpr int kDefaultShowAfterMs = 500;
inline constexpr int kDefaultMinShowMs = 1000;
inline constexpr int kMaxTimingMs = 5000;
inline constexpr int kFadeInMs = 150;
inline constexpr int kFadeOutMs = 250;

inline int ClampTimingMs(long long v)
{
    return static_cast<int>(std::clamp<long long>(v, 0, kMaxTimingMs));
}

// 画像の上限（ビルド時の警告の基準。起動時の採否にも使う）
inline constexpr int kMaxImageDim = 4096;
inline constexpr std::size_t kMaxImageBytes = 8u * 1024u * 1024u;

// ---------------------------------------------------------------- 表示の判定（遅いときだけ出す）

// 時刻はすべて「プロセスの生成からの ms」。スレッドの安全は呼ぶ側が持つ（ミューテックスの中で呼ぶ）。
class ShowGate
{
public:
    enum class Action { None, Show, FireCallback };

    void Configure(int showAfterMs, int minShowMs)
    {
        showAfterMs_ = ClampTimingMs(showAfterMs);
        minShowMs_ = ClampTimingMs(minShowMs);
    }

    // 完了要求（Finish）。true が返ったら「一度も出さずに」終わった。呼び出し側は callback を今すぐ呼ぶ（Tick は以後 None）。
    // 2 回目以降は無視して false。
    bool OnFinish(double nowMs)
    {
        if (finishRequested_) return false;
        finishRequested_ = true;
        finishMs_ = nowMs;
        if (!shown_ && nowMs < static_cast<double>(showAfterMs_))
        {
            done_ = true;
            fired_ = true;       // 呼び出し側が今すぐ呼ぶので、以後 FireCallback は返さない
            return true;
        }
        return false;
    }

    // 時間が進んだときの判定。Show: 窓を出す（初回だけ）。FireCallback: ゲームの窓を出してよい（1 回だけ）。
    Action Tick(double nowMs)
    {
        if (done_) return Action::None;
        if (!shown_)
        {
            if (nowMs >= static_cast<double>(showAfterMs_))
            {
                shown_ = true;
                shownMs_ = nowMs;
                return Action::Show;
            }
            return Action::None;
        }
        if (finishRequested_ && !fired_ && nowMs >= shownMs_ + static_cast<double>(minShowMs_))
        {
            fired_ = true;
            return Action::FireCallback;
        }
        return Action::None;
    }

    // 次に判定が変わるまでの ms（待てるだけ待ってよい時間）。無限は -1。
    double NextWakeMs(double nowMs) const
    {
        if (done_ || fired_) return -1.0;
        if (!shown_) return std::max(0.0, static_cast<double>(showAfterMs_) - nowMs);
        if (finishRequested_) return std::max(0.0, shownMs_ + static_cast<double>(minShowMs_) - nowMs);
        return -1.0;
    }

    bool Shown() const { return shown_; }
    bool FinishRequested() const { return finishRequested_; }
    bool CallbackFired() const { return fired_; }
    bool NeverShown() const { return done_ && !shown_; }
    double ShownMs() const { return shown_ ? shownMs_ : -1.0; }
    double FinishMs() const { return finishRequested_ ? finishMs_ : -1.0; }
    int ShowAfterMs() const { return showAfterMs_; }
    int MinShowMs() const { return minShowMs_; }

private:
    int showAfterMs_ = kDefaultShowAfterMs;
    int minShowMs_ = kDefaultMinShowMs;
    bool finishRequested_ = false;
    bool shown_ = false;
    bool fired_ = false;
    bool done_ = false;
    double finishMs_ = -1.0;
    double shownMs_ = -1.0;
};

// ---------------------------------------------------------------- フェード

// 0..255。t は「出してからの ms」。
inline int FadeInAlpha(double sinceShownMs)
{
    if (sinceShownMs <= 0.0) return 0;
    if (sinceShownMs >= kFadeInMs) return 255;
    return static_cast<int>(std::lround(255.0 * sinceShownMs / kFadeInMs));
}
// t は「フェードアウトを始めてからの ms」。0 になったら破棄する。
inline int FadeOutAlpha(double sinceFadeStartMs)
{
    if (sinceFadeStartMs <= 0.0) return 255;
    if (sinceFadeStartMs >= kFadeOutMs) return 0;
    return static_cast<int>(std::lround(255.0 * (1.0 - sinceFadeStartMs / kFadeOutMs)));
}

// ---------------------------------------------------------------- 画像のヘッダ

// PNG（IHDR）/ JPEG（SOFn）の幅・高さだけを読む。壊れている・対応外の形式なら false。
inline bool ProbeImageSize(const std::uint8_t* d, std::size_t n, int& w, int& h)
{
    static const std::uint8_t kPng[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (!d) return false;
    if (n >= 24 && std::equal(kPng, kPng + 8, d))
    {
        auto be32 = [&](std::size_t o) {
            return (static_cast<std::uint32_t>(d[o]) << 24) | (static_cast<std::uint32_t>(d[o + 1]) << 16) |
                   (static_cast<std::uint32_t>(d[o + 2]) << 8) | static_cast<std::uint32_t>(d[o + 3]);
        };
        if (!(d[12] == 'I' && d[13] == 'H' && d[14] == 'D' && d[15] == 'R')) return false;
        const std::uint32_t pw = be32(16), ph = be32(20);
        if (pw == 0 || ph == 0 || pw > 65535u || ph > 65535u) return false;
        w = static_cast<int>(pw);
        h = static_cast<int>(ph);
        return true;
    }
    if (n >= 4 && d[0] == 0xFF && d[1] == 0xD8)
    {
        std::size_t p = 2;
        while (p + 4 <= n)
        {
            if (d[p] != 0xFF) { ++p; continue; }
            while (p < n && d[p] == 0xFF) ++p;         // 詰め物の 0xFF
            if (p >= n) return false;
            const std::uint8_t m = d[p++];
            if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;   // 長さを持たないマーカー
            if (m == 0xD9 || m == 0xDA) return false;                            // 画像の終わり / 走査の開始 = SOF が無かった
            if (p + 2 > n) return false;
            const std::size_t len = (static_cast<std::size_t>(d[p]) << 8) | d[p + 1];
            if (len < 2) return false;
            const bool sof = (m >= 0xC0 && m <= 0xCF) && m != 0xC4 && m != 0xC8 && m != 0xCC;
            if (sof)
            {
                if (p + 7 > n) return false;
                const int ph = (d[p + 3] << 8) | d[p + 4];
                const int pw = (d[p + 5] << 8) | d[p + 6];
                if (pw <= 0 || ph <= 0) return false;
                w = pw;
                h = ph;
                return true;
            }
            p += len;
        }
    }
    return false;
}

// ビルド時・起動時に共通の「この画像を使ってよいか」。理由は reason（nullptr 可。固定文字列）
inline bool ImageWithinLimits(const std::uint8_t* d, std::size_t n, int& w, int& h, const char** reason = nullptr)
{
    auto fail = [&](const char* r) { if (reason) *reason = r; return false; };
    if (n == 0) return fail("empty");
    if (!ProbeImageSize(d, n, w, h)) return fail("unsupported-or-corrupt");
    if (n > kMaxImageBytes) return fail("too-large-bytes");
    if (w > kMaxImageDim || h > kMaxImageDim) return fail("too-large-pixels");
    return true;
}

// ---------------------------------------------------------------- 窓の大きさ・位置

// 画像の原寸 × DPI の倍率を、作業領域の maxFrac（既定 0.7）に収まるよう縮める（拡大はしない。縦横比は保つ）。最小 1x1。
inline void ComputeKeyArtSize(int imgW, int imgH, double dpiScale, int workW, int workH, double maxFrac, int& outW, int& outH)
{
    const double sc = dpiScale > 0.0 ? dpiScale : 1.0;
    double tw = imgW * sc, th = imgH * sc;
    const double limW = std::max(1.0, workW * maxFrac), limH = std::max(1.0, workH * maxFrac);
    double k = 1.0;
    if (tw > limW) k = std::min(k, limW / tw);
    if (th > limH) k = std::min(k, limH / th);
    outW = std::max(1, static_cast<int>(std::lround(tw * k)));
    outH = std::max(1, static_cast<int>(std::lround(th * k)));
}

// 作業領域（left, top, right, bottom）の中央に置く左上の座標
inline void CenterOnWorkArea(int workL, int workT, int workR, int workB, int w, int h, int& x, int& y)
{
    x = workL + ((workR - workL) - w) / 2;
    y = workT + ((workB - workT) - h) / 2;
}

// 進み具合のバーの太さ（物理 px）。画像の高さの 0.8%、最小 3px・最大 8px
inline int ProgressBarHeightPx(int winH, double dpiScale)
{
    const int fromImg = static_cast<int>(std::lround(winH * 0.008));
    const int minPx = static_cast<int>(std::lround(3.0 * (dpiScale > 0.0 ? dpiScale : 1.0)));
    return std::clamp(std::max(fromImg, minPx), 3, 8);
}

} // namespace dx12e::keyart
