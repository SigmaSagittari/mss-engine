#pragma once

#include "core/compiler.h"
#include <atomic>
#include <functional>

namespace mss {

// 同步调用期间借用回调。并行搜索共享停止位，所有线程在调用返回前汇合。
struct Cancellation {
  private:
    struct Workspace {
        Cancellation *active;
    };

    struct Context {
        MSS_NOINLINE Workspace &getWorkspace() const {
            static thread_local Workspace workspace{};
            return workspace;
        }
    };

  public:
    struct Check {
        Check() : task(Context().getWorkspace().active) {}
        bool cancelled() const { return task && task->cancelled(); }
        bool running() const { return !task || task->running(); }

        template <class Work>
        decltype(auto) dispatch(Work &&work) const {
            if (task) return work.template operator()<true>(task);
            return work.template operator()<false>(nullptr);
        }

      private:
        Cancellation *task;
    };

    template <class KeepRunning>
    Cancellation(KeepRunning &keepRunning)
        : callback([&keepRunning] { return keepRunning(); }), stopped(false), slot(Context().getWorkspace().active), previous(slot) {
        slot = this;
    }

    bool cancelled() const { return stopped.load(std::memory_order_relaxed); }
    bool running() {
        if (cancelled()) return false;
        if (callback()) return true;
        stopped.store(true, std::memory_order_relaxed);
        return false;
    }
    ~Cancellation() { slot = previous; }

  private:
    std::function<bool()> callback;
    std::atomic<bool> stopped;
    Cancellation *&slot;
    Cancellation *previous;
};

} // namespace mss
