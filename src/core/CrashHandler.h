#pragma once

#include <cstddef>

namespace dx12e
{

// 予期しないクラッシュ(アクセス違反等のSEH例外 / std::terminate / abort / 純粋仮想呼び出し)を
// 捕まえて、CWD(= dx12_engine.log と同じ場所)へ以下を書き出す:
//   - dx12_crash.log : 人が読めるレポート(例外コード/アドレス/全スレッドではなく当該スレッドの
//                      スタックトレース。PDB があれば関数名+行番号、無ければ モジュール+オフセット)
//   - dx12_crash.dmp : ミニダンプ(Visual Studio / WinDbg で開いて事後解析できる)
// 直前の実行ログは dx12_engine.log に残る（警告以上は即時、それ以外は 1 秒ごとに書き出す。直近の尾は dx12_crash.log の「直近のログ」節）。
class CrashHandler
{
public:
    // WinMain の先頭で1回呼ぶ(Logger より前でよい。ハンドラはログシステムに依存しない)。
    static void Install();

    // dx12_crash.log / dx12_crash.dmp の出力先フォルダを固定する（既定は CWD）。配布ゲームは書き込める
    // %LOCALAPPDATA%\<ゲーム名>\logs へ出す（core/LogLocation.h）。dir は作成済みであること（クラッシュ中はヒープも
    // フォルダ作成も使えないので、ここで先に作っておく）。空 / nullptr で CWD に戻す。Install の前でも後でもよい。
    static void SetOutputDirectory(const wchar_t* dir);

    // ★ワーカースレッドの先頭で呼ぶ。
    //   SetUnhandledExceptionFilter はプロセス全体に効くが、
    //   **SetThreadStackGuarantee はスレッドごと**。Install() はメインスレッドでしか
    //   走らないので、これを呼ばないワーカーでスタックオーバーフローすると
    //   ハンドラを動かす余地が無く、**ログもダンプも残らずに落ちる**。
    //   実際に到達しうる: MaterialLibraryPanel はネットワークから取った JSON を
    //   ワーカーで再帰パースしている（nlohmann のパーサは再帰）。
    static void PrepareThread();

    // 「落ちる直前に何をしていたか」を残す。dx12_crash.log に新しい順で最大 16 件出る。
    // スタックトレースだけでは分からない“操作の文脈”(どのパネルのどの手順か)を補う。
    // クラッシュ処理中はヒープを触れないので、固定長リングへ strncpy するだけの実装。
    // 呼び出しコストはほぼゼロなので、時間のかかる処理の前に気軽に置いてよい。
    static void Breadcrumb(const char* text);

    // 直近のログ（Info 以上）の尾。Logger のリングバッファ用 sink が 1 行ごとに呼ぶ。
    // ★ロックを取らない固定長リング（Breadcrumb と同じ作り）。ログの本体は 1 秒ごとにしか書き出さない（Logger §4.5）ので、
    //   クラッシュの直前の数百 ms ぶんは dx12_engine.log に無い。その分をここで持ち、クラッシュレポートに書く。
    //   クラッシュハンドラは spdlog を flush しない（ログのロックを持ったまま落ちていると、flush でデッドロックする）。
    //   level は spdlog のレベル値（2=info 3=warn 4=err 5=critical）。長い行は切り詰める。
    static void NoteLogLine(int level, const char* text, size_t len);
};

} // namespace dx12e
