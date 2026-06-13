#pragma once

#include "framework/core/framework.h"
#include "framework/core/actor.h"
#include "framework/net/tcp_listener.h"
#include "framework/util/logger.h"

#include <string>
#include <memory>
#include <unordered_map>
#include <vector>
#include <cstdlib>

namespace ice {

// ============================================================
// 地图对象
// ============================================================
enum class MapObjType : uint8_t {
    City = 1,
    Troop = 2,
    Resource = 3,
    Monster = 4,
};

struct MapPos {
    int32_t x = 0;
    int32_t z = 0;
};

struct MapObject {
    uint64_t obj_id = 0;
    MapObjType type = MapObjType::City;
    Uid owner_uid = 0;
    MapPos pos;
    int32_t hp = 100;
    // 行军相关
    MapPos dest;
    int64_t arrive_time = 0;  // 到达时间(unix timestamp ms), 0=静止
};

// ============================================================
// game_server Actor Handler
// 单 actor（整张地图就是一个 actor，EventLoop 语义）
// ============================================================
class GameServerHandler : public IActorHandler {
public:
    GameServerHandler() {
        InitMap();
    }

    void OnMessage(ActorContext& ctx, Message msg) override {
        if (msg.cmd == "__start_timers__") {
            // 框架定时器：每秒 tick
            ctx.SetInterval(1000, "tick");
            LOG_INFO("GameServer: tick timer registered (1s interval)");
        } else if (msg.cmd == "__timer__") {
            // 定时器到期，根据 callback_id 分发
            auto& cb = msg.headers["callback_id"];
            if (cb == "tick") {
                Tick(ctx);
            }
        } else if (msg.cmd == "create_march") {
            CmdCreateMarch(ctx, msg);
        } else if (msg.cmd == "cancel_march") {
            CmdCancelMarch(ctx, msg);
        } else if (msg.cmd == "query_map") {
            CmdQueryMap(ctx, msg);
        } else {
            LOG_WARN("GameServer: unknown cmd=%s", msg.cmd.c_str());
        }
    }

private:
    void InitMap() {
        // 初始化一些地图对象（stub）
        for (int i = 0; i < 20; ++i) {
            MapObject city;
            city.obj_id = NextObjId();
            city.type = MapObjType::City;
            city.owner_uid = 10001 + i;
            city.pos = {rand() % 120000, rand() % 120000};
            city.hp = 1000;
            m_objects[city.obj_id] = city;
            m_uid_city[city.owner_uid] = city.obj_id;
        }

        // 一些资源点
        for (int i = 0; i < 50; ++i) {
            MapObject res;
            res.obj_id = NextObjId();
            res.type = MapObjType::Resource;
            res.pos = {rand() % 120000, rand() % 120000};
            res.hp = 500;
            m_objects[res.obj_id] = res;
        }

        LOG_INFO("GameServer: map initialized, %zu objects", m_objects.size());
    }

    // ----- 创建行军 -----
    void CmdCreateMarch(ActorContext& ctx, Message& msg) {
        Uid uid = msg.uid;

        // 解析目标坐标（stub: 从 payload 中提取）
        // 实际应该解析 JSON，这里简化
        MapPos target = {rand() % 120000, rand() % 120000};

        // 创建行军对象
        MapObject troop;
        troop.obj_id = NextObjId();
        troop.type = MapObjType::Troop;
        troop.owner_uid = uid;

        // 起始位置 = 玩家城的位置
        auto city_it = m_uid_city.find(uid);
        if (city_it != m_uid_city.end()) {
            auto& city = m_objects[city_it->second];
            troop.pos = city.pos;
        }

        troop.dest = target;
        // 假设 5 秒后到达（实际按距离计算）
        troop.arrive_time = CurrentTimeMs() + 5000;
        troop.hp = 100;

        m_objects[troop.obj_id] = troop;
        m_marching[troop.obj_id] = uid;

        LOG_INFO("[sid=1] create_march: uid=%ld obj=%lu from(%d,%d) to(%d,%d) arrive_in=5s",
                 uid, troop.obj_id,
                 troop.pos.x, troop.pos.z,
                 troop.dest.x, troop.dest.z);

        // 回包给 ds_player
        // 实际通过框架的服务调用回包机制
    }

    // ----- 取消行军 -----
    void CmdCancelMarch(ActorContext& ctx, Message& msg) {
        Uid uid = msg.uid;
        // 找到该玩家的行军对象并移除
        for (auto it = m_marching.begin(); it != m_marching.end(); ++it) {
            if (it->second == uid) {
                uint64_t obj_id = it->first;
                m_objects.erase(obj_id);
                m_marching.erase(it);
                LOG_INFO("[sid=1] cancel_march: uid=%ld obj=%lu", uid, obj_id);
                break;
            }
        }
    }

    // ----- 查询地图区域 -----
    void CmdQueryMap(ActorContext& ctx, Message& msg) {
        // stub: 返回某区域内的对象列表
        int count = 0;
        for (auto& [id, obj] : m_objects) {
            // 简化：返回前 10 个
            if (++count > 10) break;
            LOG_DEBUG("  obj=%lu type=%d pos=(%d,%d) owner=%ld",
                     id, (int)obj.type, obj.pos.x, obj.pos.z, obj.owner_uid);
        }
        LOG_INFO("[sid=1] query_map: returned %d objects (total=%zu)", count, m_objects.size());
    }

    // ----- Tick: 检查行军到达 -----
    void Tick(ActorContext& ctx) {
        int64_t now = CurrentTimeMs();
        std::vector<uint64_t> arrived;

        for (auto& [obj_id, uid] : m_marching) {
            auto it = m_objects.find(obj_id);
            if (it == m_objects.end()) continue;

            if (it->second.arrive_time > 0 && now >= it->second.arrive_time) {
                arrived.push_back(obj_id);
            }
        }

        for (uint64_t obj_id : arrived) {
            auto& troop = m_objects[obj_id];
            Uid uid = m_marching[obj_id];

            LOG_INFO("[sid=1] troop_arrived: uid=%ld obj=%lu at(%d,%d)",
                     uid, obj_id, troop.dest.x, troop.dest.z);

            // 到达后的逻辑：
            // - 如果目标是敌方城池 → 触发战斗（调 battle_server）
            // - 如果目标是资源点 → 开始采集
            // - 这里简化：直接移除行军对象
            troop.pos = troop.dest;
            troop.arrive_time = 0;
            m_marching.erase(obj_id);

            // 通知 ds_player 行军完成
            ctx.PushToClient(uid, R"({"event":"march_arrived","obj_id":)" +
                            std::to_string(obj_id) + "}");
        }
    }

    uint64_t NextObjId() { return ++m_next_obj_id; }

    int64_t CurrentTimeMs() {
        auto now = std::chrono::steady_clock::now();
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
    }

    uint64_t m_next_obj_id = 0;
    std::unordered_map<uint64_t, MapObject> m_objects;           // obj_id → object
    std::unordered_map<Uid, uint64_t> m_uid_city;               // uid → city obj_id
    std::unordered_map<uint64_t, Uid> m_marching;               // marching obj_id → owner uid
};

// ============================================================
// game_server Application
// ============================================================
class GameServerApp : public IApplication {
public:
    const char* Name() const override { return "game_server"; }

    AppConfig Configure() override {
        AppConfig config;
        config.name = "game_server";
        config.executor_type = ExecutorType::Actor;
        // 关键：只有 1 个 actor（整张地图），1 个 worker
        // 等效于 EventLoop 单线程模型
        config.actor_config.actor_count = 1;
        config.actor_config.worker_threads = 1;
        return config;
    }

    IActorHandler* CreateHandler() override {
        m_handler = std::make_unique<GameServerHandler>();
        return m_handler.get();
    }

    void OnStart() override {
        // 监听来自 ds_player / 其他服务的请求
        m_listener.Init("0.0.0.0", 9004);
        m_listener.SetCallbacks(
            [this](ConnId id, const char* data, size_t len) -> int {
                if (len < 4) return 0;
                uint32_t pkg_len = *(uint32_t*)data;
                if (len < 4 + pkg_len) return 0;

                std::string payload(data + 4, pkg_len);

                Message msg;
                msg.payload = payload;
                // 简化解析
                if (payload.find("create_march") != std::string::npos) {
                    msg.cmd = "create_march";
                } else if (payload.find("cancel_march") != std::string::npos) {
                    msg.cmd = "cancel_march";
                } else if (payload.find("query_map") != std::string::npos) {
                    msg.cmd = "query_map";
                } else {
                    msg.cmd = "create_march";  // default
                }
                msg.uid = 10001;  // TODO: parse from payload

                // 所有消息都投递到 actor 0（唯一的 actor）
                m_framework->Dispatch(0, std::move(msg));
                return 4 + pkg_len;
            },
            [](ConnId id, const std::string& ip, uint16_t port) {
                LOG_INFO("game_server: upstream connected from %s:%u", ip.c_str(), port);
            },
            [](ConnId id) {
                LOG_DEBUG("game_server: upstream disconnected");
            }
        );
        m_listener.Start();

        // 用框架定时器：每秒 tick 一次，检查行军到达
        // 定时器到期后框架自动投递 __timer__ 消息到 actor 0
        // GameServerHandler::OnMessage 里处理
        m_framework->GetScheduler().DispatchToActor(0, Message{.cmd = "__start_timers__"});

        LOG_INFO("game_server listening on 0.0.0.0:9004 (single-thread EventLoop mode)");
    }

    void OnStop() override {
        m_listener.Stop();
    }

    void SetFramework(Framework* fw) { m_framework = fw; }

private:
    TcpListener m_listener;
    std::unique_ptr<GameServerHandler> m_handler;
    Framework* m_framework = nullptr;
};

} // namespace ice
