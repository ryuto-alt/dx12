#pragma once
#include <filesystem>
#include <string>

namespace dx12e
{

// ファイル / フォルダをごみ箱へ送る（完全削除しない）。アセットブラウザと各ツール窓が共通で使う。
//
// IFileOperation + FOFX_RECYCLEONDELETE（Windows 8 以降）で送る。ごみ箱に入らない場所
// （ネットワークドライブ・ごみ箱が無効なドライブなど）では、完全に削除せず失敗を返す。
// 呼び出し側は戻り値を見てから「削除しました」か失敗を知らせること。
//   why         … 失敗の理由（標準語。null 可）
//   ownerHwnd   … OS の窓の親にするウィンドウ（HWND）。null ならメイン窓（ImGui のメインビューポート）
bool MoveToRecycleBin(const std::filesystem::path& path, std::string* why = nullptr, void* ownerHwnd = nullptr);

} // namespace dx12e
