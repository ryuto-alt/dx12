#pragma once
// ツール窓（パーティクル / UI アニメ / スプライトシート）が共通で使う、保存・未保存確認・削除の部品。
//
// 窓ごとの違い（何をどう直列化するか・どう読み込むか）は呼び出し側のコールバックに任せ、
// 次の共通部分だけをここに持つ:
//   ・ファイル名の検証（ToolDocLogic.h。'/' '..' ドライブ指定 禁止文字を断る）
//   ・既存のファイルへ書くときの上書き確認（開いているファイル自身への保存は確認しない）
//   ・未保存の変更（dirty）の判定と、「新規」「読み込み」の前の確認
//   ・保存に失敗したときのトースト
//   ・削除の確認 → ごみ箱 → 結果を見てから通知
//
// 使い方: 窓の ImGui::Begin ... End の間で RenderModals() を毎フレーム呼ぶ（モーダルを描く）。
#include "editor/ToolDocLogic.h"

#include <functional>
#include <string>

namespace dx12e
{

class EditorContext;

class ToolDocSession
{
public:
    // idSuffix はポップアップ ID を窓ごとに分けるための識別子（"Vfx" など）。
    // label は通知に出す種類名（"パーティクル" など）。ext は ".json" のように '.' 付き。
    ToolDocSession(const char* idSuffix, const char* label, const char* ext)
        : m_id(idSuffix), m_label(label), m_ext(ext) {}

    // ---- 状態 ----
    const std::string& Path() const { return m_path; }
    bool HasPath() const { return !m_path.empty(); }
    // 新規作成・読み込み・保存の直後に呼ぶ。snapshot はその時点の中身を直列化した文字列。
    void Reset(const std::string& path, const std::string& snapshot)
    {
        m_path = path; m_baseline = snapshot; m_init = true; m_dirtyCache.Invalidate();
    }
    // Reset をまだ一度も呼んでいないか。窓を初めて描く前に、初期状態を基準にするために使う。
    bool Initialized() const { return m_init; }
    // 未保存か。窓の描画中に何度呼んでもよい（1 フレームに 1 回しか直列化しない）。snapshot は今の中身を直列化する関数。
    bool DirtyThisFrame(const std::function<std::string()>& snapshot);
    // 未保存か（キャッシュしない）。終了・プロジェクトの切り替えの確認など、窓が描かれていないときに 1 回だけ呼ぶ用。
    // まだ一度も基準を決めていない（窓を一度も描いていない）なら、触られていないので false。
    bool DirtyNow(const std::function<std::string()>& snapshot) const;
    // 確認モーダルに出す「どのファイルか」。開いているファイル名、無ければ「未保存の新規」。
    std::string FileLabel() const;
    // 開いているファイルを外す（削除した後など）。中身はそのまま。
    void ClearPath() { m_path.clear(); }

    // ---- 保存 ----
    // name … 名前欄の文字列。saveAs=false かつ開いているファイルがあるときは、そのファイルへ上書き保存する。
    // doSave(fullPath) が保存して成否を返す。成功したら onSaved(fullPath) を呼ぶ（一覧の更新など）。
    // 名前が使えなければトースト、既存のファイルがあれば確認モーダル（「上書き」で doSave）。
    void RequestSave(EditorContext& ctx, const std::string& dir, const std::string& name, bool saveAs,
                     std::function<bool(const std::string&)> doSave,
                     std::function<void(const std::string&)> onSaved);

    // ---- 未保存の確認 ----
    // dirty でなければ proceed をすぐ呼ぶ。dirty ならモーダルを出し、「破棄して続ける」で proceed を呼ぶ。
    void RequestDiscardThen(bool dirty, std::function<void()> proceed);

    // ---- 削除 ----
    // 確認モーダル → ごみ箱 → 成功なら onDeleted（トースト「ごみ箱へ移動しました」）、失敗ならエラーのトースト。
    void RequestDelete(const std::string& path, std::function<void()> onDeleted);

    // モーダルを描く。窓の Begin ... End の間で毎フレーム呼ぶ。
    void RenderModals(EditorContext& ctx);

    // 保存・削除の確認を待っている最中か（ほかの操作を受けない判断に使える）。
    bool Busy() const { return m_kind != Kind::None; }

private:
    enum class Kind { None, Overwrite, Discard, Delete };

    std::string m_id, m_label, m_ext;
    std::string m_path;
    std::string m_baseline;
    bool        m_init = false;
    tooldoc::DirtyCache m_dirtyCache;

    Kind       m_kind = Kind::None;
    bool        m_openRequested = false;
    std::string m_pendingPath;                       // 上書き先 / 削除対象
    std::function<bool(const std::string&)> m_doSave;
    std::function<void(const std::string&)> m_onSaved;
    std::function<void()>                    m_proceed;   // Discard 後の続き / 削除後の続き
    std::string m_error;                             // 削除の失敗理由（モーダルに出す）

    void SaveNow(EditorContext& ctx, const std::string& fullPath);
};

} // namespace dx12e
