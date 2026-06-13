#pragma once

#include "framework/core/framework.h"
#include "framework/core/actor.h"
#include "framework/net/tcp_listener.h"
#include "framework/util/logger.h"

#include <string>
#include <memory>
#include <unordered_map>
#include <functional>

namespace ice {

// ============================================================
// 命令处理函数类型
// ============================================================
using CmdHandler = std::function<void(ActorContext& ctx, Message& msg)>;

// ============================================================
// ds_player Actor Handler
// 按 uid 分片 —— 同一玩家的所有请求串行执行，业务无锁
// ============================================================
class PlayerHandler : public IActorHandler {
public:
    PlayerHandler() {
        RegisterCommands();
    }

    void OnMessage(ActorContext& ctx, Message msg) override {
        auto it = m_cmd_handlers.find(msg.cmd);
        if (it != m_cmd_handlers.end()) {
            it->second(ctx, msg);
        } else {
            LOG_WARN("PlayerHandler: unknown cmd=%s uid=%ld", msg.cmd.c_str(), msg.uid);
        }
    }

private:
    void RegisterCommands() {
        // ===== 纯本地命令 (80%) =====
        m_cmd_handlers["upgrade_building"] = [this](ActorContext& ctx, Message& msg) {
            CmdUpgradeBuilding(ctx, msg);
        };
        m_cmd_handlers["train_soldier"] = [this](ActorContext& ctx, Message& msg) {
            CmdTrainSoldier(ctx, msg);
        };
        m_cmd_handlers["claim_reward"] = [this](ActorContext& ctx, Message& msg) {
            CmdClaimReward(ctx, msg);
        };

        // ===== 需要调下游的命令 (20%) =====
        m_cmd_handlers["march_troops"] = [this](ActorContext& ctx, Message& msg) {
            CmdMarchTroops(ctx, msg);
        };
        m_cmd_handlers["create_alliance"] = [this](ActorContext& ctx, Message& msg) {
            CmdCreateAlliance(ctx, msg);
        };
    }

    // ----- 纯本地命令示例 -----

    void CmdUpgradeBuilding(ActorContext& ctx, Message& msg) {
        Uid uid = msg.uid;
        LOG_INFO("[uid=%ld] upgrade_building: processing", uid);

        // stub: 从 Redis 加载玩家数据（实际通过框架的 Redis 中间件）
        // auto player_data = redis->Get(uid);

        // stub: 业务逻辑 —— 检查资源、扣资源、升级
        int building_id = 1;    // TODO: parse from msg.payload
        int current_level = 5;  // TODO: from player data
        int cost_wood = 1000;

        // 检查资源够不够
        // if (player_data.wood < cost_wood) { return error; }

        // 扣资源、升级
        // player_data.wood -= cost_wood;
        // player_data.buildings[building_id].level++;

        // stub: 写回 Redis
        // redis->Set(uid, player_data);

        LOG_INFO("[uid=%ld] upgrade_building: success, building=%d level=%d→%d",
                 uid, building_id, current_level, current_level + 1);

        // 回包
        // 实际通过框架回给 user_linker
    }

    void CmdTrainSoldier(ActorContext& ctx, Message& msg) {
        LOG_INFO("[uid=%ld] train_soldier: processing", msg.uid);
        // stub: 扣资源 → 加入训练队列 → 设定时器
        LOG_INFO("[uid=%ld] train_soldier: success", msg.uid);
    }

    void CmdClaimReward(ActorContext& ctx, Message& msg) {
        LOG_INFO("[uid=%ld] claim_reward: processing", msg.uid);
        // stub: 检查奖励状态 → 发放奖励 → 标记已领取
        LOG_INFO("[uid=%ld] claim_reward: success", msg.uid);
    }

    // ----- 需要调下游的命令示例 -----

    void CmdMarchTroops(ActorContext& ctx, Message& msg) {
        Uid uid = msg.uid;
        LOG_INFO("[uid=%ld] march_troops: processing", uid);

        // 1. 本地逻辑：校验并扣兵
        // stub: check & deduct troops

        // 2. 调 game_server 创建行军对象
        Message gs_req = Message::MakeRequest("create_march", uid, msg.payload);

        ctx.CallService("game_server", std::move(gs_req), [uid](Message resp) {
            // 3. 回调：game_server 返回结果
            if (resp.headers["ret_code"] == "0") {
                LOG_INFO("[uid=%ld] march_troops: game_server confirmed", uid);
                // 更新本地行军表
                // 回包给客户端
            } else {
                LOG_ERROR("[uid=%ld] march_troops: game_server failed, rolling back", uid);
                // 回滚：恢复扣掉的兵
            }
        });
    }

    void CmdCreateAlliance(ActorContext& ctx, Message& msg) {
        Uid uid = msg.uid;
        LOG_INFO("[uid=%ld] create_alliance: processing", uid);

        // 1. 本地校验：玩家没有联盟、等级够
        // stub: check player state

        // 2. 调 ds_alliance 创建联盟
        Message alliance_req = Message::MakeRequest("do_create_alliance", uid, msg.payload);

        ctx.CallService("ds_alliance", std::move(alliance_req), [uid, &ctx](Message resp) {
            if (resp.headers["ret_code"] == "0") {
                LOG_INFO("[uid=%ld] create_alliance: alliance created, updating player", uid);
                // 3. 更新本地数据：设置 alliance_id
                // 4. 推送通知
                ctx.PushToClient(uid, R"({"event":"alliance_created"})");
            } else {
                LOG_ERROR("[uid=%ld] create_alliance: failed", uid);
            }
        });
    }

    std::unordered_map<std::string, CmdHandler> m_cmd_handlers;
};

// ============================================================
// ds_player Application
// ============================================================
class DsPlayerApp : public IApplication {
public:
    const char* Name() const override { return "ds_player"; }

    AppConfig Configure() override {
        AppConfig config;
        config.name = "ds_player";
        config.executor_type = ExecutorType::Actor;
        config.actor_config.actor_count = 1024;   // 按 uid 分片
        config.actor_config.worker_threads = 8;   // 主力服务，多线程
        return config;
    }

    IActorHandler* CreateHandler() override {
        m_handler = std::make_unique<PlayerHandler>();
        return m_handler.get();
    }

    // ====== 并行初始化：重启后恢复数据 ======
    std::vector<InitTask> GetInitTasks() override {
        std::vector<InitTask> tasks;

        // 示例：假设需要预加载 10000 个活跃玩家的数据
        // 每个任务加载一批玩家数据到内存缓存
        int total_players = 10000;
        int batch_size = 100;

        for (int offset = 0; offset < total_players; offset += batch_size) {
            tasks.push_back([offset, batch_size]() {
                // stub: 从 Redis/DB 批量加载玩家数据
                // auto keys = GetActivePlayerKeys(offset, batch_size);
                // for (auto& key : keys) {
                //     auto data = redis->MGet(key);
                //     PlayerCache::Instance().Put(key, data);
                // }

                // 模拟加载耗时
                ice_sleep_ms(1);
                LOG_DEBUG("Loaded players [%d, %d)", offset, offset + batch_size);
            });
        }

        // 也可以加载配置表、地图数据等
        tasks.push_back([]() {
            LOG_INFO("Loading game config tables...");
            // stub: load config
            ice_sleep_ms(5);
            LOG_INFO("Game config tables loaded");
        });

        tasks.push_back([]() {
            LOG_INFO("Loading map data...");
            // stub: load map
            ice_sleep_ms(5);
            LOG_INFO("Map data loaded");
        });

        return tasks;
    }

    void OnStart() override {
        // 监听来自 user_linker 的请求
        m_listener.Init("0.0.0.0", 9003);
        m_listener.SetCallbacks(
            [this](ConnId id, const char* data, size_t len) -> int {
                if (len < 4) return 0;
                uint32_t pkg_len = *(uint32_t*)data;
                if (len < 4 + pkg_len) return 0;

                std::string payload(data + 4, pkg_len);

                // TODO: 反序列化得到 cmd, uid 等字段
                // 简化示例：假设 payload 就是 JSON
                Message msg;
                msg.cmd = "upgrade_building";  // TODO: parse from payload
                msg.uid = 10001;               // TODO: parse from payload
                msg.payload = std::move(payload);

                // 按 uid 路由到 actor
                m_framework->Dispatch(msg.uid, std::move(msg));
                return 4 + pkg_len;
            },
            [](ConnId id, const std::string& ip, uint16_t port) {
                LOG_DEBUG("ds_player: upstream connected from %s:%u", ip.c_str(), port);
            },
            [](ConnId id) {
                LOG_DEBUG("ds_player: upstream disconnected");
            }
        );
        m_listener.Start();
        LOG_INFO("ds_player listening on 0.0.0.0:9003");
    }

    void OnStop() override {
        m_listener.Stop();
    }

    void SetFramework(Framework* fw) { m_framework = fw; }

private:
    TcpListener m_listener;
    std::unique_ptr<PlayerHandler> m_handler;
    Framework* m_framework = nullptr;
};

} // namespace ice
