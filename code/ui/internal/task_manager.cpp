#include "ui/internal/task_manager.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "core/cancellation.h"
#include "core/compiler.h"

namespace mss::ui {

struct TaskManager::Context::State {
    enum class Phase { Idle, Running, Yielding, Cancelling, Committing, Completed, Cancelled, Failed };
    long long id;
    Policy policy;
    std::function<bool(Context &)> work;
    std::function<void()> onCancel;
    std::unique_ptr<State> next;
    std::atomic<Phase> phase;
    std::atomic<Selection> selection;
    int published;
    std::chrono::steady_clock::time_point last;

    State(long long number, int detail, const Policy &rules, const std::function<bool(Context &)> &run,
          const std::function<void()> &cancel)
        : id(number), policy(rules), work(run), onCancel(cancel), phase(Phase::Idle), selection(Selection{0, detail}),
          published(0), last(std::chrono::steady_clock::now()) {}

    bool displaced(const Policy &incoming) const {
        return policy.cancellable && (incoming.effect != Effect::Read ||
               (incoming.replaceGroup && incoming.replaceGroup == policy.replaceGroup));
    }
    bool finish(Phase target) {
        Phase p = Phase::Running;
        if (phase.compare_exchange_strong(p, target)) return true;
        // 已经得到完整结果或业务错误时，Anytime 无需为了让位重跑。
        return p == Phase::Yielding && policy.lane == Lane::Anytime && phase.compare_exchange_strong(p, target);
    }
    void stop() {
        Phase p = phase.load();
        while (p == Phase::Idle || p == Phase::Running || p == Phase::Yielding)
            if (phase.compare_exchange_weak(p, Phase::Cancelling)) return;
    }
    void yield() {
        Phase p = Phase::Running;
        phase.compare_exchange_strong(p, Phase::Yielding);
    }
};

bool TaskManager::Context::running() {
    if (poll) poll();
    return state.phase.load(std::memory_order_relaxed) == State::Phase::Running;
}
bool TaskManager::Context::yielding() const { return state.phase == State::Phase::Yielding; }
bool TaskManager::Context::cancelled() const { return state.phase == State::Phase::Cancelling; }
bool TaskManager::Context::commit() {
    if (state.phase == State::Phase::Committing) return true;
    if (poll) poll();
    return state.finish(State::Phase::Committing);
}
bool TaskManager::Context::fail() { return state.finish(State::Phase::Failed); }
void TaskManager::Context::boundary() {
#ifdef __EMSCRIPTEN__
    if (poll) poll();
    else if (state.policy.lane == Lane::Anytime) state.yield();
#endif
}

void TaskManager::Context::publish(const std::function<bool(Selection)> &emit) {
    if (cancelled() || state.phase == State::Phase::Committing) return;
    const Selection choice = state.selection.load();
    if (choice.revision == state.published && std::chrono::steady_clock::now() - state.last < std::chrono::milliseconds(100)) return;
    if (!emit(choice)) state.stop();
    state.last = std::chrono::steady_clock::now();
    state.published = choice.revision;
}

struct TaskManager::Queue {
    using Job = std::unique_ptr<Context::State>;
    struct List {
        Job first;
        Context::State *last;
        List() : last(nullptr) {}
        void append(Job &job) {
            Context::State *tail = job.get();
            (last ? last->next : first).swap(job);
            last = tail;
        }
        void prepend(Job &job) {
            if (!first) last = job.get();
            job->next.swap(first);
            first.swap(job);
        }
        void pop(Job &job) {
            first.swap(job);
            first.swap(job->next);
            if (!first) last = nullptr;
        }
    } pending;
    std::mutex mutex;
    Job current, anytime;
#ifndef __EMSCRIPTEN__
    std::condition_variable ready;
    std::thread worker;
    bool closing;
    Queue() : closing(false) {}
#endif
};

#ifndef __EMSCRIPTEN__
TaskManager::TaskManager() : queue(new Queue) {
    queue->worker = std::thread([this] {
        FloatingPoint().initializeThread();
        while (resume({})) {}
    });
}
TaskManager::~TaskManager() { if (queue->worker.joinable()) close(); }

void TaskManager::close() {
    Queue &q = *queue;
    {
        std::lock_guard<std::mutex> lock(q.mutex);
        q.closing = true;
        if (q.current) q.current->stop();
        if (q.anytime) q.anytime->stop();
        for (Context::State *job = q.pending.first.get(); job; job = job->next.get()) job->stop();
    }
    q.ready.notify_one();
    q.worker.join();
}
#else
TaskManager::TaskManager() : queue(new Queue) {}
TaskManager::~TaskManager() = default;

void TaskManager::preview(const Policy *incoming) {
    Context::State &job = *queue->current;
    if (job.policy.lane == Lane::Anytime || (incoming && job.displaced(*incoming))) job.yield();
}
#endif

void TaskManager::submit(long long id, int initialDetail, const Policy &policy,
                         const std::function<bool(Context &)> &work, const std::function<void()> &onCancel) {
    Queue &q = *queue;
    Queue::Job job(new Context::State(id, initialDetail, policy, work, onCancel));
    {
        std::lock_guard<std::mutex> lock(q.mutex);
        if (q.current && q.current->displaced(policy)) q.current->stop();
        else if (q.current && q.current->policy.lane == Lane::Anytime) q.current->yield();
        for (Context::State *old = q.pending.first.get(); old; old = old->next.get())
            if (policy.effect == Effect::Refresh || old->displaced(policy)) old->stop();
        // 被替换的任务只剩终态通知，在计算线程上先于新写操作发出。
        if (q.anytime && q.anytime->displaced(policy)) {
            q.anytime->stop();
            q.pending.prepend(q.anytime);
        }
        if (policy.lane == Lane::Anytime) q.anytime.swap(job);
        else q.pending.append(job);
    }
#ifndef __EMSCRIPTEN__
    q.ready.notify_one();
#endif
}

void TaskManager::control(long long id, bool stop, Selection choice) {
    Queue &q = *queue;
    std::lock_guard<std::mutex> lock(q.mutex);
    Context::State *job = q.current.get();
    if (!job || job->id != id) job = q.anytime.get();
    if (!job || job->id != id) job = q.pending.first.get();
    while (job && job->id != id) job = job->next.get();
    if (!job) return;
    if (stop && job->policy.cancellable) job->stop();
    if (!stop && choice.revision > job->selection.load().revision) job->selection = choice;
}

bool TaskManager::resume(const std::function<void()> &poll) {
    using Phase = Context::State::Phase;
    Queue &q = *queue;
    std::unique_lock<std::mutex> lock(q.mutex);
#ifndef __EMSCRIPTEN__
    q.ready.wait(lock, [&] { return q.closing || q.pending.first || q.anytime; });
#endif
    if (q.pending.first) q.pending.pop(q.current);
    else q.current.swap(q.anytime);
    if (!q.current) return false;
    Context::State &job = *q.current;
    Context task(job, poll);
    bool complete = false;
    if (!task.cancelled()) {
        job.phase = Phase::Running;
        lock.unlock();
        // 让位只在批末生效。取消可以打断批内计算。
        auto running = [&] {
            return job.phase == Phase::Committing || task.running() || (task.yielding() && job.policy.lane == Lane::Anytime);
        };
        Cancellation cancellation(running);
        complete = job.work(task);
        lock.lock();
    }
    if (!complete && task.yielding()) {
        if (job.policy.lane == Lane::Anytime) q.anytime.swap(q.current);
        else q.pending.prepend(q.current);
    } else {
        Queue::Job finished;
        finished.swap(q.current);
        if (task.cancelled()) job.phase = Phase::Cancelled;
        else if (job.phase == Phase::Committing) job.phase = Phase::Completed;
        lock.unlock();
        if (!complete) job.onCancel();
    }
#ifdef __EMSCRIPTEN__
    return q.pending.first || q.anytime;
#else
    return true;
#endif
}

} // 命名空间 mss::ui
