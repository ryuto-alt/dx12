// R4: サブシステム入れ物の定義。SubsystemSet.h を include するのはこのファイルだけ。
//   - 不透明ポインタの deleter / 確保
//   - Application::Sub<StateType>() の明示的特殊化の定義（Subsystems.inc を展開。宣言は Application.h）
#include "core/sub/SubsystemSet.h"
#include "core/Application.h"

namespace dx12e
{
void SubsystemSetDeleter::operator()(SubsystemSet* p) const noexcept { delete p; }

std::unique_ptr<SubsystemSet, SubsystemSetDeleter> MakeSubsystemSet()
{
    return std::unique_ptr<SubsystemSet, SubsystemSetDeleter>(new SubsystemSet());
}

#define SUBSYSTEM(Name, StateType, Header) \
    template <> StateType& Application::Sub<StateType>() const noexcept { return m_sub->Name; }
#include "core/sub/Subsystems.inc"
#undef SUBSYSTEM
} // namespace dx12e
