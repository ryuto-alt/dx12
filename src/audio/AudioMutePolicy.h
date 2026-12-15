#pragma once
// ===========================================================================
// --background / --headless では音を出さない（純ロジック。tests/audio_mute_policy_test.cpp）
// ---------------------------------------------------------------------------
// AI（MCP）が人の PC でエンジンを起動する検証では、起動した瞬間から音が鳴ると人の作業を邪魔する。
// そこで --background または --headless のときは、オーディオの初期化直後（最初のフレームより前）にマスターを 0 にして固定する。
//   ・固定中は Lua の audio:setMasterVolume / setBusVolume("master") / Inspector のスライダーでも 0 より上げられない
//     （要求は無視してログへ 1 回だけ警告する。下げる・0 にするのは通る）。
//   ・音が要るとき（実際に聴いて確かめたいとき）は --audio を付ける。付ければ従来どおり鳴る。
//   ・配布ゲーム・普通のエディタ起動（どちらのフラグも無い）には影響しない。
// ===========================================================================

namespace dx12e::audiopolicy
{

// 起動引数から「最初から無音にするか」を決める。--audio が明示されていれば鳴らす。
inline bool StartupMuted(bool background, bool headless, bool explicitAudio)
{
    return (background || headless) && !explicitAudio;
}

// main.cpp が --audio を見て立てる（Application が初期化で読む）。
inline bool& ExplicitAudio()
{
    static bool v = false;
    return v;
}

// マスターの固定。AudioSystem が 1 つ持つ。
class MasterLock
{
public:
    void Lock()   { m_locked = true; }
    void Unlock() { m_locked = false; m_warned = false; }
    bool Locked() const { return m_locked; }

    // 要求された音量を、固定中は 0 に丸める。丸めた（= 上げようとして止めた）ときは rejected を true にする。
    float Apply(float requested, bool& rejected)
    {
        rejected = false;
        if (!m_locked || !(requested > 0.0f)) return requested;
        rejected = true;
        return 0.0f;
    }

    // 警告は最初の 1 回だけ出す（毎フレーム呼ばれても溢れさせない）。
    bool ShouldWarn()
    {
        if (m_warned) return false;
        m_warned = true;
        return true;
    }

private:
    bool m_locked = false;
    bool m_warned = false;
};

} // namespace dx12e::audiopolicy
