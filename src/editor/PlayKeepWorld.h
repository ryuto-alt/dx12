#pragma once

// Play 中の変更を残す（E1）: レジストリへの出入り口（IWorld の実体）・Undo コマンドの観測・確定の Undo。
// 純ロジックは editor/PlayKeepCore.h。ここは entt と Undo に触る部分だけ（tests/play_keep_test.cpp が直接叩く）。

#include <memory>
#include <vector>

#include <entt/entt.hpp>

#include "editor/PlayKeepCore.h"
#include "editor/UndoCore.h"

namespace dx12e::playkeep
{

class RegistryWorld final : public IWorld
{
public:
    explicit RegistryWorld(entt::registry& reg) : m_reg(reg) {}
    bool        EntityExists(uint64_t guid) override;
    std::string EntityName(uint64_t guid) override;
    bool        HasComp(uint64_t guid, const std::string& comp) override;
    std::vector<std::string> Fields(uint64_t guid, const std::string& comp) override;
    bool Read(uint64_t guid, const std::string& comp, const std::string& field, json& out) override;
    bool Write(uint64_t guid, const std::string& comp, const std::string& field, const json& v) override;
private:
    entt::registry& m_reg;
};

// 人の編集コマンド 1 件（Composite / Transaction は中を辿る）が動かした項目を rec へ足す。
// 戻り値は足した項目数。
size_t ObserveCommand(const IUndoCommand& cmd, Recorder& rec);

// 確定済みの書き込みを 1 回の Undo / Redo にまとめるコマンド（名前は「Play 中の変更を残す」）。
std::unique_ptr<IUndoCommand> MakeApplyCommand(entt::registry& reg, std::vector<Applied> applied);

// 候補（keep かつ skip なし）を reg へ書き、1 回の Undo にまとめて undo へ積む。書けた件数を返す。
// undo が nullptr なら積まない（MCP の dryRun などから）。
size_t ApplyAndPush(entt::registry& reg, const std::vector<Candidate>& cands, UndoSystem* undo);

} // namespace dx12e::playkeep
