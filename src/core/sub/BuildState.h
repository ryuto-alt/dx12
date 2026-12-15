#pragma once
// ===========================================================================
// BuildState（R4 段 4a）: ゲームビルドの裏ジョブ。旧 Application::m_buildJob（対応表は docs/REFACTOR_MAP.md の R4 段 4）。
//   使う側はこのヘッダ（と、中身を読むなら core/BuildJob.h）を include して `Sub<BuildState>()` を呼ぶ。
//   ★ワーカースレッドを持つ（BuildJob::worker）。Application::JoinBuildJob()（Shutdown の表 #3）が元の位置で cancelRequested を立てて join する。
//     BuildJob は shared_ptr の中（不完全型のまま持てる）。作る・読む TU は ApplicationBuild.cpp ほか BuildJob.h を include している所。
// ===========================================================================
#include <memory>

namespace dx12e
{
struct BuildJob;   // core/BuildJob.h

struct BuildState
{
    std::shared_ptr<BuildJob> buildJob;
};
}
