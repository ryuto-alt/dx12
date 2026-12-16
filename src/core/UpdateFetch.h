#pragma once

// ===========================================================================
// 更新ファイルの取得（WinHTTP の Range 要求）。Updater.cpp と、検証入口 --update-fetch-test が使う。
//   ・PrepareRemote … リダイレクトをたどって実体の URL を 1 回だけ決め、Range に対応しているか・全体の大きさを調べる
//   ・DownloadParallel … zip 全体を 4MB ずつ複数の接続（既定 6 本）で取る。途中からの再開つき（<部分ファイル>.state）
//   ・FetchDeltaFiles  … zip の中央ディレクトリを読み、変わったファイルだけを Range で取って展開し、sha256 を確かめて stageDir へ置く
// 判定の純ロジックは UpdateDelta.h（tests/update_delta_test.cpp）。ここは通信とスレッドだけ。
// すべて呼び出し側のスレッドをブロックする。progress / cancelled は呼び出し側（UI のあるスレッド）から呼ぶ（ワーカーからは呼ばない）。
// ===========================================================================

#include "core/UpdateDelta.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace dx12e::updatefetch
{

struct Options
{
    int      connections = 6;                 // 同時の接続数
    uint64_t chunkBytes  = 4ull << 20;        // 1 回の Range 要求の大きさ
    std::function<void(uint64_t done, uint64_t total)> progress;   // 約 50ms おき。呼び出し側のスレッドで呼ぶ
    std::function<bool()>                              cancelled;  // true なら中止
    std::function<void(const std::string&)>            log;        // 診断ログ（Logger 前でも安全な出口を呼び出し側が渡す）
};

struct Remote
{
    std::wstring finalUrl;        // 実体の URL（署名付き。リダイレクトを解決済み）。解決できなければ元の URL
    bool         autoRedirect = false;   // true = finalUrl は元の URL で、要求ごとに WinHTTP がリダイレクトを追う
    uint64_t     size = 0;
    bool         rangeOk = false;
    int          status = 0;
};

// リダイレクトをたどり、Range: bytes=0-0 で対応と全体の大きさを調べる。通信できなければ false（status に最後の HTTP 状態）。
bool PrepareRemote(const std::wstring& url, Remote& out, const Options& opt);

// 1 範囲を取る（小さい物用）。成功で true。
bool FetchRange(const Remote& r, uint64_t offset, uint64_t length, std::vector<uint8_t>& out, std::string& err);

// zip 全体を dest へ。途中のファイル dest + ".part" と dest + ".part.state" から再開できる。
// resumeKey: 続きとみなす鍵（URL のパス + zip の sha256 など）。違えば最初から。成功したら dest に確定し、.part と .state は消す。
// 戻り値の rangeUnsupported = true のとき、呼び出し側は従来の 1 本の取得へ戻る。
struct DownloadResult
{
    bool        ok = false;
    bool        rangeUnsupported = false;
    bool        cancelled = false;
    uint64_t    resumedBytes = 0;
    std::string err;
};
DownloadResult DownloadParallel(const Remote& r, const std::filesystem::path& dest, const std::string& resumeKey, const Options& opt);

struct DeltaResult
{
    bool        ok = false;
    bool        cancelled = false;
    uint64_t    downloadedBytes = 0;   // 通信した量（圧縮後）
    uint64_t    totalBytes = 0;        // 取る予定だった量
    std::string err;                   // 失敗の理由（呼び出し側は全体の取得へ戻る）
};

// need の各ファイルを zip から取り出して stageDir/<path> へ書く（sha256・サイズを確かめてから）。
// 先に中央ディレクトリを読み、必要な範囲の合計を totalBytesOut へ返す機会は PlanDelta で与える。
struct DeltaPlan
{
    bool                          ok = false;
    std::string                   err;
    std::vector<updatedelta::ZipEntry> entries;   // need と同じ順
    uint64_t                      fetchBytes = 0; // 通信する見込み（圧縮後。まとめた範囲の合計）
};
DeltaPlan PlanDelta(const Remote& r, const std::vector<updatedelta::FileEntry>& need);
DeltaResult FetchDeltaFiles(const Remote& r, const DeltaPlan& plan, const std::vector<updatedelta::FileEntry>& need,
                            const std::filesystem::path& stageDir, const Options& opt);

} // namespace dx12e::updatefetch
