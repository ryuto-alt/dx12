#include "Logger.h"
#include "core/CrashHandler.h"
#include "core/CrashReport.h"
#include "core/ErrorLog.h"
#include "core/LogLocation.h"

#include <Windows.h>   // GetEnvironmentVariableA（DX12E_LOG_DEBUG）

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/base_sink.h>
#include <atomic>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

namespace dx12e
{
namespace
{
// ---- エディタコンソール / MCP log_read 用のインメモリ リングバッファ ----
// どのスレッドからのログも受ける（Git/Updater 等のワーカー含む）ため LogRing 内部の mutex で保護。
constexpr size_t kBufCap = 4096;

LogRing& Ring()
{
    static LogRing r(kBufCap);
    return r;
}

std::atomic<uint64_t> g_frame{0};
std::atomic<bool>     g_playing{false};

// 1 件をリングへ積み、エラー集約へ流す。
void Record(LogEntry e)
{
    const LogEntry pushed = Ring().Push(std::move(e));
    ErrorLog::Global().Observe(pushed);
}

class RingBufferSink : public spdlog::sinks::base_sink<std::mutex>
{
protected:
    void sink_it_(const spdlog::details::log_msg& msg) override
    {
        LogEntry e;
        e.level   = static_cast<int>(msg.level);
        e.epochMs = std::chrono::duration_cast<std::chrono::milliseconds>(msg.time.time_since_epoch()).count();
        const std::string full(msg.payload.data(), msg.payload.size());
        if (msg.level >= spdlog::level::info) CrashHandler::NoteLogLine(e.level, full.data(), full.size());   // クラッシュ時の尾（lock-free）
        e.category = ClassifyLogCategory(e.level, full);
        SplitLuaStack(full, e.text, e.stack);
        e.frame   = g_frame.load(std::memory_order_relaxed);
        e.playing = g_playing.load(std::memory_order_relaxed);
        Record(std::move(e));
    }
    void flush_() override {}
};

// ログファイルを fs::path（wide）で開く sink。spdlog の basic_file_sink は narrow(ANSI) のファイル名しか取れず、
// ANSI コードページで表せない文字（韓国語の題名など）を含むフォルダだと開けない。ここは wide で開く。
// 既存の basic_file_sink と同じく、開くときに内容を捨てる（上書き）。
class WidePathFileSink : public spdlog::sinks::base_sink<std::mutex>
{
public:
    explicit WidePathFileSink(const std::filesystem::path& path) : m_out(path, std::ios::binary | std::ios::trunc) {}
    bool IsOpen() const { return m_out.is_open(); }
protected:
    void sink_it_(const spdlog::details::log_msg& msg) override
    {
        spdlog::memory_buf_t formatted;
        formatter_->format(msg, formatted);
        m_out.write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
    }
    void flush_() override { m_out.flush(); }
private:
    std::ofstream m_out;
};
} // namespace

std::shared_ptr<spdlog::logger> Logger::s_logger = nullptr;

void Logger::Init()
{
    // ★前回クラッシュしていたら、dx12_engine.log を truncate する前に報告として保管する（M9）。
    //   （クラッシュ経路には手を入れず、次回起動時に拾う方式。crash_report / doctor が読む）
    std::string crashId;
    const std::filesystem::path& logDir = loglocation::CurrentDir();   // 空 = CWD（エディタ）。配布ゲームは %LOCALAPPDATA%\<ゲーム名>\logs
    try { CrashReport::CaptureIfPresent(logDir.empty() ? std::filesystem::current_path() : logDir, CrashReport::DefaultRoot(), &crashId); }
    catch (...) {}

    // §4.5: コンソールとファイルには Info 以上だけを書く（読み込み 1 件ごとの Debug はリングバッファにだけ入る）。
    //   DX12E_LOG_DEBUG=1 なら従来どおり Debug も書く。
    const auto fileLevel = [] {
        char buf[8] = {};
        const DWORD n = GetEnvironmentVariableA("DX12E_LOG_DEBUG", buf, sizeof(buf));
        return (n > 0 && n < sizeof(buf) && buf[0] != '0') ? spdlog::level::debug : spdlog::level::info;
    }();

    std::vector<spdlog::sink_ptr> sinks;
    {
        auto console = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
        console->set_level(fileLevel);
        sinks.push_back(console);
    }
    // GUI アプリはコンソールが無いので、ログをファイルにも残す（CWD 直下に上書き作成）。
    // 例: build/release から起動すると build/release/dx12_engine.log に出る。
    try {
        auto fileSink = std::make_shared<WidePathFileSink>(loglocation::Resolve("dx12_engine.log"));
        if (fileSink->IsOpen())
        {
            fileSink->set_level(fileLevel);
            sinks.push_back(fileSink);   // 開けなければコンソールのみで続行
        }
    } catch (...) { /* ファイルを開けなくてもコンソールのみで続行 */ }

    // エディタのコンソールパネル / log_read 用（インメモリ・直近 kBufCap 件）
    sinks.push_back(std::make_shared<RingBufferSink>());

    s_logger = std::make_shared<spdlog::logger>("DX12Engine", sinks.begin(), sinks.end());
    spdlog::set_pattern("[%H:%M:%S.%e] [%^%l%$] %v");
    s_logger->set_level(spdlog::level::debug);
    // §4.5: 以前は全レベルで同期フラッシュ（Info のたびにファイルへ書き出し）していた。警告以上だけ即時にし、
    //   残りは 1 秒ごとに裏のスレッドが書き出す。クラッシュ時の直近ログは CrashHandler の lock-free な尾（NoteLogLine）が持つ。
    s_logger->flush_on(spdlog::level::warn);
    spdlog::register_logger(s_logger);
    spdlog::flush_every(std::chrono::seconds(1));

    s_logger->info("Logger initialized");
    if (!crashId.empty())
        s_logger->warn("前回の実行はクラッシュで終了していました（報告 {}。MCP の crash_report / dx12_doctor で読めます）", crashId);
}

uint64_t Logger::ReadBuffered(uint64_t sinceId, std::vector<LogEntry>& out)
{
    return Ring().ReadLegacy(sinceId, out);
}

void Logger::SetFrame(uint64_t frame, bool playing)
{
    g_frame.store(frame, std::memory_order_relaxed);
    g_playing.store(playing, std::memory_order_relaxed);
}

LogQueryResult Logger::ReadStructured(const LogFilter& f)
{
    return Ring().Query(f);
}

uint64_t Logger::PushAux(int level, const std::string& category, const std::string& msg)
{
    LogEntry e;
    e.level    = level;
    e.category = category;
    e.text     = msg;
    e.aux      = true;
    e.frame    = g_frame.load(std::memory_order_relaxed);
    e.playing  = g_playing.load(std::memory_order_relaxed);
    const LogEntry pushed = Ring().Push(std::move(e));
    ErrorLog::Global().Observe(pushed);
    return pushed.id;
}

uint64_t Logger::LatestSeq()    { return Ring().LatestSeq(); }
uint64_t Logger::SessionId()    { return Ring().SessionId(); }
size_t   Logger::RingCapacity() { return Ring().Capacity(); }

void Logger::Shutdown()
{
    if (s_logger)
    {
        s_logger->info("Logger shutting down");
        s_logger->flush();   // flush_every に任せていた分を落とす前に書き出す
        spdlog::drop("DX12Engine");
        s_logger.reset();
    }
}

} // namespace dx12e
