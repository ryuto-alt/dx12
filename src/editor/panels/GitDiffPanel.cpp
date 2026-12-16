#include "editor/panels/GitPanels.h"

#include "core/Logger.h"
#include "editor/EditorIcons.h"
#include "editor/EditorTheme.h"
#include "editor/ThumbnailCache.h"   // ThumbGpu / CreateThumbTexture
#include "editor/UiWidgets.h"
#include "graphics/DescriptorHeap.h"
#include "graphics/GraphicsDevice.h"
#include "project/SceneDiff.h"
#include "project/TextDiff.h"
#include "scene/SceneFormatV2.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DirectXTex.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <memory>
#include <thread>
#include <vector>

namespace dx12e::gitui
{

namespace th = dx12e::theme;
using gitops::DiffKind;

namespace
{

constexpr std::uint64_t kTextMaxBytes  = 8ull * 1024 * 1024;     // これを超える文字ファイルは読まない（TextDiff 自体も 1MB 超は要約だけ）
constexpr std::uint64_t kSceneMaxBytes = 128ull * 1024 * 1024;
constexpr std::uint64_t kImageMaxBytes = 128ull * 1024 * 1024;
constexpr u32           kImageMaxDim   = 2048;                   // これを超える画像は縮小して見せる

struct Img
{
    std::vector<uint8_t> rgba;
    u32  w = 0, h = 0;          // 保持している画素の寸法
    u32  origW = 0, origH = 0;  // 元の寸法
    bool ok = false;
};

struct DLine
{
    std::string text;                                  // タブを空白に展開済み
    std::vector<std::pair<size_t, size_t>> spans;
};

struct Entry   // 1 表示行（並べる表示は l/r の 2 列、1 列の表示は l だけ）
{
    int l = -1, r = -1;   // textdiff の rows の添字
    int skipped = 0;      // > 0 のとき「N 行を省略」の区切り
};

struct DiffData
{
    DiffRequest req;
    std::string root;
    DiffKind    kind = DiffKind::Text;
    bool        ok = false;
    std::string error;
    gitops::BlobResult left, right;

    textdiff::DiffResult text;
    bool                 textValid = false;
    std::vector<DLine>   lines;

    scenediff::DiffResult scene;
    bool                  sceneValid = false;

    Img  imgL, imgR, imgD;
    bool diffComparable = false;
    bool imgFailed = false;
};

struct Job
{
    std::uint64_t     id = 0;   // 世代番号（古い結果を見分ける。ポインタは解放後に再利用されうるので使わない）
    std::atomic<bool> done{false};
    std::atomic<bool> cancel{false};
    DiffData          d;
};

std::atomic<int> g_workers{0};   // 動いているワーカーの数（終了時に待つ。ワーカーは待たずに切り離す）

struct Tex
{
    ThumbGpu g;
    bool Valid() const { return g.Valid(); }
};
struct Grave
{
    ThumbGpu g;
    std::uint64_t frame = 0;
};

struct State
{
    std::shared_ptr<Job> job;
    std::uint64_t        nextId = 0;
    std::uint64_t        loadedRevision = ~0ull;   // 作業ツリー・ステージ済みの差分を取ったときの状態の版（変わったら取り直す）

    bool  focusNext = false;

    // 表示の設定
    bool  sbs = true;
    bool  contextOnly = true;
    int   imageMode = 0;       // 0 並べる / 1 スライダ / 2 差の強調
    float slider = 0.5f;

    // 組み立て済みの表示行
    std::uint64_t       builtForId = 0;
    bool                builtSbs = true, builtCtx = true;
    std::vector<Entry>  entries;
    std::vector<size_t> changeAt;   // 変更のかたまりの先頭の entries の添字
    int                 curChange = -1;
    float               pendingScroll = -1.0f;
    float               lineH = 0.0f;
    float               gutterW = 0.0f;

    // 画像のテクスチャ
    std::uint64_t texForId = 0;
    Tex          tex[3];
    std::deque<Grave> grave;
    std::deque<std::pair<std::uint64_t, Microsoft::WRL::ComPtr<ID3D12Resource>>> uploadKeep;
    std::uint64_t frame = 0;
    GraphicsDevice* device = nullptr;
    DescriptorHeap* heap = nullptr;
};

State& St() { static State s; return s; }

// ---------------------------------------------------------------- 文字の差分の行を作る

std::string ExpandTabs(const std::string& in, std::vector<std::pair<size_t, size_t>>& spans)
{
    if (in.find('\t') == std::string::npos) return in;
    std::string out;
    std::vector<size_t> map(in.size() + 1, 0);   // 元のバイト位置 → 新しい位置
    for (size_t i = 0; i < in.size(); ++i)
    {
        map[i] = out.size();
        if (in[i] == '\t') out += "    ";
        else out.push_back(in[i]);
    }
    map[in.size()] = out.size();
    for (auto& sp : spans) { sp.first = map[(std::min)(sp.first, in.size())]; sp.second = map[(std::min)(sp.second, in.size())]; }
    return out;
}

// ---------------------------------------------------------------- 画像のデコード（ワーカー）

bool DecodeImage(const std::string& bytes, const std::string& path, Img& out, const std::atomic<bool>& cancel)
{
    using namespace DirectX;
    std::string ext;
    const size_t dot = path.find_last_of('.');
    if (dot != std::string::npos) for (size_t i = dot + 1; i < path.size(); ++i) ext.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(path[i]))));
    ScratchImage loaded;
    HRESULT hr;
    const uint8_t* src = reinterpret_cast<const uint8_t*>(bytes.data());
    if (ext == "dds")      hr = LoadFromDDSMemory(src, bytes.size(), DDS_FLAGS_NONE, nullptr, loaded);
    else if (ext == "tga") hr = LoadFromTGAMemory(src, bytes.size(), TGA_FLAGS_NONE, nullptr, loaded);
    else if (ext == "hdr") hr = LoadFromHDRMemory(src, bytes.size(), nullptr, loaded);
    else                   hr = LoadFromWICMemory(src, bytes.size(), WIC_FLAGS_NONE, nullptr, loaded);
    if (FAILED(hr)) return false;
    const Image* img = loaded.GetImage(0, 0, 0);
    if (!img || cancel.load()) return false;

    ScratchImage decompressed;
    if (IsCompressed(img->format))
    {
        if (FAILED(Decompress(*img, DXGI_FORMAT_R8G8B8A8_UNORM, decompressed))) return false;
        img = decompressed.GetImage(0, 0, 0);
        if (!img) return false;
    }
    if (cancel.load()) return false;
    ScratchImage converted;
    if (img->format != DXGI_FORMAT_R8G8B8A8_UNORM)
    {
        if (FAILED(Convert(*img, DXGI_FORMAT_R8G8B8A8_UNORM, TEX_FILTER_DEFAULT, TEX_THRESHOLD_DEFAULT, converted))) return false;
        img = converted.GetImage(0, 0, 0);
        if (!img) return false;
    }
    if (cancel.load()) return false;
    out.origW = static_cast<u32>(img->width);
    out.origH = static_cast<u32>(img->height);
    ScratchImage resized;
    const u32 longest = (std::max)(out.origW, out.origH);
    if (longest > kImageMaxDim)
    {
        const double s = static_cast<double>(kImageMaxDim) / static_cast<double>(longest);
        const size_t nw = (std::max)(static_cast<size_t>(1), static_cast<size_t>(static_cast<double>(img->width) * s));
        const size_t nh = (std::max)(static_cast<size_t>(1), static_cast<size_t>(static_cast<double>(img->height) * s));
        if (FAILED(Resize(*img, nw, nh, TEX_FILTER_BOX, resized))) return false;
        img = resized.GetImage(0, 0, 0);
        if (!img) return false;
    }
    out.w = static_cast<u32>(img->width);
    out.h = static_cast<u32>(img->height);
    out.rgba.resize(static_cast<size_t>(out.w) * out.h * 4u);
    for (u32 y = 0; y < out.h; ++y)
        std::memcpy(out.rgba.data() + static_cast<size_t>(y) * out.w * 4u, img->pixels + static_cast<size_t>(y) * img->rowPitch, static_cast<size_t>(out.w) * 4u);
    out.ok = true;
    return true;
}

void MakeImageDiff(const Img& a, const Img& b, Img& d, const std::atomic<bool>& cancel)
{
    d.w = a.w; d.h = a.h; d.origW = a.origW; d.origH = a.origH;
    d.rgba.resize(a.rgba.size());
    for (size_t i = 0; i + 3 < a.rgba.size(); i += 4)
    {
        if ((i & 0xFFFFF) == 0 && cancel.load()) return;
        int m = 0;
        for (size_t c = 0; c < 4; ++c) m = (std::max)(m, std::abs(static_cast<int>(a.rgba[i + c]) - static_cast<int>(b.rgba[i + c])));
        if (m == 0)
        {
            const int g = (static_cast<int>(b.rgba[i]) + static_cast<int>(b.rgba[i + 1]) + static_cast<int>(b.rgba[i + 2])) / 3;
            const uint8_t v = static_cast<uint8_t>(40 + g / 5);   // 変わっていない所は暗いグレー
            d.rgba[i] = d.rgba[i + 1] = d.rgba[i + 2] = v;
            d.rgba[i + 3] = 255;
        }
        else
        {
            d.rgba[i] = 255;
            d.rgba[i + 1] = static_cast<uint8_t>((std::max)(0, 120 - m / 2));
            d.rgba[i + 2] = static_cast<uint8_t>((std::max)(0, 60 - m / 4));
            d.rgba[i + 3] = 255;
        }
    }
    d.ok = true;
}

// ---------------------------------------------------------------- 計算（ワーカー）

gitops::BlobResult ReadSide(const std::string& root, const std::string& rev, const std::string& path, std::uint64_t maxBytes, const std::atomic<bool>* cancel)
{
    if (rev == "-")
    {
        gitops::BlobResult b;
        b.missing = true;
        return b;
    }
    return gitops::ReadBlobAt(root, rev, path, maxBytes, cancel);
}

// 比べ終わった元のバイト列を手放す（大きいファイルを、窓を閉じるまで 2 つ持ち続けない）。サイズ・欠落などの情報は残す。
void FreeBlobs(DiffData& d)
{
    std::string().swap(d.left.data);
    std::string().swap(d.right.data);
}

void Compute(Job& job)
{
    DiffData& d = job.d;
    d.kind = gitops::ClassifyDiffPath(d.req.path);
    const std::string oldPath = d.req.oldPath.empty() ? d.req.path : d.req.oldPath;
    std::uint64_t cap = kTextMaxBytes;
    if (d.kind == DiffKind::Scene) cap = kSceneMaxBytes;
    else if (d.kind == DiffKind::Image) cap = kImageMaxBytes;
    else if (d.kind == DiffKind::Other) cap = 0;   // 中身は読まず、サイズだけ

    d.left  = ReadSide(d.root, d.req.leftRev, oldPath, cap, &job.cancel);
    if (job.cancel.load()) return;
    d.right = ReadSide(d.root, d.req.rightRev, d.req.path, cap, &job.cancel);
    if (job.cancel.load()) return;
    if (!d.left.ok && !d.left.missing && !d.left.tooLarge) { d.error = d.left.error.empty() ? "旧版を読めませんでした" : d.left.error; return; }
    if (!d.right.ok && !d.right.missing && !d.right.tooLarge) { d.error = d.right.error.empty() ? "新版を読めませんでした" : d.right.error; return; }
    d.ok = true;

    if (d.left.tooLarge || d.right.tooLarge) return;

    if (d.kind == DiffKind::Scene)
    {
        auto parse = [](const gitops::BlobResult& b, nlohmann::json& out) -> bool
        {
            if (!b.ok) { out = nlohmann::json::object(); out["entities"] = nlohmann::json::array(); return true; }   // 無い側は空のシーン
            std::string t = b.data;
            if (t.size() >= 3 && static_cast<unsigned char>(t[0]) == 0xEF && static_cast<unsigned char>(t[1]) == 0xBB && static_cast<unsigned char>(t[2]) == 0xBF) t.erase(0, 3);
            out = nlohmann::json::parse(t, nullptr, false);
            if (!out.is_object()) return false;
            if (scenefmt::IsV2(out)) scenefmt::InflateScene(out);
            scenefmt::NormalizeFloats(out);
            return true;
        };
        if (job.cancel.load()) return;
        nlohmann::json a, b;
        const bool pa = parse(d.left, a);
        if (job.cancel.load()) return;
        if (pa && parse(d.right, b))
        {
            if (job.cancel.load()) return;
            d.scene = scenediff::Diff(a, b);
            d.sceneValid = true;
            FreeBlobs(d);   // 元の文字列は持ち続けない
            return;
        }
        d.kind = DiffKind::Text;   // JSON として読めない → 文字の差分に落とす
    }

    if (job.cancel.load()) return;
    if (d.kind == DiffKind::Text)
    {
        const std::string empty;
        textdiff::DiffOptions opt;
        d.text = textdiff::Diff(d.left.ok ? d.left.data : empty, d.right.ok ? d.right.data : empty, opt);
        if (job.cancel.load()) return;
        d.textValid = true;
        d.lines.resize(d.text.rows.size());
        for (size_t i = 0; i < d.text.rows.size(); ++i)
        {
            d.lines[i].spans = d.text.rows[i].spans;
            d.lines[i].text = ExpandTabs(d.text.rows[i].text, d.lines[i].spans);
        }
        FreeBlobs(d);   // 行は d.text / d.lines にあるので、元の文字列は持ち続けない
        return;
    }

    if (d.kind == DiffKind::Image)
    {
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (d.left.ok) DecodeImage(d.left.data, oldPath, d.imgL, job.cancel);
        if (!job.cancel.load() && d.right.ok) DecodeImage(d.right.data, d.req.path, d.imgR, job.cancel);
        if (SUCCEEDED(co)) CoUninitialize();
        FreeBlobs(d);    // 元のバイト列は持ち続けない
        if (job.cancel.load()) return;
        d.imgFailed = (d.left.ok && !d.imgL.ok) || (d.right.ok && !d.imgR.ok);
        if (d.imgL.ok && d.imgR.ok && d.imgL.w == d.imgR.w && d.imgL.h == d.imgR.h)
        {
            d.diffComparable = true;
            MakeImageDiff(d.imgL, d.imgR, d.imgD, job.cancel);
            if (job.cancel.load()) d.diffComparable = false;
        }
    }
}

// 今のジョブを取り消す。ワーカーは待たない（git の読み出しが長引いても UI を止めない）。
// 取り消されたジョブは s.job から外れるので、結果が出ても世代番号が合わず捨てられる。
void StopWorker()
{
    State& s = St();
    if (s.job) s.job->cancel.store(true);
}

void StartJob(State& s, const std::string& root, const DiffRequest& req)
{
    StopWorker();
    auto job = std::make_shared<Job>();
    job->id = ++s.nextId;
    job->d.req = req;
    job->d.root = root;
    s.job = job;
    s.loadedRevision = ~0ull;
    g_workers.fetch_add(1);
    std::thread([job]()
    {
        try { Compute(*job); }
        catch (const std::exception& ex) { job->d.ok = false; job->d.error = ex.what(); }
        catch (...) { job->d.ok = false; job->d.error = "不明なエラー"; }
        job->done.store(true);
        g_workers.fetch_sub(1);
    }).detach();
}

// ジョブと画像を手放す（窓を閉じたとき・別のプロジェクトへ移ったとき）。画像のテクスチャは GPU が使い終わるまで墓場で待たせる。
void DropJob(State& s)
{
    StopWorker();
    s.job.reset();
    s.builtForId = 0;
    s.texForId = 0;
    s.entries.clear();
    s.entries.shrink_to_fit();
    s.changeAt.clear();
    for (Tex& t : s.tex)
        if (t.Valid()) { s.grave.push_back({std::move(t.g), s.frame}); t.g = ThumbGpu{}; }
}

// ---------------------------------------------------------------- 表示行の組み立て（メインスレッド）

void BuildEntries(State& s, const DiffData& d)
{
    s.entries.clear();
    s.changeAt.clear();
    s.curChange = -1;
    const auto& rows = d.text.rows;
    const int n = static_cast<int>(rows.size());
    std::vector<char> keep(static_cast<size_t>(n), s.contextOnly ? 0 : 1);
    if (s.contextOnly)
    {
        const int ctx = 3;
        for (int i = 0; i < n; ++i)
            if (rows[static_cast<size_t>(i)].op != textdiff::RowOp::Equal)
                for (int j = (std::max)(0, i - ctx); j <= (std::min)(n - 1, i + ctx); ++j) keep[static_cast<size_t>(j)] = 1;
    }
    int i = 0;
    while (i < n)
    {
        if (!keep[static_cast<size_t>(i)])
        {
            int j = i;
            while (j < n && !keep[static_cast<size_t>(j)]) ++j;
            Entry e; e.skipped = j - i;
            s.entries.push_back(e);
            i = j;
            continue;
        }
        if (rows[static_cast<size_t>(i)].op == textdiff::RowOp::Equal)
        {
            Entry e; e.l = i; e.r = i;
            s.entries.push_back(e);
            ++i;
            continue;
        }
        std::vector<int> dels, ins;
        int j = i;
        while (j < n && rows[static_cast<size_t>(j)].op != textdiff::RowOp::Equal)
        {
            (rows[static_cast<size_t>(j)].op == textdiff::RowOp::Delete ? dels : ins).push_back(j);
            ++j;
        }
        s.changeAt.push_back(s.entries.size());
        if (s.sbs)
        {
            const size_t m = (std::max)(dels.size(), ins.size());
            for (size_t k = 0; k < m; ++k)
            {
                Entry e;
                e.l = k < dels.size() ? dels[k] : -1;
                e.r = k < ins.size() ? ins[k] : -1;
                s.entries.push_back(e);
            }
        }
        else
        {
            for (int x : dels) { Entry e; e.l = x; s.entries.push_back(e); }
            for (int x : ins)  { Entry e; e.l = x; s.entries.push_back(e); }
        }
        i = j;
    }
    s.builtSbs = s.sbs;
    s.builtCtx = s.contextOnly;
}

const char* EolName(textdiff::EolStyle e)
{
    switch (e)
    {
    case textdiff::EolStyle::Lf: return "LF";
    case textdiff::EolStyle::CrLf: return "CRLF";
    case textdiff::EolStyle::Mixed: return "混在";
    default: return "なし";
    }
}

std::string SizeText(std::uint64_t b)
{
    char buf[48];
    if (b >= 1024ull * 1024) std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / (1024.0 * 1024.0));
    else if (b >= 1024) std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(b) / 1024.0);
    else std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(b));
    return buf;
}

// ---------------------------------------------------------------- 描画: 文字

void DrawLineText(ImDrawList* dl, const ImVec2& p, float width, const DLine& ln, ImU32 textCol, ImU32 spanCol)
{
    dl->PushClipRect(p, ImVec2(p.x + width, p.y + ImGui::GetTextLineHeight() + ui::Px(2.0f)), true);
    for (const auto& sp : ln.spans)
    {
        const size_t b = (std::min)(sp.first, ln.text.size()), e = (std::min)(sp.second, ln.text.size());
        if (e <= b) continue;
        const float x0 = ImGui::CalcTextSize(ln.text.c_str(), ln.text.c_str() + b).x;
        const float x1 = ImGui::CalcTextSize(ln.text.c_str(), ln.text.c_str() + e).x;
        dl->AddRectFilled(ImVec2(p.x + x0, p.y), ImVec2(p.x + x1, p.y + ImGui::GetTextLineHeight() + ui::Px(1.0f)), spanCol);
    }
    dl->AddText(p, textCol, ln.text.c_str());
    dl->PopClipRect();
}

void DrawTextDiff(State& s, const DiffData& d)
{
    const textdiff::DiffResult& r = d.text;
    if (r.binary) { ImGui::TextDisabled("バイナリのファイルなので表示できません（%s → %s）", SizeText(r.oldBytes).c_str(), SizeText(r.newBytes).c_str()); return; }
    if (r.truncated)
    {
        ImGui::TextDisabled("大きいファイルなので行の差分は出しません（%zu 行 / %s → %zu 行 / %s）", r.oldLines, SizeText(r.oldBytes).c_str(), r.newLines, SizeText(r.newBytes).c_str());
        return;
    }

    // 行の中身の差と別に、改行コード・最終行の改行の違いをラベルで示す
    if (r.eolChanged) { ImGui::TextColored(th::Warn, "改行コードが変わっています（%s → %s）", EolName(r.oldEol), EolName(r.newEol)); }
    if (r.finalNewlineChanged) { ImGui::TextColored(th::Warn, "最終行の改行が%sになりました", r.newFinalNewline ? "あり" : "なし"); }
    if (r.identical)
    {
        if (r.eolChanged || r.finalNewlineChanged) ImGui::TextDisabled("行の中身は同じです（上の違いだけ）");
        else ImGui::TextDisabled("差分はありません");
        return;
    }
    if (r.approximate) ImGui::TextDisabled("変更が多いため、真ん中をまとめて置き換えとして表示しています");

    // 設定
    if (ToggleButton("並べて表示", s.sbs)) s.sbs = true;
    ImGui::SameLine();
    if (ToggleButton("1 列", !s.sbs)) s.sbs = false;
    ImGui::SameLine(0, ui::Px(16.0f));
    ui::Checkbox("変更の周辺だけ", &s.contextOnly);
    ImGui::SameLine(0, ui::Px(16.0f));
    ImGui::TextColored(th::Good, "+%zu", r.added);
    ImGui::SameLine();
    ImGui::TextColored(th::Bad, "-%zu", r.removed);

    if (s.builtForId != s.job->id || s.builtSbs != s.sbs || s.builtCtx != s.contextOnly) BuildEntries(s, d);
    s.builtForId = s.job->id;

    ImGui::SameLine(0, ui::Px(16.0f));
    const bool hasChanges = !s.changeAt.empty();
    ImGui::BeginDisabled(!hasChanges);
    if (ImGui::SmallButton("前の変更") && hasChanges)
    {
        s.curChange = s.curChange <= 0 ? static_cast<int>(s.changeAt.size()) - 1 : s.curChange - 1;
        s.pendingScroll = static_cast<float>(s.changeAt[static_cast<size_t>(s.curChange)]);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("次の変更") && hasChanges)
    {
        s.curChange = s.curChange + 1 >= static_cast<int>(s.changeAt.size()) ? 0 : s.curChange + 1;
        s.pendingScroll = static_cast<float>(s.changeAt[static_cast<size_t>(s.curChange)]);
    }
    ImGui::EndDisabled();
    if (hasChanges) { ImGui::SameLine(); ImGui::TextDisabled("%d / %zu", (std::max)(0, s.curChange + 1), s.changeAt.size()); }

    s.lineH = ImGui::GetTextLineHeight() + ui::Px(3.0f);
    s.gutterW = ImGui::CalcTextSize("00000").x + ui::Px(10.0f);
    ImGui::BeginChild("##gdrows", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (s.pendingScroll >= 0.0f)
    {
        ImGui::SetScrollY((std::max)(0.0f, s.pendingScroll * s.lineH - ImGui::GetWindowHeight() * 0.3f));
        s.pendingScroll = -1.0f;
    }
    const ImU32 bgDel = ImGui::GetColorU32(th::WithAlpha(th::Bad, 0.16f)), bgIns = ImGui::GetColorU32(th::WithAlpha(th::Good, 0.16f));
    const ImU32 spDel = ImGui::GetColorU32(th::WithAlpha(th::Bad, 0.42f)), spIns = ImGui::GetColorU32(th::WithAlpha(th::Good, 0.42f));
    const ImU32 cText = ImGui::GetColorU32(th::Text), cDim = ImGui::GetColorU32(th::TextDim);
    const ImU32 bgSkip = ImGui::GetColorU32(th::WithAlpha(th::Accent, 0.10f));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ui::PushMono();
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(s.entries.size()), s.lineH);
    while (clip.Step())
    {
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
        {
            const Entry& e = s.entries[static_cast<size_t>(i)];
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float W = ImGui::GetContentRegionAvail().x;
            ImGui::Dummy(ImVec2(W, s.lineH));
            if (e.skipped > 0)
            {
                dl->AddRectFilled(p, ImVec2(p.x + W, p.y + s.lineH), bgSkip);
                char t[64];
                std::snprintf(t, sizeof(t), "… %d 行を省略", e.skipped);
                dl->AddText(ImVec2(p.x + s.gutterW, p.y + ui::Px(1.0f)), cDim, t);
                continue;
            }
            auto side = [&](int ri, float x0, float w, bool leftSide)
            {
                if (ri < 0) { dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x0 + w, p.y + s.lineH), ImGui::GetColorU32(th::WithAlpha(th::Bg3, 0.35f))); return; }
                const textdiff::DiffRow& row = r.rows[static_cast<size_t>(ri)];
                const bool del = row.op == textdiff::RowOp::Delete, ins = row.op == textdiff::RowOp::Insert;
                if (del) dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x0 + w, p.y + s.lineH), bgDel);
                if (ins) dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x0 + w, p.y + s.lineH), bgIns);
                char num[16];
                const int ln = (leftSide && row.op != textdiff::RowOp::Insert) ? row.oldLine : row.newLine;
                if (ln > 0) std::snprintf(num, sizeof(num), "%5d", ln); else num[0] = '\0';
                dl->AddText(ImVec2(x0 + ui::Px(2.0f), p.y + ui::Px(1.0f)), cDim, num);
                const char* mark = del ? "-" : (ins ? "+" : " ");
                (void)mark;
                DrawLineText(dl, ImVec2(x0 + s.gutterW, p.y + ui::Px(1.0f)), w - s.gutterW, d.lines[static_cast<size_t>(ri)], cText, del ? spDel : spIns);
            };
            if (s.sbs)
            {
                const float half = std::floor(W * 0.5f);
                side(e.l, p.x, half - 1.0f, true);
                side(e.r, p.x + half, W - half, false);
            }
            else
            {
                const textdiff::DiffRow& row = r.rows[static_cast<size_t>(e.l)];
                const bool del = row.op == textdiff::RowOp::Delete, ins = row.op == textdiff::RowOp::Insert;
                if (del) dl->AddRectFilled(p, ImVec2(p.x + W, p.y + s.lineH), bgDel);
                if (ins) dl->AddRectFilled(p, ImVec2(p.x + W, p.y + s.lineH), bgIns);
                char num[24];
                std::snprintf(num, sizeof(num), "%5d %5d", row.oldLine, row.newLine);
                if (row.oldLine == 0) std::snprintf(num, sizeof(num), "      %5d", row.newLine);
                if (row.newLine == 0) std::snprintf(num, sizeof(num), "%5d      ", row.oldLine);
                dl->AddText(ImVec2(p.x + ui::Px(2.0f), p.y + ui::Px(1.0f)), cDim, num);
                const float gw = ImGui::CalcTextSize("00000 00000").x + ui::Px(14.0f);
                DrawLineText(dl, ImVec2(p.x + gw, p.y + ui::Px(1.0f)), W - gw, d.lines[static_cast<size_t>(e.l)], cText, del ? spDel : spIns);
            }
        }
    }
    ui::PopMono();
    ImGui::EndChild();
}

// ---------------------------------------------------------------- 描画: シーン

void DrawScene(const DiffData& d, const Host& host, EditorContext& ctx)
{
    const scenediff::DiffResult& r = d.scene;
    if (r.Empty()) { ImGui::TextDisabled("シーンの内容に差分はありません"); return; }
    ImGui::Text("エンティティ:");
    ImGui::SameLine(); ImGui::TextColored(th::Good, "追加 %zu", r.added);
    ImGui::SameLine(); ImGui::TextColored(th::Bad, "削除 %zu", r.removed);
    ImGui::SameLine(); ImGui::TextColored(th::Warn, "変更 %zu", r.modified);
    ImGui::SameLine(); ImGui::TextDisabled("（フィールドの変更 %zu 件）", r.fieldChanges);
    if (r.orderChanged) ImGui::TextDisabled("エンティティの並び順も変わっています");
    if (r.legacyMatching) ImGui::TextDisabled("古い形式（guid なし）のシーンなので、名前と出現順で突き合わせています");

    ImGui::BeginChild("##gdscene", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (!r.settings.empty())
    {
        if (ImGui::TreeNodeEx("シーンの設定", ImGuiTreeNodeFlags_DefaultOpen))
        {
            for (const auto& sc : r.settings)
            {
                const std::string key = sc.field.empty() ? sc.key : sc.key + "." + sc.field;
                ImGui::BulletText("%s: %s → %s", key.c_str(),
                                  sc.hasBefore ? scenediff::DescribeValue(sc.before).c_str() : "(なし)",
                                  sc.hasAfter ? scenediff::DescribeValue(sc.after).c_str() : "(なし)");
            }
            ImGui::TreePop();
        }
    }
    int idx = 0;
    for (const auto& ec : r.entities)
    {
        ImGui::PushID(idx++);
        const char* tag = ec.kind == scenediff::EntityChangeKind::Added ? "追加" : ec.kind == scenediff::EntityChangeKind::Removed ? "削除" : "変更";
        const ImVec4 col = ec.kind == scenediff::EntityChangeKind::Added ? th::Good : ec.kind == scenediff::EntityChangeKind::Removed ? th::Bad : th::Warn;
        std::string label = std::string(tag) + "  " + (ec.name.empty() ? "(名前なし)" : ec.name);
        if (ec.renamed) label += "  （旧名: " + ec.oldName + "）";
        const bool hasDetail = ec.parentChanged || !ec.addedComponents.empty() || !ec.removedComponents.empty() || !ec.fields.empty();
        ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
        if (!hasDetail) fl |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        const bool open = ImGui::TreeNodeEx("##ent", fl, "%s", label.c_str());
        ImGui::PopStyleColor();
        // 名前の行を押すとヒエラルキーで選ぶ（削除されたものは今のシーンに無い）
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen() && ec.kind != scenediff::EntityChangeKind::Removed && !ec.guid.empty() && host.selectEntity)
        {
            if (!host.selectEntity(ec.guid)) ctx.Notify(ui::ToastKind::Info, "このエンティティは今開いているシーンにありません");
        }
        if (ImGui::IsItemHovered() && ec.kind != scenediff::EntityChangeKind::Removed && !ec.guid.empty()) ImGui::SetTooltip("クリックでヒエラルキーの選択へ");
        if (hasDetail && open)
        {
            if (ec.parentChanged)
                ImGui::BulletText("親: %s → %s", ec.oldParent.empty() ? "(ルート)" : ec.oldParent.c_str(), ec.newParent.empty() ? "(ルート)" : ec.newParent.c_str());
            for (const auto& c : ec.addedComponents) { ImGui::TextColored(th::Good, "    + コンポーネント %s", c.c_str()); }
            for (const auto& c : ec.removedComponents) { ImGui::TextColored(th::Bad, "    - コンポーネント %s", c.c_str()); }
            for (const auto& f : ec.fields)
            {
                const std::string key = f.field.empty() ? f.component : f.component + "." + f.field;
                ImGui::BulletText("%s: %s → %s", key.c_str(),
                                  f.hasBefore ? scenediff::DescribeValue(f.before).c_str() : "(なし)",
                                  f.hasAfter ? scenediff::DescribeValue(f.after).c_str() : "(なし)");
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

// ---------------------------------------------------------------- 描画: 画像

void DrawImage(State& s, const DiffData& d)
{
    if (d.imgFailed) ImGui::TextColored(th::Warn, "画像として読めなかった版があります");
    const Img& a = d.imgL;
    const Img& b = d.imgR;
    // 寸法とサイズの変化
    ImGui::TextDisabled("旧: %s    新: %s",
        d.left.missing ? "(なし)" : (std::to_string(a.origW) + "×" + std::to_string(a.origH) + "  " + SizeText(d.left.size)).c_str(),
        d.right.missing ? "(なし)" : (std::to_string(b.origW) + "×" + std::to_string(b.origH) + "  " + SizeText(d.right.size)).c_str());
    if (a.ok && b.ok && (a.origW != b.origW || a.origH != b.origH)) ImGui::TextColored(th::Warn, "寸法が変わっています");

    if (ToggleButton("左右", s.imageMode == 0)) s.imageMode = 0;
    ImGui::SameLine();
    ImGui::BeginDisabled(!(a.ok && b.ok));
    if (ToggleButton("スライダ", s.imageMode == 1)) s.imageMode = 1;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!d.diffComparable);
    if (ToggleButton("差の強調", s.imageMode == 2)) s.imageMode = 2;
    ImGui::EndDisabled();
    if (!d.diffComparable && a.ok && b.ok) { ImGui::SameLine(); ImGui::TextDisabled("（寸法が違うため差の強調はできません）"); }
    if (s.imageMode == 2 && !d.diffComparable) s.imageMode = 0;
    if (s.imageMode == 1 && !(a.ok && b.ok)) s.imageMode = 0;

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::BeginChild("##gdimg", ImVec2(0, 0), ImGuiChildFlags_Borders);
    const ImVec2 area = ImGui::GetContentRegionAvail();
    (void)avail;
    auto texH = [&](int i) -> ImTextureID { return s.tex[i].Valid() ? static_cast<ImTextureID>(s.tex[i].g.handle) : static_cast<ImTextureID>(0); };

    if (s.imageMode == 0)
    {
        const float half = std::floor((area.x - ui::Px(8.0f)) * 0.5f);
        for (int side = 0; side < 2; ++side)
        {
            const Img& im = side == 0 ? a : b;
            ImGui::BeginGroup();
            ImGui::TextDisabled(side == 0 ? "旧" : "新");
            if (im.ok && texH(side))
            {
                const float sc = (std::min)(half / static_cast<float>(im.w), (area.y - ui::Px(28.0f)) / static_cast<float>(im.h));
                const float k = (std::min)(sc, 8.0f);
                ImGui::Image(texH(side), ImVec2(static_cast<float>(im.w) * k, static_cast<float>(im.h) * k));
            }
            else ImGui::TextDisabled(im.ok ? "読み込み中..." : "(なし)");
            ImGui::EndGroup();
            if (side == 0) ImGui::SameLine(0, ui::Px(8.0f));
        }
    }
    else if (s.imageMode == 1)
    {
        const float sc = (std::min)(area.x / static_cast<float>(a.w), area.y / static_cast<float>(a.h));
        const float k = (std::min)(sc, 8.0f);
        const ImVec2 sz(static_cast<float>(a.w) * k, static_cast<float>(a.h) * k);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##slide", sz);
        if (ImGui::IsItemActive()) s.slider = std::clamp((ImGui::GetIO().MousePos.x - p.x) / sz.x, 0.0f, 1.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (texH(0) && texH(1))
        {
            const float x = p.x + sz.x * s.slider;
            dl->AddImage(texH(0), p, ImVec2(x, p.y + sz.y), ImVec2(0, 0), ImVec2(s.slider, 1));
            dl->AddImage(texH(1), ImVec2(x, p.y), ImVec2(p.x + sz.x, p.y + sz.y), ImVec2(s.slider, 0), ImVec2(1, 1));
            // 境目の線は黄の指針ではなく通常の文字色（黄の線の予算を使わない）
            dl->AddLine(ImVec2(x, p.y), ImVec2(x, p.y + sz.y), ImGui::GetColorU32(th::TextHi), ui::PxF(2.0f));
            const ImU32 labelCol = ImGui::GetColorU32(th::WithAlpha(th::Text, 0.86f));
            dl->AddText(ImVec2(p.x + ui::Px(4.0f), p.y + ui::Px(2.0f)), labelCol, "旧");
            dl->AddText(ImVec2(p.x + sz.x - ImGui::CalcTextSize("新").x - ui::Px(4.0f), p.y + ui::Px(2.0f)), labelCol, "新");
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("ドラッグで境目を動かします");
    }
    else
    {
        const Img& im = d.imgD;
        const float sc = (std::min)(area.x / static_cast<float>(im.w), area.y / static_cast<float>(im.h));
        const float k = (std::min)(sc, 8.0f);
        if (texH(2)) ImGui::Image(texH(2), ImVec2(static_cast<float>(im.w) * k, static_cast<float>(im.h) * k));
        else ImGui::TextDisabled("読み込み中...");
        ImGui::TextDisabled("赤い所が変わった画素です");
    }
    ImGui::EndChild();
}

void DrawOther(const DiffData& d)
{
    auto describe = [](const gitops::BlobResult& b) -> std::string
    {
        if (b.missing) return "(なし)";
        return SizeText(b.size);
    };
    ImGui::TextWrapped("このファイルは中身を表示できません（%s → %s）", describe(d.left).c_str(), describe(d.right).c_str());
    if (!d.left.missing && !d.right.missing)
        ImGui::TextDisabled(d.left.size == d.right.size ? "サイズは同じです" : "サイズが変わっています");
}

} // namespace

// ================================================================ 公開

void OpenDiff(EditorContext& ctx, const std::string& root, const DiffRequest& req)
{
    State& s = St();
    StartJob(s, root, req);
    s.builtForId = 0;
    s.texForId = 0;
    s.curChange = -1;
    s.pendingScroll = 0.0f;
    ctx.showGitDiff = true;
    s.focusNext = true;   // ほかの窓（履歴など）の背面に隠れないよう、次のフレームで手前へ出す
}

void PumpGitDiffImages(GraphicsDevice* device, DescriptorHeap* heap, ID3D12GraphicsCommandList* cmdList)
{
    State& s = St();
    ++s.frame;
    s.device = device; s.heap = heap;
    constexpr std::uint64_t kGraveFrames = 8;
    while (!s.grave.empty() && s.frame - s.grave.front().frame >= kGraveFrames)
    {
        if (s.heap && s.grave.front().g.srv != 0xFFFFFFFFu) s.heap->Free(s.grave.front().g.srv);
        s.grave.pop_front();
    }
    while (!s.uploadKeep.empty() && s.frame - s.uploadKeep.front().first >= kGraveFrames) s.uploadKeep.pop_front();

    if (!device || !heap || !cmdList || !s.job || !s.job->done.load() || s.texForId == s.job->id) return;
    DiffData& d = s.job->d;
    s.texForId = s.job->id;
    for (Tex& t : s.tex)
        if (t.Valid()) { s.grave.push_back({std::move(t.g), s.frame}); t.g = ThumbGpu{}; }
    if (!d.ok || d.kind != DiffKind::Image) return;
    Img* imgs[3] = {&d.imgL, &d.imgR, &d.imgD};
    for (int i = 0; i < 3; ++i)
    {
        if (!imgs[i]->ok) continue;
        ThumbGpu g;
        if (!CreateThumbTexture(*device, *heap, cmdList, imgs[i]->rgba.data(), imgs[i]->w, imgs[i]->h, g)) continue;
        s.uploadKeep.emplace_back(s.frame, g.upload);
        g.upload.Reset();
        s.tex[i].g = std::move(g);
        std::vector<uint8_t>().swap(imgs[i]->rgba);   // GPU へ渡したので、CPU 側の画素は持ち続けない
    }
}

void RenderGitDiffPanel(EditorContext& ctx, const Host& host)
{
    State& s = St();
    if (!ctx.showGitDiff)
    {
        if (s.job) DropJob(s);   // 閉じたら、計算結果と画像を持ち続けない
        return;
    }
    // 別のプロジェクトで取った結果は見せない
    if (s.job && s.job->d.root != host.root) DropJob(s);
    // 作業ツリー・ステージ済みの差分は、ステージ・破棄・編集で状態が変わったら取り直す
    if (s.job && s.job->done.load())
    {
        const std::string& rr = s.job->d.req.rightRev;
        if (rr.empty() || rr == ":")
        {
            if (s.loadedRevision == ~0ull) s.loadedRevision = host.revision;
            else if (s.loadedRevision != host.revision && !host.busy)
            {
                const DiffRequest req = s.job->d.req;
                const std::string root = s.job->d.root;
                StartJob(s, root, req);
                s.loadedRevision = host.revision;
            }
        }
    }
    ImGui::SetNextWindowSize(ui::Px(920.0f, 620.0f), ImGuiCond_FirstUseEver);
    if (s.focusNext) { ImGui::SetNextWindowFocus(); s.focusNext = false; }
    if (!ImGui::Begin("Git 差分###GitDiff", &ctx.showGitDiff)) { ImGui::End(); return; }
    if (!s.job)
    {
        ImGui::TextDisabled("「Git 変更」窓の変更をダブルクリックするか、履歴でファイルを選ぶと、ここに差分が出ます。");
        ImGui::End();
        return;
    }
    const DiffData& d = s.job->d;
    ImGui::TextUnformatted(d.req.path.c_str());
    if (!d.req.oldPath.empty() && d.req.oldPath != d.req.path) { ImGui::SameLine(); ImGui::TextDisabled("（旧: %s）", d.req.oldPath.c_str()); }
    if (!d.req.title.empty()) ImGui::TextDisabled("%s", d.req.title.c_str());
    ImGui::SameLine(0, ui::Px(16.0f));
    if (ImGui::SmallButton("このファイルの履歴")) OpenHistory(ctx, host.root, d.req.path);
    ImGui::Separator();

    if (!s.job->done.load()) { ImGui::TextDisabled("差分を計算しています..."); ImGui::End(); return; }
    if (!d.ok) { ImGui::TextColored(th::Bad, "差分を取得できませんでした"); ImGui::TextWrapped("%s", d.error.c_str()); ImGui::End(); return; }

    if (d.kind == DiffKind::Other) DrawOther(d);
    else if (d.left.tooLarge || d.right.tooLarge)
    {
        const std::uint64_t sz = (std::max)(d.left.size, d.right.size);
        ImGui::TextWrapped("大きすぎて表示できません（%s）", SizeText(sz).c_str());
    }
    else if (d.kind == DiffKind::Scene && d.sceneValid) DrawScene(d, host, ctx);
    else if (d.kind == DiffKind::Text && d.textValid)   DrawTextDiff(s, d);
    else if (d.kind == DiffKind::Image)                  DrawImage(s, d);
    else                                                 DrawOther(d);
    ImGui::End();
}

void ShutdownGitDiff()
{
    State& s = St();
    StopWorker();
    s.job.reset();
    s.builtForId = 0;
    s.texForId = 0;
    // 切り離したワーカーが git の読み出しを終えるのを待つ（最長 10 秒。取り消し済みなので多くは直ちに終わる）
    for (int i = 0; i < 1000 && g_workers.load() > 0; ++i) Sleep(10);
    if (s.heap) { for (Tex& t : s.tex) if (t.Valid() && t.g.srv != 0xFFFFFFFFu) s.heap->Free(t.g.srv); for (auto& g : s.grave) if (g.g.srv != 0xFFFFFFFFu) s.heap->Free(g.g.srv); }
    for (Tex& t : s.tex) t.g = ThumbGpu{};
    s.grave.clear();
    s.uploadKeep.clear();
}

bool ToggleButton(const char* label, bool active)
{
    if (active)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, th::Selection);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, th::SelectionHover);
        ImGui::PushStyleColor(ImGuiCol_Text, th::Text);
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    }
    const bool clicked = ui::v2::Button(label);
    ImGui::PopStyleColor(active ? 3 : 1);
    return clicked && !active;
}

ImVec4 MarkColor(char mark)
{
    switch (mark)
    {
    case 'A': return th::Good;
    case 'M': return th::Warn;
    case 'R': return th::Accent;
    case 'D': case 'U': return th::Bad;
    default:  return th::TextDim;   // '?'
    }
}

} // namespace dx12e::gitui
