#include "actor_scheduler.h"

namespace ice {

// ============================================================
// TimerManager::Loop - 定时器扫描线程
// ============================================================
void TimerManager::Loop() {
    while (m_running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10)); // 10ms 精度

        int64_t now = NowMs();
        std::vector<TimerEntry> fired;

        {
            std::lock_guard<std::mutex> lock(m_mutex);

            // 清理已取消的
            for (TimerId cancel_id : m_cancelled) {
                for (auto it = m_timers.begin(); it != m_timers.end();) {
                    if (it->second.id == cancel_id) {
                        it = m_timers.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            m_cancelled.clear();

            // 收集到期的定时器
            auto it = m_timers.begin();
            while (it != m_timers.end() && it->first <= now) {
                fired.push_back(it->second);
                it = m_timers.erase(it);
            }
        }

        // 投递到期消息到对应 actor
        for (auto& entry : fired) {
            Message msg;
            msg.cmd = "__timer__";
            msg.headers["timer_id"] = std::to_string(entry.id);
            msg.headers["callback_id"] = entry.callback_id;
            m_scheduler->DispatchToActor(entry.actor_id, std::move(msg));

            // 如果是重复定时器，重新插入
            if (entry.interval_ms > 0) {
                entry.expire_ms = now + entry.interval_ms;
                std::lock_guard<std::mutex> lock(m_mutex);
                m_timers.insert({entry.expire_ms, entry});
            }
        }
    }
}

// ============================================================
// ActorScheduler
// ============================================================
void ActorScheduler::Init(const ActorSchedulerConfig& config, IActorHandler* handler) {
    m_actor_count = config.actor_count;
    m_max_batch = config.max_batch_per_actor;
    m_handler = handler;

    // 初始化定时器管理器
    m_timer_mgr = std::make_unique<TimerManager>();
    m_timer_mgr->Init(this);

    m_actors.resize(m_actor_count);
    for (uint32_t i = 0; i < m_actor_count; ++i) {
        m_actors[i] = std::make_unique<ActorSlot>();
        m_actors[i]->id = i;
        m_actors[i]->context = std::make_unique<ActorContext>(i);
        m_actors[i]->context->SetTimerManager(m_timer_mgr.get());
        m_actors[i]->handler = handler;
    }

    m_workers.reserve(config.worker_threads);
}

void ActorScheduler::Start() {
    m_running = true;
    uint32_t thread_count = m_workers.capacity();
    for (uint32_t i = 0; i < thread_count; ++i) {
        m_workers.emplace_back(&ActorScheduler::WorkerLoop, this, i);
    }
    m_timer_mgr->Start();
    LOG_INFO("ActorScheduler started: actors=%u, workers=%zu", m_actor_count, m_workers.size());
}

void ActorScheduler::Stop() {
    if (!m_running) return;
    m_running = false;
    m_timer_mgr->Stop();
    m_ready_queue.Stop();
    for (auto& t : m_workers) {
        if (t.joinable()) t.join();
    }
    m_workers.clear();
    LOG_INFO("ActorScheduler stopped");
}

void ActorScheduler::Dispatch(int64_t key, Message msg) {
    ActorId id = KeyToActor(key);
    DispatchToActor(id, std::move(msg));
}

void ActorScheduler::DispatchToActor(ActorId id, Message msg) {
    if (id >= m_actor_count) return;

    auto& slot = m_actors[id];
    slot->mailbox.Push(std::move(msg));

    uint8_t expected = ActorSlot::Idle;
    if (slot->state.compare_exchange_strong(expected, ActorSlot::Queued)) {
        m_ready_queue.Push(id);
    }
}

void ActorScheduler::WorkerLoop(int worker_id) {
    LOG_DEBUG("Worker %d started", worker_id);

    while (m_running) {
        auto maybe_id = m_ready_queue.PopWait(100);
        if (!maybe_id.has_value()) continue;

        ActorId id = maybe_id.value();
        auto& slot = m_actors[id];
        slot->state = ActorSlot::Running;

        uint32_t processed = 0;
        while (processed < m_max_batch) {
            auto maybe_msg = slot->mailbox.TryPop();
            if (!maybe_msg.has_value()) break;

            slot->handler->OnMessage(*slot->context, std::move(maybe_msg.value()));
            ++processed;
        }

        slot->state = ActorSlot::Idle;

        if (!slot->mailbox.Empty()) {
            uint8_t expected = ActorSlot::Idle;
            if (slot->state.compare_exchange_strong(expected, ActorSlot::Queued)) {
                m_ready_queue.Push(id);
            }
        }
    }

    LOG_DEBUG("Worker %d stopped", worker_id);
}

} // namespace ice
