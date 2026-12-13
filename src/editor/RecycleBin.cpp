#include "editor/RecycleBin.h"

#include "core/Logger.h"
#include "core/SafeRemove.h"

#include <Windows.h>
#include <ShObjIdl.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <imgui.h>

#ifndef FOFX_RECYCLEONDELETE
#define FOFX_RECYCLEONDELETE 0x00080000   // Windows 8 以降: ごみ箱へ送れないときは完全削除せず失敗にする
#endif
#ifndef FOFX_ADDUNDORECORD
#define FOFX_ADDUNDORECORD 0x20000000
#endif

namespace dx12e
{

namespace
{
// COM を初期化する（既に別のモデルで初期化済みなら、そのまま使う）。初期化したときだけ後始末する。
struct ComScope
{
    bool uninit = false;
    ComScope()
    {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        uninit = SUCCEEDED(hr);   // S_OK / S_FALSE は対で CoUninitialize が要る。RPC_E_CHANGED_MODE は要らない
    }
    ~ComScope() { if (uninit) ::CoUninitialize(); }
};

HWND DefaultOwner()
{
    // メイン窓（ImGui のメインビューポート）。ImGui が無ければ null（オーナー無し）。
    if (ImGui::GetCurrentContext() == nullptr) return nullptr;
    return static_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw);
}
} // namespace

bool MoveToRecycleBin(const std::filesystem::path& path, std::string* why, void* ownerHwnd)
{
    auto fail = [&](const char* msg) { if (why) *why = msg; return false; };

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return fail("ファイルが見つかりません");
    // フォルダごと送るときも、ルート・ホームなど消してはいけない場所は断る
    if (std::filesystem::is_directory(path, ec) && !saferm::WhyUnsafe(path).empty())
        return fail("このフォルダは削除できません");

    const std::filesystem::path abs = std::filesystem::absolute(path, ec);
    constexpr const char* kNoBin = "ごみ箱へ移動できませんでした（ごみ箱が無効なドライブなど）";

    ComScope com;
    Microsoft::WRL::ComPtr<IFileOperation> op;
    if (FAILED(::CoCreateInstance(__uuidof(FileOperation), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))))
        return fail(kNoBin);

    // FOFX_RECYCLEONDELETE: ごみ箱に入らないときは完全に削除せず失敗にする。
    // NOCONFIRMATION / NOERRORUI / SILENT: 確認はエディタ側で済んでいる。
    // WANTNUKEWARNING: 万一完全削除になる経路でも、OS が警告を出す（黙って消さない）。
    const DWORD flags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_WANTNUKEWARNING
                      | FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD;
    if (FAILED(op->SetOperationFlags(flags))) return fail(kNoBin);
    HWND owner = ownerHwnd ? static_cast<HWND>(ownerHwnd) : DefaultOwner();
    if (owner) op->SetOwnerWindow(owner);

    Microsoft::WRL::ComPtr<IShellItem> item;
    if (FAILED(::SHCreateItemFromParsingName(abs.c_str(), nullptr, IID_PPV_ARGS(&item))))
        return fail("ごみ箱へ移動できませんでした");
    if (FAILED(op->DeleteItem(item.Get(), nullptr))) return fail(kNoBin);

    const HRESULT hr = op->PerformOperations();
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    if (FAILED(hr))
    {
        Logger::Warn("ごみ箱へ移動できませんでした: {} (HRESULT 0x{:08X})", abs.string(), static_cast<unsigned>(hr));
        return fail(kNoBin);
    }
    if (aborted) return fail(kNoBin);
    if (std::filesystem::exists(path, ec)) return fail("ごみ箱へ移動できませんでした");
    return true;
}

} // namespace dx12e
