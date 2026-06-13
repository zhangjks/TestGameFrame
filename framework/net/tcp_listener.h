#pragma once

#include "../util/platform.h"
#include "../util/logger.h"

#include <functional>
#include <string>
#include <vector>
#include <unordered_map>
#include <thread>
#include <atomic>
#include <memory>
#include <mutex>

namespace ice {

using ConnId = uint64_t;

struct TcpConnection {
    ConnId id = 0;
    int fd = -1;
    std::string remote_ip;
    uint16_t remote_port = 0;
    int64_t bind_uid = 0;
    std::string recv_buf;
};

// TCP 监听器 —— 简化实现，跨平台(select)
class TcpListener {
public:
    using OnDataFn = std::function<int(ConnId, const char*, size_t)>;
    using OnConnectFn = std::function<void(ConnId, const std::string&, uint16_t)>;
    using OnDisconnectFn = std::function<void(ConnId)>;

    TcpListener() = default;
    ~TcpListener() { Stop(); }

    int Init(const std::string& ip, uint16_t port) {
#ifdef ICE_PLATFORM_WINDOWS
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        m_listen_fd = (int)socket(AF_INET, SOCK_STREAM, 0);
        if (m_listen_fd < 0) return -1;

        int opt = 1;
        setsockopt(m_listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

        struct sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        inet_pton(AF_INET, ip.c_str(), &addr.sin_addr);

        if (bind(m_listen_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
            LOG_ERROR("Bind failed: %s:%u", ip.c_str(), port);
            return -1;
        }
        if (listen(m_listen_fd, 128) < 0) return -1;

        m_ip = ip;
        m_port = port;
        return 0;
    }

    void SetCallbacks(OnDataFn on_data, OnConnectFn on_conn, OnDisconnectFn on_disc) {
        m_on_data = std::move(on_data);
        m_on_connect = std::move(on_conn);
        m_on_disconnect = std::move(on_disc);
    }

    int Start() {
        m_running = true;
        m_thread = std::thread(&TcpListener::IOLoop, this);
        LOG_INFO("TcpListener started on %s:%u", m_ip.c_str(), m_port);
        return 0;
    }

    void Stop() {
        m_running = false;
        if (m_thread.joinable()) m_thread.join();
        if (m_listen_fd >= 0) {
#ifdef ICE_PLATFORM_WINDOWS
            closesocket(m_listen_fd);
#else
            close(m_listen_fd);
#endif
            m_listen_fd = -1;
        }
    }

    void Send(ConnId id, const std::string& data) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_conns.find(id);
        if (it == m_conns.end()) return;
        ::send(it->second->fd, data.c_str(), (int)data.size(), 0);
    }

    TcpConnection* GetConn(ConnId id) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_conns.find(id);
        return it != m_conns.end() ? it->second.get() : nullptr;
    }

private:
    void IOLoop() {
        while (m_running) {
            fd_set read_fds;
            FD_ZERO(&read_fds);
            FD_SET(m_listen_fd, &read_fds);

            int max_fd = m_listen_fd;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                for (auto& [id, conn] : m_conns) {
                    FD_SET(conn->fd, &read_fds);
                    if (conn->fd > max_fd) max_fd = conn->fd;
                }
            }

            struct timeval tv{0, 10000};  // 10ms timeout
            int ret = select(max_fd + 1, &read_fds, nullptr, nullptr, &tv);
            if (ret <= 0) continue;

            // 检查新连接
            if (FD_ISSET(m_listen_fd, &read_fds)) {
                AcceptConnection();
            }

            // 检查已有连接的数据
            std::vector<ConnId> to_remove;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                for (auto& [id, conn] : m_conns) {
                    if (FD_ISSET(conn->fd, &read_fds)) {
                        if (!ReadFromConn(conn.get())) {
                            to_remove.push_back(id);
                        }
                    }
                }
            }
            for (ConnId id : to_remove) {
                if (m_on_disconnect) m_on_disconnect(id);
                std::lock_guard<std::mutex> lock(m_mutex);
#ifdef ICE_PLATFORM_WINDOWS
                closesocket(m_conns[id]->fd);
#else
                close(m_conns[id]->fd);
#endif
                m_conns.erase(id);
            }
        }
    }

    void AcceptConnection() {
        struct sockaddr_in client_addr{};
        socklen_t len = sizeof(client_addr);
        int fd = (int)accept(m_listen_fd, (struct sockaddr*)&client_addr, &len);
        if (fd < 0) return;

        ConnId id = ++m_next_id;
        auto conn = std::make_unique<TcpConnection>();
        conn->id = id;
        conn->fd = fd;
        conn->remote_ip = inet_ntoa(client_addr.sin_addr);
        conn->remote_port = ntohs(client_addr.sin_port);

        if (m_on_connect) m_on_connect(id, conn->remote_ip, conn->remote_port);

        std::lock_guard<std::mutex> lock(m_mutex);
        m_conns[id] = std::move(conn);
    }

    bool ReadFromConn(TcpConnection* conn) {
        char buf[4096];
        int n = recv(conn->fd, buf, sizeof(buf), 0);
        if (n <= 0) return false;

        conn->recv_buf.append(buf, n);

        if (m_on_data) {
            while (!conn->recv_buf.empty()) {
                int consumed = m_on_data(conn->id, conn->recv_buf.c_str(), conn->recv_buf.size());
                if (consumed <= 0) break;
                conn->recv_buf.erase(0, consumed);
            }
        }
        return true;
    }

    int m_listen_fd = -1;
    std::string m_ip;
    uint16_t m_port = 0;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
    std::atomic<ConnId> m_next_id{0};
    std::mutex m_mutex;
    std::unordered_map<ConnId, std::unique_ptr<TcpConnection>> m_conns;

    OnDataFn m_on_data;
    OnConnectFn m_on_connect;
    OnDisconnectFn m_on_disconnect;
};

} // namespace ice
