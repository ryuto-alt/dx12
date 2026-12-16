#include "editor/PlayKeepWorld.h"

#include "ecs/MetaFields.h"
#include "ecs/components/NameTag.h"
#include "editor/PlayEditSource.h"
#include "editor/UndoSystem.h"
#include "editor/undo/GuidIndex.h"

namespace dx12e::playkeep
{

namespace
{
entt::entity Find(entt::registry& reg, uint64_t guid)
{
    return guid == 0 ? entt::null : GuidIndex::Find(reg, guid);
}

// コマンドが教えてくれた前後を Recorder へ足す。
class RecordingSink final : public IPlayEditSink
{
public:
    explicit RecordingSink(Recorder& rec) : m_rec(rec) {}
    void OnMeta(u64 guid, const entt::meta_any& before, const entt::meta_any& after) override
    {
        if (guid == 0) return;
        for (const metafield::FieldDiff& d : metafield::DiffMeta(before, after))
        {
            m_rec.NoteEdit(guid, d.comp, d.field, d.before, d.after);
            ++m_count;
        }
    }
    void OnField(u64 guid, const char* comp, const std::string& field,
                 const std::string& beforeJson, const std::string& afterJson) override
    {
        if (guid == 0) return;
        const json b = json::parse(beforeJson, nullptr, false);
        const json a = json::parse(afterJson, nullptr, false);
        if (b.is_discarded() || a.is_discarded() || b == a) return;
        m_rec.NoteEdit(guid, comp, field, b, a);
        ++m_count;
    }
    size_t Count() const { return m_count; }
private:
    Recorder& m_rec;
    size_t m_count = 0;
};

void Walk(const IUndoCommand& cmd, RecordingSink& sink)
{
    if (const auto* src = dynamic_cast<const IPlayEditSource*>(&cmd)) src->DescribePlayEdit(sink);
    if (const auto* c = dynamic_cast<const CompositeCommand*>(&cmd))
    {
        for (const auto& ch : c->Children()) { if (ch) Walk(*ch, sink); }
    }
    else if (const auto* t = dynamic_cast<const TransactionEntry*>(&cmd))
    {
        for (const auto& ch : t->Children()) { if (ch) Walk(*ch, sink); }
    }
}

class ApplyCommand final : public IUndoCommand
{
public:
    ApplyCommand(entt::registry& reg, std::vector<Applied> applied) : m_reg(reg), m_applied(std::move(applied)) {}
    void Undo() override { RegistryWorld w(m_reg); playkeep::Undo(m_applied, w); }
    void Redo() override { RegistryWorld w(m_reg); playkeep::Redo(m_applied, w); }
    const char* GetName() const override { return "Play 中の変更を残す"; }
    u32 ChildCount() const override { return static_cast<u32>(m_applied.size()); }
private:
    entt::registry& m_reg;
    std::vector<Applied> m_applied;
};
} // namespace

bool RegistryWorld::EntityExists(uint64_t guid) { return Find(m_reg, guid) != entt::null; }

std::string RegistryWorld::EntityName(uint64_t guid)
{
    const entt::entity e = Find(m_reg, guid);
    if (e == entt::null) return {};
    const auto* n = m_reg.try_get<NameTag>(e);
    return n ? n->name : std::string("(名前なし)");
}

bool RegistryWorld::HasComp(uint64_t guid, const std::string& comp)
{
    return metafield::Has(m_reg, Find(m_reg, guid), comp);
}

std::vector<std::string> RegistryWorld::Fields(uint64_t guid, const std::string& comp)
{
    return metafield::Fields(m_reg, Find(m_reg, guid), comp);
}

bool RegistryWorld::Read(uint64_t guid, const std::string& comp, const std::string& field, json& out)
{
    return metafield::Read(m_reg, Find(m_reg, guid), comp, field, out);
}

bool RegistryWorld::Write(uint64_t guid, const std::string& comp, const std::string& field, const json& v)
{
    return metafield::Write(m_reg, Find(m_reg, guid), comp, field, v);
}

size_t ObserveCommand(const IUndoCommand& cmd, Recorder& rec)
{
    RecordingSink sink(rec);
    Walk(cmd, sink);
    return sink.Count();
}

std::unique_ptr<IUndoCommand> MakeApplyCommand(entt::registry& reg, std::vector<Applied> applied)
{
    return std::make_unique<ApplyCommand>(reg, std::move(applied));
}

size_t ApplyAndPush(entt::registry& reg, const std::vector<Candidate>& cands, UndoSystem* undo)
{
    RegistryWorld w(reg);
    std::vector<Applied> applied = Apply(cands, w);
    const size_t n = applied.size();
    if (n > 0 && undo) undo->PushCommand(MakeApplyCommand(reg, std::move(applied)));
    return n;
}

} // namespace dx12e::playkeep
