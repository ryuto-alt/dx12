#pragma once
// 読み込みの内訳（プロジェクト / シーンを開くときに、どの段で何秒かかったか）。
// 各段で ScopedLoadTimer を置くだけ。複数スレッドから足してよい（atomic）。
// ApplicationProject のロード完了で Logger へ 1 行出して 0 に戻す。
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace dx12e::loadprof
{

enum class Slot : uint32_t
{
    AssimpRead,     // Assimp の ReadFile（解析 + 後処理）
    MeshOptimize,   // Mesh::Initialize の頂点の融合・キャッシュ最適化
    MeshLod,        // LOD の簡略化
    MeshUpload,     // 頂点 / インデックスバッファの作成
    TexHash,        // テクスチャの中身のハッシュ（BC キャッシュのキー）
    TexCacheRead,   // BC キャッシュ（.texcache）の読み込み
    TexDecode,      // キャッシュに無い / DDS: デコード・ミップ・BC 圧縮
    TexAnalyze,     // 透明の有無・G/B 平均
    TexUpload,      // GPU リソースの作成と転送
    TexFileRead,    // テクスチャのファイルをメモリへ読む（VFS）
    ModelTotal,     // ModelLoader::LoadFromFile 全体（上の assimp / mesh* / tex* を含む）
    // ---- 段 0（シーン切替の計測。SceneSwitchProfile.h）で足した段。ScopedTrackedTimer で測る＝計測中（Tracking）だけ数える ----
    SceneLoad,      // SceneSerializer::Load 全体（読み・パース・エンティティ生成・モデル）
    LuaDestroy,     // DestroyAllScripts（旧シーンの OnDestroy）
    PhysicsRebuild, // 物理の UnregisterAll + Shutdown + Initialize
    LuaRebuild,     // ScriptEngine の Shutdown + Initialize + WireScriptCallbacks（Lua VM の作り直し）
    LuaBeginPlay,   // ScriptEngine::BeginPlay
    LuaOnStart,     // LoadGameScript(OnStart 込み)。Lua の compile / 実行を含む
    LuaOnPlayStart, // OnPlayStart
    LuaScriptLoad,  // Lua スクリプト 1 本の safe_script（compile + トップレベル実行）。LuaOnStart などの内数
    LuaCompile,     // 上の compile だけ（計測中は別に luaL_loadbuffer を 1 回余分に走らせて測る）。LuaScriptLoad の内数
    PhysicsRegister,// 新シーンの RigidBody / CharacterController の登録
    IblBake,        // 環境マップ / IBL の再ベイク（WaitIdle 込み）
    PsoPrewarm,     // PsoPrewarmTick（PSO の事前生成）
    EpicCsm,        // UpdateEpicCsm
    PsoRebuild,     // shadingRevision 変更に伴うフォワード系 PSO の作り直し
    StagedPrewarm,  // 段階ロード中の WarmSceneAssetRef（参照アセットの先読み）
    Count
};

inline const char* SlotName(Slot s)
{
    static const char* kNames[] = { "assimp", "meshOpt", "meshLod", "meshUpload",
                                    "texHash", "texCache", "texDecode", "texAnalyze", "texUpload",
                                    "texRead", "modelTotal",
                                    "sceneLoad", "luaDestroy", "physicsRebuild", "luaRebuild", "luaBeginPlay",
                                    "luaOnStart", "luaOnPlayStart", "luaScriptLoad", "luaCompile", "physicsRegister",
                                    "iblBake", "psoPrewarm", "epicCsm", "psoRebuild", "stagedPrewarm" };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<size_t>(Slot::Count), "SlotName の表と Slot の数が合わない");
    return kNames[static_cast<uint32_t>(s)];
}

// ---- 計測中（シーン切替の窓の間）だけ立つ。立っている間は CPU 時間と呼び出し回数も数える ----
inline std::atomic<bool>& Tracking()
{
    static std::atomic<bool> t{false};
    return t;
}
// 呼び出したスレッドの CPU 時間(ms)を返す関数。SceneSwitchProfile 側が QueryThreadCycleTime で差し込む（未設定は 0 を返す）。
using CpuMsFn = double (*)();
inline CpuMsFn& CpuClock()
{
    static CpuMsFn f = nullptr;
    return f;
}
inline double ThreadCpuMsNow()
{
    const CpuMsFn f = CpuClock();
    return f ? f() : 0.0;
}

inline std::atomic<int64_t>& Counter(Slot s)
{
    static std::atomic<int64_t> counters[static_cast<uint32_t>(Slot::Count)] = {};
    return counters[static_cast<uint32_t>(s)];
}

inline void Add(Slot s, std::chrono::steady_clock::duration d)
{
    Counter(s).fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(d).count(),
                         std::memory_order_relaxed);
}

// CPU 時間(µs)と呼び出し回数。Tracking 中のスコープだけが足す。リセットしない（窓の前後の差分を取る）。
inline std::atomic<int64_t>& CpuCounter(Slot s)
{
    static std::atomic<int64_t> counters[static_cast<uint32_t>(Slot::Count)] = {};
    return counters[static_cast<uint32_t>(s)];
}
inline std::atomic<int64_t>& CallCounter(Slot s)
{
    static std::atomic<int64_t> counters[static_cast<uint32_t>(Slot::Count)] = {};
    return counters[static_cast<uint32_t>(s)];
}
// 値を読むだけ（TakeSummary と違い 0 に戻さない。壁時計は TakeSummary が 0 に戻すので、窓の中で呼ばれたら差分は負になりうる＝呼び側が 0 に丸める）
inline int64_t PeekWallUs(Slot s) { return Counter(s).load(std::memory_order_relaxed); }
inline int64_t PeekCpuUs(Slot s)  { return CpuCounter(s).load(std::memory_order_relaxed); }
inline int64_t PeekCalls(Slot s)  { return CallCounter(s).load(std::memory_order_relaxed); }

// "assimp 4.12s / meshOpt 1.20s / ..." の形で返して 0 に戻す。0 の段は出さない。
inline std::string TakeSummary()
{
    std::string out;
    for (uint32_t i = 0; i < static_cast<uint32_t>(Slot::Count); ++i)
    {
        const int64_t us = Counter(static_cast<Slot>(i)).exchange(0, std::memory_order_relaxed);
        if (us <= 0) continue;
        char buf[64];
        snprintf(buf, sizeof(buf), "%s%s %.2fs", out.empty() ? "" : " / ",
                 SlotName(static_cast<Slot>(i)), static_cast<double>(us) / 1.0e6);
        out += buf;
    }
    return out;
}

class ScopedLoadTimer
{
public:
    explicit ScopedLoadTimer(Slot s)
        : m_slot(s), m_t0(std::chrono::steady_clock::now()),
          m_cpu0(Tracking().load(std::memory_order_relaxed) ? ThreadCpuMsNow() : -1.0) {}
    ~ScopedLoadTimer()
    {
        Add(m_slot, std::chrono::steady_clock::now() - m_t0);
        if (m_cpu0 >= 0.0)
        {
            const double cpuMs = ThreadCpuMsNow() - m_cpu0;
            CpuCounter(m_slot).fetch_add(static_cast<int64_t>(cpuMs * 1000.0), std::memory_order_relaxed);
            CallCounter(m_slot).fetch_add(1, std::memory_order_relaxed);
        }
    }
    ScopedLoadTimer(const ScopedLoadTimer&) = delete;
    ScopedLoadTimer& operator=(const ScopedLoadTimer&) = delete;

private:
    Slot                                  m_slot;
    std::chrono::steady_clock::time_point m_t0;
    double                                m_cpu0;   // 計測中でなければ負（CPU 時間は数えない）
};

// 計測中（Tracking）だけ数えるタイマー。普段は atomic の読み取り 1 回で何もしない（毎フレーム通る所にも置ける）。
// TakeSummary の起動時の 1 行には混ざらない（Tracking 外では足さないため）。
class ScopedTrackedTimer
{
public:
    explicit ScopedTrackedTimer(Slot s) : m_slot(s)
    {
        if (!Tracking().load(std::memory_order_relaxed)) return;
        m_on = true;
        m_t0 = std::chrono::steady_clock::now();
        m_cpu0 = ThreadCpuMsNow();
    }
    ~ScopedTrackedTimer()
    {
        if (!m_on) return;
        Add(m_slot, std::chrono::steady_clock::now() - m_t0);
        CpuCounter(m_slot).fetch_add(static_cast<int64_t>((ThreadCpuMsNow() - m_cpu0) * 1000.0), std::memory_order_relaxed);
        CallCounter(m_slot).fetch_add(1, std::memory_order_relaxed);
    }
    ScopedTrackedTimer(const ScopedTrackedTimer&) = delete;
    ScopedTrackedTimer& operator=(const ScopedTrackedTimer&) = delete;

private:
    Slot                                  m_slot;
    bool                                  m_on = false;
    std::chrono::steady_clock::time_point m_t0{};
    double                                m_cpu0 = 0.0;
};

} // namespace dx12e::loadprof
