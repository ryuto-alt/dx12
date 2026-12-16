#pragma once

#include <string>

namespace dx12e
{
// GitHub リリースによる自動アップデート（配布版のエディタ向け）。
//
// 仕組み:
//   1. 起動の最初に StartBackgroundCheck() を呼ぶ。別スレッドが GitHub の releases/latest を WinHTTP で取得する
//      （遅い回線でもエディタの初期化を止めない）。
//   2. エディタの初期化が終わったら PresentOfferIfReady()。確認が済んでいて、タグ（vX.Y.Z）が現行 kEngineVersion より
//      新しければ、更新するか確認ダイアログを出す。まだ確認中なら何もせず、あとで終わったときに
//      TakeNotice() がトーストの文言（「新しい版が公開されています」）を返す。
//   3. 同意したらリリースの .zip アセットを %TEMP% にダウンロード。受信サイズ（Content-Length）と、
//      リリースに <zip>.sha256 / SHA256SUMS があれば SHA-256 を照合してから展開する（無ければ警告して続ける）。
//   4. 置き換わるファイルを <インストール先>\.update_backup\<旧版>\ へ退避してから、本体終了を待って新ファイルを上書きし
//      再起動する更新バッチを起動し、true を返す。上書きに失敗（robocopy 8 以上）したらバッチが退避から戻し、
//      次回起動時に TakeNotice() が「更新に失敗したため元の版に戻しました」を返す。新版で消えたファイルは
//      旧版の manifest（.update_manifest.txt）との差分だけを消す（ユーザーが置いたファイルは消さない）。
//
// 配布レイアウト（exe 隣に assets/ がある）でのみ動作する。開発ビルドでは何もしない。
// ネットワーク失敗・リリース無し・タイムアウト時は静かに通常起動を続ける。
class Updater
{
public:
    // 起動の最初（Application より前）に 1 回。別スレッドで更新確認を始める。すぐ戻る。
    // 前回の更新の結果ファイルもここで読み、失敗していたら TakeNotice() に積む。
    static void StartBackgroundCheck();

    // 新しい版が見つかっていて、利用者が「今すぐ更新」を選び、更新バッチを起動したら true（呼び出し側は即終了する）。
    // 確認がまだ終わっていない / 新しい版が無い / 後で・飛ばす を選んだ ときは false。メインスレッドから呼ぶ。
    static bool PresentOfferIfReady();

    // 利用者へ知らせる文言（トースト）を 1 件取り出す。無ければ false。毎フレーム呼んでよい（軽い）。
    //   ・前回の更新に失敗して元の版に戻したとき（isWarning = true）
    //   ・確認が遅れて終わり、新しい版が見つかったとき（isWarning = false）
    static bool TakeNotice(std::string& message, bool& isWarning);

    // StartBackgroundCheck / 更新は Logger 起動前に走るため、その間の "Updater:" ログは内部に保留している。
    // Logger::Init の直後に 1 度呼ぶと保留分をログへ書き出し、以後は直接ログに書く。
    static void FlushPendingLog();

    // 更新の適用中（update_applying.txt があって 5 分以内）なら true。5 分より古い目印は消して false。
    // true のとき呼び出し側は、案内を出して起動せずに終わる（適用中に起動し直すと、つかまれたファイルで更新が失敗するため）。
    static bool IsApplyingUpdate();

    // 新しい版が見つかっていて、まだ案内していない（PresentOfferIfReady を呼べば窓が出る）なら true。軽い。
    // 確認が初期化より後に終わったときに、エディタが「作業の邪魔にならない時」を見計らって案内し直すために使う。
    static bool OfferPending();

    // 終了処理の最初に呼ぶ（Logger::Shutdown の前）。更新確認スレッドへ停止を知らせ、ログを出さないようにして、最大 2 秒待つ。
    // 待ちきれなければ切り離す（通信中でもプロセスの終了は止めない）。何度呼んでもよい。
    static void Shutdown();

    // 直前の起動で更新が成功し、いま新しい版で動いているなら、その版（"3.8.1"）。そうでなければ空。
    // StartBackgroundCheck の後に読める（前回の結果ファイルをそこで読む）。スプラッシュの「vX.Y.Z に更新しました」と、起動後の通知に使う。
    static std::string JustUpdatedVersion();

    // 更新ファイルの取得だけを窓なしで通す検証入口（--update-fetch-test）。結果は <stageDir>.result.json。0 = 成功。
    static int RunFetchTest(const std::wstring& zipUrl, const std::wstring& installDir, const std::wstring& stageDir,
                            int connections, bool allowDelta);

    // 更新の流れの見本（--demo-update[=error]）。本物の案内窓で 案内 → ダウンロード → 展開 → 適用 を
    // 模擬的に動かすだけで、ネットワークにもファイルにも一切触れない。fail=true なら途中で失敗させて
    // 「もう一度 / このまま起動」も見せる。「今すぐ更新」で最後まで進んだら true（呼び出し側が更新内容の画面を出す）。
    static bool RunDemo(bool fail);
};
} // namespace dx12e
