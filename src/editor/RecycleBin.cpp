#include "editor/RecycleBin.h"

#include "core/SafeRemove.h"

#include <Windows.h>
#include <shellapi.h>

namespace dx12e
{

bool MoveToRecycleBin(const std::filesystem::path& path, std::string* why)
{
    auto fail = [&](const char* msg) { if (why) *why = msg; return false; };

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return fail("ファイルが見つかりません");
    // フォルダごと送るときも、ルート・ホームなど消してはいけない場所は断る（ごみ箱に入らない場合は完全削除になるため）
    if (std::filesystem::is_directory(path, ec) && !saferm::WhyUnsafe(path).empty())
        return fail("このフォルダは削除できません");

    // pFrom は二重 NUL 終端が要る（複数パスを NUL 区切りで並べる仕様のため）。
    std::wstring from = std::filesystem::absolute(path, ec).wstring();
    from.push_back(L'\0');
    from.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    // ALLOWUNDO = ごみ箱行き。NOCONFIRMATION は通常の「ごみ箱へ移動しますか」を出さない（エディタ側で確認済みのため）。
    // ただし NOCONFIRMATION だけだと、ごみ箱に入らないファイルが黙って完全削除になる。
    // WANTNUKEWARNING は「完全に削除されるとき」だけ OS が警告を出すようにする（NOCONFIRMATION を部分的に打ち消す）。
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_NOERRORUI | FOF_SILENT;

    const int rc = ::SHFileOperationW(&op);
    if (rc != 0) return fail("ごみ箱へ移動できませんでした（他のアプリが開いている可能性）");
    if (op.fAnyOperationsAborted) return fail("取り消されました（ごみ箱に入らないため完全削除が必要でした）");
    if (std::filesystem::exists(path, ec)) return fail("ごみ箱へ移動できませんでした");
    return true;
}

} // namespace dx12e
