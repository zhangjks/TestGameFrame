#pragma once

#include "framework/core/framework.h"
#include "framework/core/actor.h"
#include "framework/net/tcp_listener.h"
#include "framework/util/logger.h"

#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <string>

namespace ice {

// ============================================================
// 在线索引（取代 user_session_mgr）
// ============================================================
class OnlineIndex {
public:
    void OnUserLogin(Uid uid, Sid sid, Aid aid, ConnId conn) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_uid_conn[uid] = conn;
        m_sid_uids[sid].insert(uid);
        if (aid > 0) m_aid_uids[aid].insert(uid);
    }

    void OnUserLogout(Uid uid, Sid sid, Aid aid) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_uid_conn.erase(uid);
        m_sid_uids[sid].erase(uid);
        if (aid > 0) m_aid_uids[aid].erase(uid);
    }

    ConnId GetConn(Uid uid) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_uid_conn.find(uid);
        return it != m_uid_conn.end() ? it->second : 0;
    }

    std::vector<ConnId> GetConnsBySid(Sid sid) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<ConnId> result;
        auto it = m_sid_uids.find(sid);
        if (it == m_sid_uids.end()) return result;
        for (Uid uid : it->second) {
            auto cit = m_uid_conn.find(uid);
            if (cit != m_uid_conn.end()) result.push_back(cit->second);
        }
        return result;
    }

private:
    mutable std::mutex m_mutex;
    std::unordered_map<Uid, ConnId> m_uid_conn;
    std::unordered_map<Sid, std::unordered_set<Uid>> m_sid_uids;
    std::unordered_map<Aid, std::unordered_set<Uid>> m_aid_uids;
};

// ============================================================
// user_linker Actor Handler
// 这里 actor 按 conn_id 分片（每个连接的操作串行）
// ============================================================
class UserLinkerHandler : public IActorHandler {
public:
    UserLinkerHandler(TcpListener& client_listener, OnlineIndex& index)
        : m_client_listener(client_listener), m_online_index(index) {}

    void OnMessage(ActorContext& ctx, Message msg) override {
        if (msg.cmd == "__client_request__") {
            HandleClientRequest(ctx, std::move(msg));
        } else if (msg.cmd == "__push__") {
            HandlePush(ctx, std::move(msg));
        } else if (msg.cmd == "__login_response__") {
            HandleLoginResponse(ctx, std::move(msg));
        } else if (msg.cmd == "__ds_response__") {
            HandleDsResponse(ctx, std::move(msg));
        }
    }

private:
    void HandleClientRequest(ActorContext& ctx, Message msg) {
        // 路由规则：login 命令 → login_center，其他 → ds_player
        ConnId conn_id = static_cast<ConnId>(msg.session_id);

        if (msg.headers["service_type"] == "login") {
            // 转发到 login_center
            LOG_DEBUG("Route to login_center: cmd=%s uid=%ld", msg.cmd.c_str(), msg.uid);
            ctx.CallService("login_center", std::move(msg), [](Message resp) {
                // login_center 回包处理（通过 __login_response__ 回到本 actor）
            });
        } else {
            // 按 uid 路由到 ds_player
            LOG_DEBUG("Route to ds_player: cmd=%s uid=%ld", msg.cmd.c_str(), msg.uid);
            ctx.CallService("ds_player", std::move(msg), [](Message resp) {
                // ds_player 回包处理
            });
        }
    }

    void HandleLoginResponse(ActorContext& ctx, Message msg) {
        ConnId conn_id = static_cast<ConnId>(msg.session_id);
        Uid uid = msg.uid;
        Sid sid = msg.sid;

        // 登录成功，绑定 uid ↔ connection
        if (msg.headers["ret_code"] == "0") {
            m_online_index.OnUserLogin(uid, sid, 0, conn_id);
            auto* conn = m_client_listener.GetConn(conn_id);
            if (conn) conn->bind_uid = uid;
            LOG_INFO("User logged in: uid=%ld sid=%ld conn=%lu", uid, sid, conn_id);
        }

        // 下发回包给客户端
        m_client_listener.Send(conn_id, msg.payload);
    }

    void HandleDsResponse(ActorContext& ctx, Message msg) {
        ConnId conn_id = static_cast<ConnId>(msg.session_id);
        m_client_listener.Send(conn_id, msg.payload);
    }

    void HandlePush(ActorContext& ctx, Message msg) {
        // 后端服务推包：直接找到连接下发
        Uid uid = msg.uid;
        ConnId conn_id = m_online_index.GetConn(uid);
        if (conn_id > 0) {
            m_client_listener.Send(conn_id, msg.payload);
        }
    }

    TcpListener& m_client_listener;
    OnlineIndex& m_online_index;
};

// ============================================================
// user_linker Application
// ============================================================
class UserLinkerApp : public IApplication {
public:
    const char* Name() const override { return "user_linker"; }

    AppConfig Configure() override {
        AppConfig config;
        config.name = "user_linker";
        config.executor_type = ExecutorType::Actor;
        config.actor_config.actor_count = 256;    // 按 conn 分片
        config.actor_config.worker_threads = 4;
        return config;
    }

    IActorHandler* CreateHandler() override {
        m_handler = std::make_unique<UserLinkerHandler>(m_client_listener, m_online_index);
        return m_handler.get();
    }

    void OnStart() override {
        // 启动客户端 TCP 监听
        m_client_listener.Init("0.0.0.0", 9001);
        m_client_listener.SetCallbacks(
            // OnData: 解析包（简化：4字节长度头 + 数据）
            [this](ConnId id, const char* data, size_t len) -> int {
                if (len < 4) return 0;
                uint32_t pkg_len = *(uint32_t*)data;
                if (len < 4 + pkg_len) return 0;

                // 解析出 message，投递到 actor
                std::string payload(data + 4, pkg_len);
                Message msg;
                msg.cmd = "__client_request__";
                msg.session_id = id;
                msg.payload = std::move(payload);
                // 简化：从 payload 中提取 uid 和 service_type
                // 实际应该 protobuf 解包
                msg.uid = 0;  // TODO: parse from payload
                msg.headers["service_type"] = "game";  // TODO: parse

                m_framework->Dispatch(static_cast<int64_t>(id), std::move(msg));
                return 4 + pkg_len;
            },
            // OnConnect
            [](ConnId id, const std::string& ip, uint16_t port) {
                LOG_INFO("Client connected: conn=%lu ip=%s:%u", id, ip.c_str(), port);
            },
            // OnDisconnect
            [this](ConnId id) {
                LOG_INFO("Client disconnected: conn=%lu", id);
                // TODO: 从在线索引移除
            }
        );
        m_client_listener.Start();
        LOG_INFO("user_linker listening on 0.0.0.0:9001");
    }

    void OnStop() override {
        m_client_listener.Stop();
    }

    void SetFramework(Framework* fw) { m_framework = fw; }

private:
    TcpListener m_client_listener;
    OnlineIndex m_online_index;
    std::unique_ptr<UserLinkerHandler> m_handler;
    Framework* m_framework = nullptr;
};

} // namespace ice
