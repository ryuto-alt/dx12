#include "CrashHandler.h"
#include "Version.h"
#include "playlog/PlayRecorder.h"

#include <Windows.h>
#include <DbgHelp.h>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <exception>

#pragma comment(lib, "dbghelp.lib")

namespace dx12e
{
namespace
{

// クラッシュ処理中は通常のヒープ/CRT/ロガーが壊れている可能性があるため、
// このファイル内では Win32 API と snprintf/fprintf だけで完結させる。

// ---- パンくず(直前の操作) ----
// クラッシュハンドラから読むので固定長・ヒープ非使用。書き手はほぼメインスレッドだが、
// 万一競合しても壊れるのは1行分の文字列だけ(ロックは取らない=クラッシュ経路を増やさない)。
constexpr int  kCrumbCount = 16;
constexpr int  kCrumbLen   = 192;
char           g_crumbs[kCrumbCount][kCrumbLen] = {};
volatile LONG  g_crumbSeq = 0;            // 累計書き込み数(次に書くスロット = seq % kCrumbCount)
ULONGLONG      g_startTick = GetTickCount64();

// ---- ログの尾（Logger §4.5: ファイルへは 1 秒ごとにしか書かないので、直近の数行をここで持つ）----
// Breadcrumb と同じ作り。ロックなし・ヒープなし・固定長。torn write（競合で 1 行が混ざる）は許容する。
constexpr int  kLogTailCount = 64;
constexpr int  kLogTailLen   = 224;
char           g_logTail[kLogTailCount][kLogTailLen] = {};
volatile LONG  g_logTailSeq = 0;

// 出力先（SetOutputDirectory が事前に組む。クラッシュ中は組み立てない）。空なら従来どおり CWD 相対。
constexpr size_t kPathCap = 1024;
wchar_t        g_logPathW[kPathCap] = {};   // <dir>\dx12_crash.log
wchar_t        g_dmpPathW[kPathCap] = {};   // <dir>\dx12_crash.dmp
char           g_dmpNameForLog[kPathCap] = "dx12_crash.dmp";   // レポートに書く名前（UTF-8）
char           g_engineLogNameForLog[kPathCap] = "dx12_engine.log";

const char* ExceptionName(DWORD code)
{
    switch (code)
    {
    case EXCEPTION_ACCESS_VIOLATION:         return "ACCESS_VIOLATION";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:    return "ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_DATATYPE_MISALIGNMENT:    return "DATATYPE_MISALIGNMENT";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:       return "FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_INVALID_OPERATION:    return "FLT_INVALID_OPERATION";
    case EXCEPTION_FLT_OVERFLOW:             return "FLT_OVERFLOW";
    case EXCEPTION_ILLEGAL_INSTRUCTION:      return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR:            return "IN_PAGE_ERROR";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:       return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_PRIV_INSTRUCTION:         return "PRIV_INSTRUCTION";
    case EXCEPTION_STACK_OVERFLOW:           return "STACK_OVERFLOW";
    case 0xE06D7363:                         return "CPP_EXCEPTION (未捕捉のC++例外)";
    case 0xE0000001:                         return "TERMINATE/ABORT (std::terminate・abort・純粋仮想呼び出し)";
    default:                                 return "UNKNOWN";
    }
}

// PC アドレス → "Module.exe!Function +0x12 (file.cpp:34)" 形式で out へ1行書く。
void WriteFrame(FILE* out, int index, DWORD64 pc)
{
    HANDLE proc = GetCurrentProcess();

    char modName[MAX_PATH] = "?";
    DWORD64 modBase = SymGetModuleBase64(proc, pc);
    if (modBase != 0)
    {
        char full[MAX_PATH] = {};
        if (GetModuleFileNameA(reinterpret_cast<HMODULE>(modBase), full, MAX_PATH))
        {
            const char* base = std::strrchr(full, '\\');
            std::snprintf(modName, sizeof(modName), "%s", base ? base + 1 : full);
        }
    }

    // シンボル名(PDB がある開発ビルドのみ解決される)
    unsigned char symBuf[sizeof(SYMBOL_INFO) + 256] = {};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(symBuf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen   = 255;
    DWORD64 symDisp = 0;
    const bool hasSym = SymFromAddr(proc, pc, &symDisp, sym) != FALSE;

    // ファイル:行(こちらも PDB 前提)
    IMAGEHLP_LINE64 line = {};
    line.SizeOfStruct = sizeof(line);
    DWORD lineDisp = 0;
    const bool hasLine = SymGetLineFromAddr64(proc, pc, &lineDisp, &line) != FALSE;

    if (hasSym && hasLine)
    {
        const char* file = std::strrchr(line.FileName, '\\');
        std::fprintf(out, "  #%02d %s!%s +0x%llx (%s:%lu)\n", index, modName, sym->Name,
                     static_cast<unsigned long long>(symDisp),
                     file ? file + 1 : line.FileName, line.LineNumber);
    }
    else if (hasSym)
    {
        std::fprintf(out, "  #%02d %s!%s +0x%llx\n", index, modName, sym->Name,
                     static_cast<unsigned long long>(symDisp));
    }
    else
    {
        // PDB 無し(配布版): モジュール+オフセットを残す。dx12_crash.dmp と PDB があれば後から解決できる。
        std::fprintf(out, "  #%02d %s +0x%llx (pc=0x%016llx)\n", index, modName,
                     static_cast<unsigned long long>(modBase ? pc - modBase : 0),
                     static_cast<unsigned long long>(pc));
    }
}

void WriteStackTrace(FILE* out, const CONTEXT* crashCtx)
{
    HANDLE proc = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(proc, nullptr, TRUE);

    CONTEXT ctx = *crashCtx;   // StackWalk64 が書き換えるためコピー
    STACKFRAME64 sf = {};
    sf.AddrPC.Offset    = ctx.Rip;  sf.AddrPC.Mode    = AddrModeFlat;
    sf.AddrFrame.Offset = ctx.Rbp;  sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Offset = ctx.Rsp;  sf.AddrStack.Mode = AddrModeFlat;

    for (int i = 0; i < 64; ++i)
    {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, GetCurrentThread(), &sf, &ctx,
                         nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
            break;
        if (sf.AddrPC.Offset == 0)
            break;
        WriteFrame(out, i, sf.AddrPC.Offset);
    }
}

// 直近のパンくずを新しい順に書く。1件も無ければ何も出さない。
void WriteBreadcrumbs(FILE* out)
{
    const LONG seq = g_crumbSeq;
    if (seq <= 0)
        return;

    std::fprintf(out, "\n--- 直前の操作(新しい順) ---\n");
    const int shown = (seq < kCrumbCount) ? static_cast<int>(seq) : kCrumbCount;
    for (int i = 0; i < shown; ++i)
    {
        const LONG idx = (seq - 1 - i) % kCrumbCount;
        std::fprintf(out, "  [-%d] %s\n", i, g_crumbs[idx]);
    }
}

void WriteLogTail(FILE* out)
{
    const LONG seq = g_logTailSeq;
    if (seq <= 0)
        return;

    std::fprintf(out, "\n--- 直近のログ(古い順。dx12_engine.log へまだ書き出されていない分を含む) ---\n");
    const int shown = (seq < kLogTailCount) ? static_cast<int>(seq) : kLogTailCount;
    for (int i = shown - 1; i >= 0; --i)
    {
        const LONG idx = (seq - 1 - i) % kLogTailCount;
        std::fprintf(out, "  %s\n", g_logTail[idx]);
    }
}

void WriteMiniDump(EXCEPTION_POINTERS* ep)
{
    HANDLE file = CreateFileW(g_dmpPathW[0] ? g_dmpPathW : L"dx12_crash.dmp", GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;

    MINIDUMP_EXCEPTION_INFORMATION mei = {};
    mei.ThreadId          = GetCurrentThreadId();
    mei.ExceptionPointers = ep;
    mei.ClientPointers    = FALSE;

    // MiniDumpWithDataSegs: グローバル変数も入る(既定 Normal + α程度のサイズ)。
    // ponytail: フルメモリダンプは巨大になるので撮らない。足りなければ WithFullMemory へ。
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                      MiniDumpWithDataSegs, ep ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(file);
}

// プレイ記録への crash 通知。__try はオブジェクトの巻き戻しを持つ関数には置けないので、専用の小さな関数にする。
void NotifyPlaylogCrash(const char* reportUtf8)
{
    __try
    {
        dx12e::playlog::NotifyCrash(reportUtf8);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* ep)
{
    // 再入ガード(レポート書き込み中に再クラッシュしたら何もせず死ぬ)
    static volatile LONG s_inCrash = 0;
    if (InterlockedExchange(&s_inCrash, 1) != 0)
        return EXCEPTION_EXECUTE_HANDLER;

    WriteMiniDump(ep);

    FILE* out = nullptr;
    if (_wfopen_s(&out, g_logPathW[0] ? g_logPathW : L"dx12_crash.log", L"w") == 0 && out)
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char exePath[MAX_PATH] = "?";
        GetModuleFileNameA(nullptr, exePath, MAX_PATH);

        std::fprintf(out, "=== Uno Engine クラッシュレポート ===\n");
        std::fprintf(out, "time    : %04u-%02u-%02u %02u:%02u:%02u\n",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::fprintf(out, "version : v%s\n", kEngineVersion);
        std::fprintf(out, "exe     : %s\n", exePath);
        std::fprintf(out, "thread  : %lu\n", GetCurrentThreadId());

        if (ep && ep->ExceptionRecord)
        {
            const auto* er = ep->ExceptionRecord;
            std::fprintf(out, "except  : 0x%08lX %s\n", er->ExceptionCode, ExceptionName(er->ExceptionCode));
            std::fprintf(out, "address : 0x%016llx\n",
                         reinterpret_cast<unsigned long long>(er->ExceptionAddress));
            if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
            {
                const char* op = er->ExceptionInformation[0] == 0 ? "読み取り"
                               : er->ExceptionInformation[0] == 1 ? "書き込み" : "実行(DEP)";
                std::fprintf(out, "detail  : アドレス 0x%016llx への%sで違反\n",
                             static_cast<unsigned long long>(er->ExceptionInformation[1]), op);
            }
        }

        WriteBreadcrumbs(out);
        WriteLogTail(out);

        std::fprintf(out, "\n--- スタックトレース(クラッシュスレッド) ---\n");
        if (ep && ep->ContextRecord)
            WriteStackTrace(out, ep->ContextRecord);

        std::fprintf(out, "\nミニダンプ: %s (Visual Studio で開くと該当行へ飛べる)\n", g_dmpNameForLog);
        std::fprintf(out, "直前の実行ログ: %s\n", g_engineLogNameForLog);
        std::fclose(out);
    }

    // プレイ記録（.uno/playlogs）へ crash を書いて閉じる。レポートを書き終えた後の最後の仕事＝ここで失敗してもレポートは残る。
    {
        char reportUtf8[kPathCap * 3] = {};
        WideCharToMultiByte(CP_UTF8, 0, g_logPathW[0] ? g_logPathW : L"dx12_crash.log", -1, reportUtf8, static_cast<int>(sizeof(reportUtf8)) - 1, nullptr, nullptr);
        NotifyPlaylogCrash(reportUtf8);
    }

    return EXCEPTION_EXECUTE_HANDLER;   // WER のダイアログは出さずプロセス終了
}

// std::terminate / abort / 純粋仮想呼び出しを「現在位置のコンテキスト付きSEH」に変換して
// 上のレポート経路へ流す(スタックトレースが取れる)。
void ReportHereAndDie()
{
    __try
    {
        RaiseException(0xE0000001, 0, 0, nullptr);
    }
    __except (OnUnhandledException(GetExceptionInformation()), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    TerminateProcess(GetCurrentProcess(), 3);
}

} // namespace

void CrashHandler::SetOutputDirectory(const wchar_t* dir)
{
    g_logPathW[0] = L'\0';
    g_dmpPathW[0] = L'\0';
    std::snprintf(g_dmpNameForLog, kPathCap, "dx12_crash.dmp");
    std::snprintf(g_engineLogNameForLog, kPathCap, "dx12_engine.log");
    if (dir == nullptr || dir[0] == L'\0')
        return;

    wchar_t base[kPathCap] = {};
    size_t n = std::wcslen(dir);
    if (n + 32 >= kPathCap)
        return;   // 長すぎる（来ない想定）。CWD のまま
    std::wmemcpy(base, dir, n);
    while (n > 0 && (base[n - 1] == L'\\' || base[n - 1] == L'/')) base[--n] = L'\0';

    std::swprintf(g_logPathW, kPathCap, L"%ls\\dx12_crash.log", base);
    std::swprintf(g_dmpPathW, kPathCap, L"%ls\\dx12_crash.dmp", base);

    // レポート内の案内（UTF-8）
    char u8[kPathCap] = {};
    if (WideCharToMultiByte(CP_UTF8, 0, base, -1, u8, static_cast<int>(sizeof(u8)) - 32, nullptr, nullptr) > 0)
    {
        std::snprintf(g_dmpNameForLog, kPathCap, "%s\\dx12_crash.dmp", u8);
        std::snprintf(g_engineLogNameForLog, kPathCap, "%s\\dx12_engine.log", u8);
    }
}

void CrashHandler::Breadcrumb(const char* text)
{
    if (text == nullptr)
        return;

    const LONG slot = (InterlockedIncrement(&g_crumbSeq) - 1) % kCrumbCount;
    const double sec = static_cast<double>(GetTickCount64() - g_startTick) / 1000.0;
    // 起動からの経過秒を頭に付ける(「固まった」報告でどこで止まったか分かる)
    std::snprintf(g_crumbs[slot], kCrumbLen, "+%.1fs %s", sec, text);
}

void CrashHandler::NoteLogLine(int level, const char* text, size_t len)
{
    if (text == nullptr)
        return;

    const LONG slot = (InterlockedIncrement(&g_logTailSeq) - 1) % kLogTailCount;
    const double sec = static_cast<double>(GetTickCount64() - g_startTick) / 1000.0;
    const char tag = level >= 5 ? 'C' : level == 4 ? 'E' : level == 3 ? 'W' : 'I';
    const int maxText = kLogTailLen - 24;
    const int n = static_cast<int>(len < static_cast<size_t>(maxText) ? len : static_cast<size_t>(maxText));
    std::snprintf(g_logTail[slot], kLogTailLen, "+%.2fs [%c] %.*s", sec, tag, n, text);
}

void CrashHandler::Install()
{
    SetUnhandledExceptionFilter(OnUnhandledException);
    std::set_terminate(ReportHereAndDie);
    _set_purecall_handler(ReportHereAndDie);
    std::signal(SIGABRT, [](int) { ReportHereAndDie(); });

    // スタックオーバーフロー時でもハンドラが動けるよう予備スタックを確保しておく。
    // ★これはスレッドごとの設定なので、ワーカーは自分で PrepareThread() を呼ぶこと。
    PrepareThread();
}

void CrashHandler::PrepareThread()
{
    ULONG reserve = 32 * 1024;
    SetThreadStackGuarantee(&reserve);
}

} // namespace dx12e
