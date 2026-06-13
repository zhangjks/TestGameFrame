#pragma once

#include "actor.h"
#include "../util/concurrent_queue.h"
#include "../util/logger.h"

#include <thread>
#include <vector>
#include <atomic>
#include <functional>

namespace ice {

struct ActorSchedulerConfig {
    uint32_t actor_count = 1024;
    uint32_t worker_threads = 4;
    uint32_t max_batch_per_actor = 64;  // 每次调度一个 actor 最多处理多少消息
};

class ActorScheduler {
public:
    ActorScheduler() = default;
    ~ActorScheduler() { Stop(); }

    void Init(const ActorSchedulerConfig& config, IActorHandler* handler);
    void Start();
    void Stop();

    // 投递消息到指定 actor（按 key hash）
    void Dispatch(int64_t key, Message msg);

    // 投递到指定 actor id
    void DispatchToActor(ActorId id, Message msg);

    uint32_t ActorCount() const { return m_actor_count; }

private:
    void WorkerLoop(int worker_id);
    ActorId KeyToActor(int64_t key) const { return static_cast<ActorId>(key % m_actor_count); }

    uint32_t m_actor_count = 0;
    uint32_t m_max_batch = 64;
    std::vector<std::unique_ptr<ActorSlot>> m_actors;
    ConcurrentQueue<ActorId> m_ready_queue;
    std::vector<std::thread> m_workers;
    std::atomic<bool> m_running{false};
    IActorHandler* m_handler = nullptr;
    std::unique_ptr<TimerManager> m_timer_mgr;
};

} // namespace ice
