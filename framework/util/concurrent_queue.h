#pragma once

#include <condition_variable>
#include <mutex>
#include <queue>
#include <optional>

namespace ice {

// 简单的线程安全队列（生产级可替换为 lock-free 实现）
template <typename T>
class ConcurrentQueue {
public:
    void Push(T item) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_queue.push(std::move(item));
        }
        m_cond.notify_one();
    }

    // 阻塞等待
    T Pop() {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cond.wait(lock, [this] { return !m_queue.empty() || m_stopped; });
        if (m_stopped && m_queue.empty()) {
            return T{};
        }
        T item = std::move(m_queue.front());
        m_queue.pop();
        return item;
    }

    // 非阻塞尝试
    std::optional<T> TryPop() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_queue.empty()) return std::nullopt;
        T item = std::move(m_queue.front());
        m_queue.pop();
        return item;
    }

    // 带超时等待
    std::optional<T> PopWait(int timeout_ms) {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m_cond.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                             [this] { return !m_queue.empty() || m_stopped; })) {
            return std::nullopt;
        }
        if (m_stopped && m_queue.empty()) return std::nullopt;
        T item = std::move(m_queue.front());
        m_queue.pop();
        return item;
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopped = true;
        }
        m_cond.notify_all();
    }

    size_t Size() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_queue.size();
    }

    bool Empty() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_queue.empty();
    }

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_cond;
    std::queue<T> m_queue;
    bool m_stopped = false;
};

} // namespace ice
