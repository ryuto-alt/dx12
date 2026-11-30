// W2-A13: 画像の返却の縮小の実装（McpImageEncode.h の説明を参照）。
#include "core/mcp/McpImageEncode.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace dx12e
{
namespace mcpimg
{
using Microsoft::WRL::ComPtr;

// ===========================================================================
// 1) 純ロジック
// ===========================================================================
namespace
{
std::string Lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool AddFormat(const nlohmann::json& v, FormatSel& out, std::string& err)
{
    if (!v.is_string()) { err = "format must be a string (png | jpeg | pfm | exr)"; return false; }
    const std::string s = Lower(v.get<std::string>());
    if (s == "png")                  out.png  = true;
    else if (s == "jpeg" || s == "jpg") out.jpeg = true;
    else if (s == "pfm")             out.pfm  = true;
    else if (s == "exr")             out.exr  = true;
    else { err = "unknown format: " + s + " (png | jpeg | pfm | exr)"; return false; }
    return true;
}
} // namespace

bool ParseFormats(const nlohmann::json& params, FormatSel& out, std::string& err)
{
    out = {};
    if (params.contains("formats"))
    {
        const auto& v = params["formats"];
        if (v.is_array()) { for (const auto& e : v) if (!AddFormat(e, out, err)) return false; }
        else if (!AddFormat(v, out, err)) return false;
    }
    if (params.contains("format") && !AddFormat(params["format"], out, err)) return false;
    if (!out.png && !out.jpeg && !out.pfm && !out.exr) out.png = true;
    return true;
}

bool ParseEncodeParams(const nlohmann::json& params, const FormatSel& fmt, EncodeParams& out, std::string& err)
{
    out = {};
    const bool hasQ = params.contains("quality") && !params["quality"].is_null();
    const bool hasE = params.contains("maxEdge") && !params["maxEdge"].is_null();
    const bool hasC = params.contains("crop")    && !params["crop"].is_null();

    if (hasQ)
    {
        const auto& q = params["quality"];
        if (!q.is_number_integer()) { err = "quality must be an integer 50..95"; return false; }
        const long long v = q.get<long long>();
        if (v < kQualityMin || v > kQualityMax) { err = "quality out of range (50..95): " + std::to_string(v); return false; }
        if (!fmt.jpeg) { err = "quality applies only to format \"jpeg\""; return false; }
        out.quality = static_cast<int>(v);
    }
    if (hasE)
    {
        if (!fmt.Raster()) { err = "maxEdge applies only to png / jpeg (not pfm / exr)"; return false; }
        const auto& e = params["maxEdge"];
        if (e.is_string())
        {
            const std::string s = Lower(e.get<std::string>());
            if (s == "std")      out.maxEdge = kMaxEdgeStd;
            else if (s == "hi")  out.maxEdge = kMaxEdgeHi;
            else { err = "maxEdge must be an integer, \"std\" or \"hi\""; return false; }
        }
        else if (e.is_number_integer())
        {
            const long long v = e.get<long long>();
            if (v < kMinEdge || v > kMaxEdgeCap)
            { err = "maxEdge out of range (16..16384): " + std::to_string(v); return false; }
            out.maxEdge = static_cast<int>(v);
        }
        else { err = "maxEdge must be an integer, \"std\" or \"hi\""; return false; }
    }
    if (hasC)
    {
        if (!fmt.Raster()) { err = "crop applies only to png / jpeg (not pfm / exr)"; return false; }
        const auto& c = params["crop"];
        if (!c.is_object()) { err = "crop must be {x,y,w,h} (0..1 ratios of the viewport)"; return false; }
        double v[4];
        const char* keys[4] = {"x", "y", "w", "h"};
        for (int i = 0; i < 4; ++i)
        {
            if (!c.contains(keys[i]) || !c[keys[i]].is_number()) { err = std::string("crop.") + keys[i] + " must be a number"; return false; }
            v[i] = c[keys[i]].get<double>();
            if (!std::isfinite(v[i])) { err = std::string("crop.") + keys[i] + " must be finite"; return false; }
        }
        constexpr double eps = 1e-9;
        if (v[0] < 0 || v[1] < 0 || v[0] > 1 || v[1] > 1) { err = "crop.x / crop.y must be within 0..1"; return false; }
        if (v[2] <= 0 || v[3] <= 0)                        { err = "crop.w / crop.h must be > 0"; return false; }
        if (v[0] + v[2] > 1.0 + eps || v[1] + v[3] > 1.0 + eps) { err = "crop exceeds the viewport (x+w and y+h must be <= 1)"; return false; }
        out.crop = {true, v[0], v[1], v[2], v[3]};
    }
    return true;
}

bool PlanEncode(uint32_t srcW, uint32_t srcH, const EncodeParams& p, Plan& out, std::string& err)
{
    out = {};
    if (srcW == 0 || srcH == 0) { err = "source image is empty"; return false; }
    if (p.crop.present)
    {
        const double fx0 = p.crop.x * srcW, fy0 = p.crop.y * srcH;
        const double fx1 = (p.crop.x + p.crop.w) * srcW, fy1 = (p.crop.y + p.crop.h) * srcH;
        const uint32_t x0 = (std::min)(static_cast<uint32_t>(std::llround(fx0)), srcW - 1);
        const uint32_t y0 = (std::min)(static_cast<uint32_t>(std::llround(fy0)), srcH - 1);
        const uint32_t x1 = (std::min)(static_cast<uint32_t>(std::llround(fx1)), srcW);
        const uint32_t y1 = (std::min)(static_cast<uint32_t>(std::llround(fy1)), srcH);
        if (x1 <= x0 || y1 <= y0) { err = "crop is empty at this image size"; return false; }
        out.cropX = x0; out.cropY = y0; out.cropW = x1 - x0; out.cropH = y1 - y0;
    }
    else
    {
        out.cropX = 0; out.cropY = 0; out.cropW = srcW; out.cropH = srcH;
    }
    out.outW = out.cropW;
    out.outH = out.cropH;
    out.scale = 1.0;
    const uint32_t longEdge = (std::max)(out.cropW, out.cropH);
    if (p.maxEdge > 0 && longEdge > static_cast<uint32_t>(p.maxEdge))   // 縮小だけ。拡大しない
    {
        const double s = static_cast<double>(p.maxEdge) / static_cast<double>(longEdge);
        out.outW = (std::max)(1u, static_cast<uint32_t>(std::llround(out.cropW * s)));
        out.outH = (std::max)(1u, static_cast<uint32_t>(std::llround(out.cropH * s)));
        out.scale = s;
    }
    return true;
}

std::filesystem::path PathFromUtf8(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return std::filesystem::path(w);
}

std::string PathToUtf8(const std::filesystem::path& p)
{
    const std::wstring w = p.wstring();
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string StripImageExt(const std::string& path)
{
    const std::filesystem::path pp(path);
    const std::string ext = Lower(pp.extension().string());
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".pfm" || ext == ".exr")
        return (pp.parent_path() / pp.stem()).string();
    return path;
}

bool IsInsideRoot(const std::filesystem::path& p, const std::filesystem::path& root)
{
    namespace fs = std::filesystem;
    if (p.empty() || root.empty()) return false;
    for (const auto& part : p) if (part == "..") return false;
    std::error_code ec;
    fs::path a = fs::weakly_canonical(fs::absolute(p), ec);
    if (ec) return false;
    fs::path b = fs::weakly_canonical(fs::absolute(root), ec);
    if (ec) return false;
    auto ia = a.begin(), ib = b.begin();
    for (; ib != b.end(); ++ia, ++ib)
    {
        if (ib->empty()) continue;   // 末尾の区切り
        if (ia == a.end()) return false;
        if (Lower(ia->string()) != Lower(ib->string())) return false;
    }
    return true;
}

bool IsInsideAnyRoot(const std::filesystem::path& p, const std::vector<std::filesystem::path>& roots)
{
    for (const auto& r : roots) if (IsInsideRoot(p, r)) return true;
    return false;
}

void MergeInfo(nlohmann::json& reply, const std::vector<OutputInfo>& outputs)
{
    if (outputs.empty()) return;
    const OutputInfo* primary = &outputs.front();
    for (const auto& o : outputs) if (o.mime == "image/jpeg") { primary = &o; break; }
    reply["encodedW"] = primary->w;
    reply["encodedH"] = primary->h;
    reply["bytes"]    = primary->bytes;
    reply["scale"]    = primary->scale;
    reply["mime"]     = primary->mime;
    if (!reply.contains("files") || !reply["files"].is_object()) reply["files"] = nlohmann::json::object();
    for (const auto& o : outputs) reply["files"][o.mime == "image/jpeg" ? "jpeg" : "png"] = o.path;
}

// ===========================================================================
// 2) WIC
// ===========================================================================
namespace
{
std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool Factory(ComPtr<IWICImagingFactory>& f, std::string& err)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // 既初期化なら S_FALSE。ここでは Uninit しない
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))))
    { err = "WIC factory failed"; return false; }
    return true;
}
} // namespace

bool EncodeBgra(const uint8_t* bgra, uint32_t w, uint32_t h, const EncodeParams& p, const OutputSpec& out,
                OutputInfo& info, std::string& err)
{
    Plan plan;
    if (!PlanEncode(w, h, p, plan, err)) return false;

    ComPtr<IWICImagingFactory> factory;
    if (!Factory(factory, err)) return false;

    ComPtr<IWICBitmap> bmp;
    if (FAILED(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, w * 4,
                                               static_cast<UINT>(static_cast<size_t>(w) * h * 4),
                                               const_cast<BYTE*>(bgra), &bmp)))
    { err = "WIC bitmap failed"; return false; }

    ComPtr<IWICBitmapSource> src = bmp;
    if (plan.cropW != w || plan.cropH != h)
    {
        ComPtr<IWICBitmapClipper> clip;
        const WICRect rc{static_cast<INT>(plan.cropX), static_cast<INT>(plan.cropY),
                         static_cast<INT>(plan.cropW), static_cast<INT>(plan.cropH)};
        if (FAILED(factory->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(src.Get(), &rc)))
        { err = "WIC clipper failed"; return false; }
        src = clip;
    }
    if (plan.outW != plan.cropW || plan.outH != plan.cropH)
    {
        ComPtr<IWICBitmapScaler> sc;
        if (FAILED(factory->CreateBitmapScaler(&sc)) ||
            FAILED(sc->Initialize(src.Get(), plan.outW, plan.outH, WICBitmapInterpolationModeHighQualityCubic)))
        { err = "WIC scaler failed"; return false; }
        src = sc;
    }
    if (out.jpeg)   // JPEG は α が無いので 24bpp へ
    {
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(factory->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0,
                                    WICBitmapPaletteTypeCustom)))
        { err = "WIC format converter failed"; return false; }
        src = conv;
    }

    const std::filesystem::path outPath = PathFromUtf8(out.path);
    std::error_code ec;
    if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path(), ec);

    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(Widen(out.path).c_str(), GENERIC_WRITE)))
    { err = "WIC stream open failed: " + out.path; return false; }
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(factory->CreateEncoder(out.jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
    { err = "WIC encoder init failed"; return false; }
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(enc->CreateNewFrame(&frame, &props))) { err = "WIC frame failed"; return false; }
    if (out.jpeg && props)
    {
        PROPBAG2 opt[2] = {};
        opt[0].pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        opt[1].pstrName = const_cast<LPOLESTR>(L"JpegYCrCbSubsampling");
        VARIANT v[2];
        VariantInit(&v[0]); VariantInit(&v[1]);
        v[0].vt = VT_R4;  v[0].fltVal = static_cast<float>(p.quality) / 100.0f;
        v[1].vt = VT_UI1; v[1].bVal   = WICJpegYCrCbSubsampling420;
        props->Write(2, opt, v);   // 失敗しても既定の品質で続ける
    }
    if (FAILED(frame->Initialize(props.Get()))) { err = "WIC frame init failed"; return false; }
    WICPixelFormatGUID fmt = out.jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetSize(plan.outW, plan.outH)) || FAILED(frame->SetPixelFormat(&fmt)))
    { err = "WIC frame setup failed"; return false; }
    if (FAILED(frame->WriteSource(src.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(enc->Commit()))
    { err = "WIC write failed"; return false; }
    stream.Reset();   // ファイルを閉じてからサイズを見る

    info.path  = out.path;
    info.mime  = out.jpeg ? "image/jpeg" : "image/png";
    info.w     = plan.outW;
    info.h     = plan.outH;
    info.scale = plan.scale;
    ec.clear();
    info.bytes = std::filesystem::file_size(outPath, ec);
    if (ec) info.bytes = 0;
    return true;
}

bool DecodeImageFile(const std::string& path, std::vector<uint8_t>& bgra, uint32_t& w, uint32_t& h, std::string& err)
{
    ComPtr<IWICImagingFactory> factory;
    if (!Factory(factory, err)) return false;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(factory->CreateDecoderFromFilename(Widen(path).c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &dec)))
    { err = "cannot open image: " + path; return false; }
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(dec->GetFrame(0, &fr))) { err = "image has no frame"; return false; }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)))
    { err = "image format conversion failed"; return false; }
    UINT iw = 0, ih = 0;
    conv->GetSize(&iw, &ih);
    if (iw == 0 || ih == 0 || static_cast<uint64_t>(iw) * ih > 16384ull * 16384ull) { err = "image size is invalid"; return false; }
    bgra.assign(static_cast<size_t>(iw) * ih * 4, 0);
    if (FAILED(conv->CopyPixels(nullptr, iw * 4, static_cast<UINT>(bgra.size()), bgra.data())))
    { err = "image decode failed"; return false; }
    w = iw; h = ih;
    return true;
}

// ===========================================================================
// 3) 要求の表とワーカー
// ===========================================================================
namespace
{
struct ReqEntry { ShotRequest req; std::chrono::steady_clock::time_point at; };
std::mutex                                       g_reqMu;
std::map<std::pair<uint64_t, long long>, ReqEntry> g_reqs;

struct Worker
{
    std::mutex              mu;
    std::condition_variable cv;
    std::deque<Job>         jobs;
    std::deque<Done>        done;
    std::thread             th;
    bool                    stop = false;
    size_t                  inflight = 0;   // 積んだが PopDone されていない数
    ~Worker() { ShutdownImpl(); }

    void ShutdownImpl()
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            stop = true;
        }
        cv.notify_all();
        if (th.joinable()) th.join();
    }
    void Run()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;)
        {
            Job job;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&] { return stop || !jobs.empty(); });
                if (jobs.empty()) break;   // stop かつ空
                job = std::move(jobs.front());
                jobs.pop_front();
            }
            Done d;
            d.reply = job.reply;
            d.baseReply = std::move(job.baseReply);
            d.ok = true;
            std::vector<uint8_t> loaded;
            const uint8_t* px = job.bgra.data();
            uint32_t w = job.srcW, h = job.srcH;
            if (!job.inPath.empty())
            {
                d.ok = DecodeImageFile(job.inPath, loaded, w, h, d.err);
                px = loaded.data();
            }
            if (d.ok)
            {
                for (const OutputSpec& o : job.outputs)
                {
                    OutputInfo info;
                    if (!EncodeBgra(px, w, h, job.params, o, info, d.err)) { d.ok = false; break; }
                    d.outputs.push_back(std::move(info));
                }
            }
            {
                std::lock_guard<std::mutex> lk(mu);
                done.push_back(std::move(d));
            }
        }
        CoUninitialize();
    }
};

Worker& W()
{
    static Worker w;   // 静的デストラクタが join する（アイドル終了）。taskkill では何も残らない
    return w;
}
} // namespace

void PutShotRequest(uint64_t client, long long requestId, const ShotRequest& req)
{
    std::lock_guard<std::mutex> lk(g_reqMu);
    const auto now = std::chrono::steady_clock::now();
    for (auto it = g_reqs.begin(); it != g_reqs.end();)   // 取り残し（中止された撮影）を捨てる
        it = (now - it->second.at > std::chrono::seconds(300)) ? g_reqs.erase(it) : std::next(it);
    g_reqs[{client, requestId}] = {req, now};
}
bool PeekShotRequest(uint64_t client, long long requestId, ShotRequest& out)
{
    std::lock_guard<std::mutex> lk(g_reqMu);
    const auto it = g_reqs.find({client, requestId});
    if (it == g_reqs.end()) return false;
    out = it->second.req;
    return true;
}
bool TakeShotRequest(uint64_t client, long long requestId, ShotRequest& out)
{
    std::lock_guard<std::mutex> lk(g_reqMu);
    const auto it = g_reqs.find({client, requestId});
    if (it == g_reqs.end()) return false;
    out = it->second.req;
    g_reqs.erase(it);
    return true;
}
size_t ShotRequestCount()
{
    std::lock_guard<std::mutex> lk(g_reqMu);
    return g_reqs.size();
}

void Submit(Job&& job)
{
    Worker& w = W();
    {
        std::lock_guard<std::mutex> lk(w.mu);
        if (w.stop) w.stop = false;   // Shutdown 後の再開（テスト）
        if (!w.th.joinable()) w.th = std::thread([&w] { w.Run(); });
        w.jobs.push_back(std::move(job));
        ++w.inflight;
    }
    w.cv.notify_one();
}

bool PopDone(Done& out)
{
    Worker& w = W();
    std::lock_guard<std::mutex> lk(w.mu);
    if (w.done.empty()) return false;
    out = std::move(w.done.front());
    w.done.pop_front();
    if (w.inflight > 0) --w.inflight;
    return true;
}

size_t Pending()
{
    Worker& w = W();
    std::lock_guard<std::mutex> lk(w.mu);
    return w.inflight;
}

void Shutdown()
{
    Worker& w = W();
    w.ShutdownImpl();
    std::lock_guard<std::mutex> lk(w.mu);
    w.th = std::thread();   // join 済み。再開できるよう空にする
}

} // namespace mcpimg
} // namespace dx12e
