#pragma once

#include "types.h"
#include "message.h"
#include "../util/concurrent_queue.h"

#include <atomic>
#include <functional>
#include <memory>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <chrono>

namespace ice {

// 前向声明
class ActorScheduler;

// ============================================================
// 定时器管理器（框架内部）
// 独立线程扫描到期定时器，到期后投递消息到对应 actor 的 mailbox
// ============================================================
struct TimerEntry {
    TimerId id;
    ActorId actor_id;
    int64_t expire_ms;       // 到期时间 (steady_clock ms)
    int64_t interval_ms;     // >0 表示重复定时器
    std::string callback_id; // 业务用来区分不同定时器的标识
};

class TimerManager {
public:
    TimerManager() = default;
    ~TimerManager() { Stop(); }

    void Init(ActorScheduler* scheduler) { m_scheduler = scheduler; }

    void Start() {
        m_running = true;
        m_thread = std::thread(&TimerManager::Loop, this);
    }

    void Stop() {
        m_running = false;
        if (m_thread.joinable()) m_thread.join();
    }

    // 设置一次性定时器，delay_ms 后触发
    TimerId SetTimeout(ActorId actor_id, int64_t delay_ms, const std::string& callback_id) {
        return AddTimer(actor_id, delay_ms, 0, callback_id);
    }

    // 设置重复定时器
    TimerId SetInterval(ActorId actor_id, int64_t interval_ms, const std::string& callback_id) {
        return AddTimer(actor_id, interval_ms, interval_ms, callback_id);
    }

    // 取消定时器
    void Cancel(TimerId id) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cancelled.push_back(id);
    }

private:
    TimerId AddTimer(ActorId actor_id, int64_t delay_ms, int64_t interval_ms,
                     const std::string& callback_id) {
        TimerEntry entry;
        entry.id = ++m_next_id;
        entry.actor_id = actor_id;
        entry.expire_ms = NowMs() + delay_ms;
        entry.interval_ms = interval_ms;
        entry.callback_id = callback_id;

        std::lock_guard<std::mutex> lock(m_mutex);
        m_timers.insert({entry.expire_ms, entry});
        return entry.id;
    }

    void Loop();  // 实现在 actor_scheduler.cpp 里（需要访问 scheduler）

    static int64_t NowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    ActorScheduler* m_scheduler = nullptr;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
    std::mutex m_mutex;
    std::multimap<int64_t, TimerEntry> m_timers;   // expire_ms → entry
    std::vector<TimerId> m_cancelled;
    std::atomic<TimerId> m_next_id{0};
};

// ============================================================
// Actor 上下文 —— 业务在 OnMessage 里通过它与框架交互
// ============================================================
class ActorContext {
public:
    ActorContext(ActorId id) : m_id(id) {}

    ActorId GetId() const { return m_id; }

    // --- 服务调用 ---
    using ServiceCallFn = std::function<void(const std::string& service, Message msg,
                                             std::function<void(Message)> callback)>;
    void SetServiceCallImpl(ServiceCallFn fn) { m_service_call = std::move(fn); }

    void CallService(const std::string& service, Message msg,
                     std::function<void(Message)> callback) {
        if (m_service_call) m_service_call(service, std::move(msg), std::move(callback));
    }

    // --- 推送 ---
    using PushFn = std::function<void(PushMessage)>;
    void SetPushImpl(PushFn fn) { m_push = std::move(fn); }

    void PushToClient(Uid uid, const std::string& data) {
        PushMessage pm;
        pm.target_type = PushMessage::TargetType::Uid;
        pm.target = uid;
        pm.data = data;
        if (m_push) m_push(std::move(pm));
    }

    void PushToSid(Sid sid, const std::string& data) {
        PushMessage pm;
        pm.target_type = PushMessage::TargetType::Sid;
        pm.target = sid;
        pm.data = data;
        if (m_push) m_push(std::move(pm));
    }

    // --- 定时器 ---
    void SetTimerManager(TimerManager* mgr) { m_timer_mgr = mgr; }

    // 一次性定时器：delay_ms 后，向本 actor 投递一条 cmd="__timer__" 的消息
    // 返回 TimerId，可以 CancelTimer
    TimerId SetTimeout(int64_t delay_ms, const std::string& callback_id = "") {
        if (m_timer_mgr) return m_timer_mgr->SetTimeout(m_id, delay_ms, callback_id);
        return 0;
    }

    // 重复定时器：每 interval_ms 投递一次
    TimerId SetInterval(int64_t interval_ms, const std::string& callback_id = "") {
        if (m_timer_mgr) return m_timer_mgr->SetInterval(m_id, interval_ms, callback_id);
        return 0;
    }

    // 取消定时器
    void CancelTimer(TimerId id) {
        if (m_timer_mgr) m_timer_mgr->Cancel(id);
    }

private:
    ActorId m_id;
    ServiceCallFn m_service_call;
    PushFn m_push;
    TimerManager* m_timer_mgr = nullptr;
};

// 业务实现这个接口
class IActorHandler {
public:
    virtual ~IActorHandler() = default;
    // 框架保证：同一 actor 的 OnMessage 不会并发调用
    virtual void OnMessage(ActorContext& ctx, Message msg) = 0;
};

// Actor 槽位（框架内部）
struct ActorSlot {
    enum State : uint8_t { Idle = 0, Queued = 1, Running = 2 };

    ActorId id;
    std::atomic<uint8_t> state{Idle};
    ConcurrentQueue<Message> mailbox;
    std::unique_ptr<ActorContext> context;
    IActorHandler* handler = nullptr;
};

} // namespace ice
