#pragma once

#include <functional>
#include <memory>

namespace mss::ui {

struct TaskManager {
    enum class Lane { ConstTime, Anytime };
    enum class Effect { Read, Write, Refresh };
    struct Policy {
        Lane lane;
        Effect effect;
        bool cancellable;
        int replaceGroup; // 0 不替换，非零时新任务替换同组旧任务。
    };
    struct Selection { int revision, detail; };

    struct Context {
        bool running();
        bool yielding() const;
        bool cancelled() const;
        bool commit(); // 成功后不再接受停止。写入业务状态前调用。
        bool fail(); // 失败与取消竞争时只允许一方写终态。
        void publish(const std::function<bool(Selection)> &emit);
        void boundary(); // 在可以保留进度的批末交还控制权。

      private:
        friend struct TaskManager;
        struct State;
        State &state;
        const std::function<void()> &poll;
        Context(State &job, const std::function<void()> &signal) : state(job), poll(signal) {}
    };

    TaskManager();
    ~TaskManager();
    // work 返回 true 已发送终态，false 保留闭包待续跑。未开始或让位期间取消只调用 onCancel。
    void submit(long long id, int initialDetail, const Policy &policy,
                const std::function<bool(Context &)> &work, const std::function<void()> &onCancel);
    void control(long long id, bool stop, Selection choice);
#ifdef __EMSCRIPTEN__
    void preview(const Policy *incoming); // 只看到路径时可暂停，正文校验通过后才正式替换。
    bool resume(const std::function<void()> &poll);
#else
    void close();
#endif

  private:
    struct Queue;
    std::unique_ptr<Queue> queue;
#ifndef __EMSCRIPTEN__
    bool resume(const std::function<void()> &poll);
#endif
};

} // 命名空间 mss::ui
