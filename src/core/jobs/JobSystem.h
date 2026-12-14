#pragma once
// ===========================================================================
// JobSystem — 読み込み用の汎用ジョブ（設計書 §4.1。SCENE_LOAD_UNOPAK_DESIGN.md）
//
//   ・優先度 3 段: Critical（いま待っている読み込み）/ Normal / Background（先読み・PSO など）。
//   ・Submit(fn, prio) -> JobHandle<T>。メインスレッドは IsDone() でポーリングし、ブロックしない（Wait() は例外）。
//   ・ジョブの例外は JobHandle に入れる（ワーカーの外へは投げない）。Get() / Rethrow() でメインが受け取る。
//   ・Then(fn)  … 前のジョブが終わったら fn(結果) をプールで走らせる（前が失敗 / 取り消しなら fn は走らず、その状態が伝わる）。
//   ・WhenAll   … 全部が終わったら完了する JobHandle<void>（1 つでも失敗していれば最初の例外を持つ）。
//   ・Cancel()  … まだ着手していないジョブは走らせず「取り消し済み」で完了する。走り始めたものは止めない（協調式）。
//   ・Background は、ユーザーが操作中（直近の入力が kUserActiveWindowSec 以内）なら同時に 1 本まで。離席中は全ワーカー。
//   ・終了時（デストラクタ / Shutdown）: 未着手のジョブは取り消し、走行中のジョブを join する。
//
// ★ワーカーのジョブは GPU / D3D12 / ImGui / ResourceManager のキャッシュに触らない（メインスレッド専用）。
//   ここは Logger にも依存しない（スタンドアロンの単体テスト tests/jobs_test.cpp が直接コンパイルする）。
// ===========================================================================
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace dx12e::jobs
{

enum class Priority : uint8_t
{
    Critical   = 0,   // いま待っている読み込み。常に最優先
    Normal     = 1,
    Background = 2,   // 先読み・PSO。ユーザーが操作中は同時 1 本まで
};

enum class JobStatus : uint8_t { Pending, Running, Done, Failed, Cancelled };

class JobSystem;

namespace detail
{
struct Empty {};

// 型に依らない共有状態。完了通知と継続（Then / WhenAll）を持つ。
struct StateBase
{
    std::atomic<JobStatus> status{JobStatus::Pending};
    std::atomic<bool>      cancelRequested{false};
    std::exception_ptr     error;                     // status == Failed のときだけ有効（完了後は不変）
    std::mutex             m;
    std::condition_variable cv;
    std::vector<std::function<void()>> continuations; // 完了時に 1 回だけ呼ぶ（m の外で）

    bool Finished() const
    {
        const JobStatus s = status.load(std::memory_order_acquire);
        return s == JobStatus::Done || s == JobStatus::Failed || s == JobStatus::Cancelled;
    }

    // 完了を確定させる。継続を m の外で呼ぶ。
    void Complete(JobStatus st, std::exception_ptr err = nullptr)
    {
        std::vector<std::function<void()>> conts;
        {
            std::lock_guard<std::mutex> lk(m);
            error = std::move(err);
            status.store(st, std::memory_order_release);
            conts.swap(continuations);
        }
        cv.notify_all();
        for (auto& c : conts) c();
    }

    // 完了していれば即呼ぶ。そうでなければ完了時に呼ぶ。
    void OnFinished(std::function<void()> fn)
    {
        {
            std::lock_guard<std::mutex> lk(m);
            if (!Finished())
            {
                continuations.push_back(std::move(fn));
                return;
            }
        }
        fn();
    }
};

template <class T>
struct State : StateBase
{
    std::optional<T> value;
};

// Then(fn) の戻り値の型。T が void なら fn()、そうでなければ fn(const T&)。
template <class T, class Fn>
struct ThenResult { using type = std::invoke_result_t<Fn&, const T&>; };
template <class Fn>
struct ThenResult<void, Fn> { using type = std::invoke_result_t<Fn&>; };
} // namespace detail

template <class T> class JobHandle;

// 結果を T で持つ。T = void は空の値（Get() が void）。
template <class T>
class JobHandle
{
public:
    using Value = std::conditional_t<std::is_void_v<T>, detail::Empty, T>;

    JobHandle() = default;
    explicit JobHandle(std::shared_ptr<detail::State<Value>> s, JobSystem* sys) : m_s(std::move(s)), m_sys(sys) {}

    bool Valid() const { return m_s != nullptr; }
    // 完了した（成功・失敗・取り消しのどれでも）
    bool IsDone() const { return m_s && m_s->Finished(); }
    JobStatus Status() const { return m_s ? m_s->status.load(std::memory_order_acquire) : JobStatus::Cancelled; }
    bool Succeeded() const { return Status() == JobStatus::Done; }
    bool Failed() const { return Status() == JobStatus::Failed; }
    bool Cancelled() const { return Status() == JobStatus::Cancelled; }

    // 完了していて失敗なら、保存された例外を返す（それ以外は nullptr）。
    std::exception_ptr Error() const { return (m_s && Failed()) ? m_s->error : nullptr; }
    // 失敗なら例外を投げ直す（メインスレッドで受け取る用）。成功・未完了・取り消しなら何もしない。
    void Rethrow() const { if (auto e = Error()) std::rethrow_exception(e); }

    // 結果を取り出す。未完了は std::logic_error、失敗は保存された例外の再送出、取り消しは std::runtime_error。
    template <class U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
    const U& Get() const
    {
        Check();
        return *m_s->value;
    }
    template <class U = T, std::enable_if_t<std::is_void_v<U>, int> = 0>
    void Get() const { Check(); }

    // 結果を移して取り出す（1 回だけ）。重い結果をコピーしないため。
    template <class U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
    U Take()
    {
        Check();
        return std::move(*m_s->value);
    }

    // 完了までブロックする。メインスレッドの通常経路では使わない（ポーリング IsDone() を使う）。テストと終了処理用。
    void Wait() const
    {
        if (!m_s) return;
        std::unique_lock<std::mutex> lk(m_s->m);
        m_s->cv.wait(lk, [&] { return m_s->Finished(); });
    }

    // 未着手なら走らせずに「取り消し済み」で完了させる。走り始めていたら止めない（fn が見たければ IsCancelRequested）。
    void Cancel() const
    {
        if (m_s) m_s->cancelRequested.store(true, std::memory_order_release);
    }
    bool IsCancelRequested() const { return m_s && m_s->cancelRequested.load(std::memory_order_acquire); }

    // 前のジョブが成功したら fn(結果) を prio でプールへ投げる。失敗 / 取り消しは fn を呼ばずに伝える。
    template <class F>
    auto Then(F&& fn, Priority prio = Priority::Normal) const;

    detail::StateBase* RawState() const { return m_s.get(); }
    std::shared_ptr<detail::StateBase> SharedBase() const { return m_s; }

private:
    void Check() const
    {
        if (!m_s) throw std::logic_error("JobHandle: 無効なハンドル");
        switch (m_s->status.load(std::memory_order_acquire))
        {
        case JobStatus::Done:      return;
        case JobStatus::Failed:    std::rethrow_exception(m_s->error);
        case JobStatus::Cancelled: throw std::runtime_error("JobHandle: 取り消されたジョブ");
        default:                   throw std::logic_error("JobHandle: まだ完了していない");
        }
    }

    std::shared_ptr<detail::State<Value>> m_s;
    JobSystem* m_sys = nullptr;
};

class JobSystem
{
public:
    // ユーザーが操作中とみなす「最後の入力からの秒数」。これより新しい入力があるあいだ Background は 1 本まで。
    static constexpr double kUserActiveWindowSec = 60.0;

    // workers = 0 なら 論理コア数 - 2（最低 2）。
    explicit JobSystem(unsigned workers = 0);
    ~JobSystem();
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    // プロセス共通のインスタンス（初回の呼び出しで作る）。アプリの終了時に ShutdownGlobal() を呼ぶ。
    static JobSystem& Global();
    static void       ShutdownGlobal();

    template <class F>
    auto Submit(F&& fn, Priority prio = Priority::Normal)
        -> JobHandle<std::invoke_result_t<std::decay_t<F>&>>;

    // 全部が終わったら完了する JobHandle<void>。空の列は即完了。1 つでも失敗していれば最初の失敗の例外を持つ。
    template <class T>
    JobHandle<void> WhenAll(const std::vector<JobHandle<T>>& handles);

    // 走行中ジョブと未着手ジョブの数（診断・テスト用）。
    size_t PendingCount() const;
    size_t RunningCount() const;
    unsigned WorkerCount() const { return static_cast<unsigned>(m_threads.size()); }
    // いま同時に走らせてよい Background の本数（ユーザー操作中は 1）。
    unsigned BackgroundLimit() const;

    // テスト用: 「ユーザーが操作中か」の判定を差し替える（既定は GetLastInputInfo）。nullptr で既定に戻す。
    void SetUserActiveProbe(std::function<bool()> probe);

    // 未着手を取り消し、走行中を待って、ワーカーを止める。多重呼び出し可。
    void Shutdown();

    // 内部（テンプレートから使う）。
    void Enqueue(Priority prio, std::function<void()> run, std::function<void()> cancelled,
                 std::shared_ptr<detail::StateBase> state);

private:
    struct Item
    {
        std::function<void()> run;
        std::function<void()> onCancel;
        std::shared_ptr<detail::StateBase> state;
    };

    void WorkerMain();
    bool PopLocked(Item& out);   // m_m を持った状態で。取り出せたら true
    bool UserActive() const;

    mutable std::mutex      m_m;
    std::condition_variable m_cv;
    std::deque<Item>        m_q[3];
    std::vector<std::thread> m_threads;
    unsigned                m_running = 0;
    unsigned                m_runningBackground = 0;
    bool                    m_stop = false;
    std::function<bool()>   m_probe;
};

// ---------------- テンプレートの実装 ----------------

template <class F>
auto JobSystem::Submit(F&& fn, Priority prio) -> JobHandle<std::invoke_result_t<std::decay_t<F>&>>
{
    using Fn = std::decay_t<F>;
    using R  = std::invoke_result_t<Fn&>;
    using Value = typename JobHandle<R>::Value;
    auto st = std::make_shared<detail::State<Value>>();
    auto fnp = std::make_shared<Fn>(std::forward<F>(fn));

    auto run = [st, fnp]() {
        if (st->cancelRequested.load(std::memory_order_acquire))
        {
            st->Complete(JobStatus::Cancelled);
            return;
        }
        st->status.store(JobStatus::Running, std::memory_order_release);
        try
        {
            if constexpr (std::is_void_v<R>)
            {
                (*fnp)();
                st->value.emplace();
            }
            else
            {
                st->value.emplace((*fnp)());
            }
            st->Complete(JobStatus::Done);
        }
        catch (...)
        {
            st->Complete(JobStatus::Failed, std::current_exception());
        }
    };
    auto onCancel = [st]() { st->Complete(JobStatus::Cancelled); };
    Enqueue(prio, std::move(run), std::move(onCancel), st);
    return JobHandle<R>(st, this);
}

template <class T>
template <class F>
auto JobHandle<T>::Then(F&& fn, Priority prio) const
{
    using Fn = std::decay_t<F>;
    // fn(const T&) / T が void のときは fn()
    using R = typename detail::ThenResult<T, Fn>::type;
    using OutValue = typename JobHandle<R>::Value;

    auto out  = std::make_shared<detail::State<OutValue>>();
    auto fnp  = std::make_shared<Fn>(std::forward<F>(fn));
    auto src  = m_s;
    JobSystem* sys = m_sys;
    if (!src || !sys)
    {
        out->Complete(JobStatus::Cancelled);
        return JobHandle<R>(out, sys);
    }
    src->OnFinished([src, out, fnp, sys, prio]() {
        const JobStatus s = src->status.load(std::memory_order_acquire);
        if (s != JobStatus::Done)
        {
            out->Complete(s == JobStatus::Failed ? JobStatus::Failed : JobStatus::Cancelled, s == JobStatus::Failed ? src->error : nullptr);
            return;
        }
        auto run = [src, out, fnp]() {
            if (out->cancelRequested.load(std::memory_order_acquire)) { out->Complete(JobStatus::Cancelled); return; }
            out->status.store(JobStatus::Running, std::memory_order_release);
            try
            {
                if constexpr (std::is_void_v<R>)
                {
                    if constexpr (std::is_void_v<T>) (*fnp)(); else (*fnp)(*src->value);
                    out->value.emplace();
                }
                else
                {
                    if constexpr (std::is_void_v<T>) out->value.emplace((*fnp)());
                    else out->value.emplace((*fnp)(*src->value));
                }
                out->Complete(JobStatus::Done);
            }
            catch (...) { out->Complete(JobStatus::Failed, std::current_exception()); }
        };
        sys->Enqueue(prio, std::move(run), [out]() { out->Complete(JobStatus::Cancelled); }, out);
    });
    return JobHandle<R>(out, sys);
}

template <class T>
JobHandle<void> JobSystem::WhenAll(const std::vector<JobHandle<T>>& handles)
{
    auto out = std::make_shared<detail::State<detail::Empty>>();
    if (handles.empty())
    {
        out->value.emplace();
        out->Complete(JobStatus::Done);
        return JobHandle<void>(out, this);
    }
    struct Agg
    {
        std::atomic<size_t> left;
        std::mutex m;
        std::exception_ptr firstError;
        bool anyCancelled = false;
    };
    auto agg = std::make_shared<Agg>();
    agg->left.store(handles.size());
    for (const auto& h : handles)
    {
        auto src = h.SharedBase();
        if (!src)
        {
            std::lock_guard<std::mutex> lk(agg->m);
            agg->anyCancelled = true;
            if (agg->left.fetch_sub(1) == 1)
            {
                out->Complete(JobStatus::Cancelled);
            }
            continue;
        }
        src->OnFinished([src, agg, out]() {
            const JobStatus s = src->status.load(std::memory_order_acquire);
            {
                std::lock_guard<std::mutex> lk(agg->m);
                if (s == JobStatus::Failed && !agg->firstError) agg->firstError = src->error;
                if (s == JobStatus::Cancelled) agg->anyCancelled = true;
            }
            if (agg->left.fetch_sub(1) == 1)
            {
                std::lock_guard<std::mutex> lk(agg->m);
                if (agg->firstError) out->Complete(JobStatus::Failed, agg->firstError);
                else if (agg->anyCancelled) out->Complete(JobStatus::Cancelled);
                else { out->value.emplace(); out->Complete(JobStatus::Done); }
            }
        });
    }
    return JobHandle<void>(out, this);
}

} // namespace dx12e::jobs
