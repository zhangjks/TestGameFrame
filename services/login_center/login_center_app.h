#pragma once

#include "framework/core/framework.h"
#include "framework/core/actor.h"
#include "framework/net/tcp_listener.h"
#include "framework/util/logger.h"

#include <string>
#include <memory>

namespace ice {

// ============================================================
// login_center Actor Handler
// 按 device_id hash 分片，同一设备的登录请求串行处理
// ============================================================
class LoginHandler : public IActorHandler {
public:
    void OnMessage(ActorContext& ctx, Message msg) override {
        if (msg.cmd == "login_init") {
            HandleLoginInit(ctx, std::move(msg));
        } else if (msg.cmd == "login_account") {
            HandleAccountLogin(ctx, std::move(msg));
        } else {
            LOG_WARN("LoginHandler: unknown cmd=%s", msg.cmd.c_str());
        }
    }

private:
    void HandleLoginInit(ActorContext& ctx, Message msg) {
        // 登录流程（简化）：
        // 1. 验证参数
        // 2. 查询账号数据（调 account DB）
        // 3. 判定新老用户
        // 4. 新用户：分配 sid + 创建角色
        // 5. 老用户：获取 uid/sid
        // 6. 签发 token，返回

        LOG_INFO("LoginInit: processing login request");

        // --- stub: 模拟账号查询 ---
        // 实际实现中这里会 ctx.CallService("account_db", ...) 查账号
        Uid uid = 10001;            // stub: 假装查到了这个 uid
        Sid sid = 1;                // stub: 假装分配了 sid=1
        std::string token = "tok_" + std::to_string(uid);

        // 构造响应
        Message resp = Message::MakeResponse(msg.session_id, 0, "");
        resp.uid = uid;
        resp.sid = sid;
        resp.headers["token"] = token;
        resp.payload = R"({"uid":)" + std::to_string(uid) +
                       R"(,"sid":)" + std::to_string(sid) +
                       R"(,"token":")" + token + R"("})";

        LOG_INFO("LoginInit: success uid=%ld sid=%ld", uid, sid);

        // 回包给 user_linker（通过框架的服务调用机制）
        // 实际实现中框架负责把 response 送回调用方
    }

    void HandleAccountLogin(ActorContext& ctx, Message msg) {
        // 账号密码登录流程
        LOG_INFO("AccountLogin: processing");

        // stub: 验证账号密码
        // ctx.CallService("account_db", verify_msg, [&](Message resp) { ... });

        Message resp = Message::MakeResponse(msg.session_id, 0, R"({"status":"ok"})");
        resp.uid = msg.uid;
    }
};

// ============================================================
// login_center Application
// ============================================================
class LoginCenterApp : public IApplication {
public:
    const char* Name() const override { return "login_center"; }

    AppConfig Configure() override {
        AppConfig config;
        config.name = "login_center";
        config.executor_type = ExecutorType::Actor;
        config.actor_config.actor_count = 128;    // 按 device_id 分片
        config.actor_config.worker_threads = 2;   // 登录不需要太多线程
        return config;
    }

    IActorHandler* CreateHandler() override {
        m_handler = std::make_unique<LoginHandler>();
        return m_handler.get();
    }

    void OnStart() override {
        // 监听来自 user_linker 的请求
        m_listener.Init("0.0.0.0", 9002);
        m_listener.SetCallbacks(
            [this](ConnId id, const char* data, size_t len) -> int {
                if (len < 4) return 0;
                uint32_t pkg_len = *(uint32_t*)data;
                if (len < 4 + pkg_len) return 0;

                std::string payload(data + 4, pkg_len);
                Message msg;
                msg.cmd = "login_init";
                msg.payload = std::move(payload);
                // TODO: parse device_id from payload for routing
                int64_t device_hash = 0;  // hash(device_id)

                m_framework->Dispatch(device_hash, std::move(msg));
                return 4 + pkg_len;
            },
            [](ConnId id, const std::string& ip, uint16_t port) {
                LOG_DEBUG("login_center: upstream connected from %s:%u", ip.c_str(), port);
            },
            [](ConnId id) {
                LOG_DEBUG("login_center: upstream disconnected");
            }
        );
        m_listener.Start();
        LOG_INFO("login_center listening on 0.0.0.0:9002");
    }

    void OnStop() override {
        m_listener.Stop();
    }

    void SetFramework(Framework* fw) { m_framework = fw; }

private:
    TcpListener m_listener;
    std::unique_ptr<LoginHandler> m_handler;
    Framework* m_framework = nullptr;
};

} // namespace ice
