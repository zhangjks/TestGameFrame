# Ice Haven 服务端架构重构指南

## 1. 重构目标

### 当前痛点
- 70+ 服务各自重复实现框架代码（信号处理、线程管理、网络IO、生命周期）
- logic_control / user_session_mgr 作为中心节点，增加延迟且是单点瓶颈
- 业务代码和框架胶水混杂，手动多线程+锁，容易出并发 bug
- 新增服务/命令需要 copy-paste 大量样板代码

### 重构后的样子
- **统一框架**：所有服务共享一套进程骨架，业务只写业务
- **业务无锁**：通过执行模型保证，业务代码默认单线程执行
- **点对点通信**：去掉不必要的中间人，user_linker 直连 ds_player
- **ds_player 作为聚合根**：所有玩家操作的入口和编排者

---

## 2. 框架总体架构

```
┌───────────────────────────────────────────────────────────┐
│  Application Layer (业务)                                  │
│  - 注册命令处理函数                                        │
│  - 只操作本地状态，调用框架提供的 service_call 接口         │
│  - 无锁、无线程概念                                       │
├───────────────────────────────────────────────────────────┤
│  Middleware Layer (可插拔中间件)                            │
│  - NetIO: TCP / HTTP / WebSocket                          │
│  - Config: 本地文件 / ZooKeeper / 热更新                   │
│  - Registry: ZK 注册发现                                  │
│  - Metrics: 监控上报                                      │
│  - MQ: RabbitMQ consumer/producer                         │
│  - Timer: 定时器管理                                      │
│  - Redis: 数据存取                                        │
│  - Lock: 分布式锁客户端                                   │
├───────────────────────────────────────────────────────────┤
│  Framework Core (框架核心)                                 │
│  - 进程生命周期 (Init → Start → Run → Stop → Destroy)     │
│  - 执行模型 (Actor / EventLoop / Consumer)                │
│  - Worker 线程池调度                                      │
│  - 信号处理、优雅退出                                     │
│  - 健康检查、启动完成标记                                  │
└───────────────────────────────────────────────────────────┘
```

### 2.1 执行模型

框架提供三种执行模型，业务选择其一，框架保证**业务代码永远不会被并发调用**：

| 执行模型 | 适用场景 | 无锁原理 | 典型服务 |
|----------|---------|----------|---------|
| **Actor** | 按 key 分片的请求处理 | 同一 actor 同一时刻只有一个线程执行 | ds_player, ds_alliance, mail |
| **EventLoop** | 共享状态的事件驱动 | 逻辑全在一个线程里 | game_server |
| **Consumer** | MQ 消息消费 | 每条消息独立处理 | 旧 logic_control 的编排部分 |

### 2.2 Actor 模型详解（ds_player 使用）

```
                    ┌─────────────────────────┐
  网络消息进来 ──→  │  Router (框架层)         │
                    │  按 uid hash → actor_id │
                    └────────┬────────────────┘
                             │
              ┌──────────────┼──────────────────┐
              ▼              ▼                   ▼
        ┌──────────┐  ┌──────────┐       ┌──────────┐
        │ Actor[0] │  │ Actor[1] │  ...  │ Actor[N] │
        │ mailbox  │  │ mailbox  │       │ mailbox  │
        └────┬─────┘  └────┬─────┘       └────┬─────┘
             │              │                   │
    ┌────────┴────────┐     │                   │
    │  Worker Pool     │ (线程池取 actor 执行)
    │  Thread 0        │
    │  Thread 1        │
    │  ...             │
    └──────────────────┘

  保证：同一个 Actor 同一时刻只有一个线程在执行其 mailbox 中的消息
  业务代码（Lua/C++）在 Actor 内执行，天然无锁
```

### 2.3 框架接口设计

```cpp
// ===== 框架核心接口 =====

class IApplication {
public:
    virtual void Configure(Framework& fw) = 0;  // 配置中间件和执行模型
    virtual void OnStart() {}                    // 启动回调
    virtual void OnStop() {}                     // 停止回调
};

class Framework {
public:
    // 中间件
    template<typename T, typename... Args>
    T& UseMiddleware(Args&&... args);

    // 执行模型
    void UseExecutor(ExecutorType type, ExecutorConfig config);

    // 服务间调用（异步，框架负责路由和回调）
    void RegisterServiceHandler(const std::string& cmd, Handler handler);
    Future<Response> CallService(const std::string& service, const Message& msg);

    // 启动
    void Run();
};

// ===== 中间件接口 =====

class IMiddleware {
public:
    virtual int Init(const Json::Value& config) = 0;
    virtual int Start() = 0;
    virtual void Stop() = 0;
    virtual void Update() {}  // 可选的周期更新
};

// ===== 业务接口 (Actor 模式) =====

class IActorHandler {
public:
    // 框架保证同一 actor_id 的 OnMessage 不会并发调用
    virtual void OnMessage(ActorContext& ctx, const Message& msg) = 0;
    virtual void OnTimer(ActorContext& ctx, TimerId id) {}
};

// ActorContext 提供给业务的操作接口
class ActorContext {
public:
    // 调用其他服务（异步，结果通过回调回到本 actor）
    void CallService(const std::string& service, const Message& msg,
                     std::function<void(const Response&)> callback);

    // 设置定时器
    TimerId SetTimer(uint64_t delay_ms, bool repeat = false);

    // 推送消息给客户端
    void PushToClient(uint64_t uid, const PushData& data);

    // 获取本 actor 的本地状态（业务自己管理）
    template<typename T> T& GetState();
};
```

---

## 3. 服务重新设计

### 3.1 新的服务拓扑

```
                    ┌──────────┐
                    │  Client  │
                    └────┬─────┘
                         │ TCP (加密+压缩)
                         ▼
              ┌─────────────────────┐
              │    user_linker      │
              │  (网关/连接管理)     │
              │                     │
              │  职责：              │
              │  - 管理客户端TCP连接 │
              │  - 加解密/压缩       │
              │  - 路由请求          │
              │  - 推送下行包        │
              └───┬──────────┬──────┘
                  │          │
        登录请求  │          │ 游戏请求（全部按uid路由）
                  ▼          ▼
        ┌──────────────┐  ┌──────────────────────────┐
        │ login_center │  │      ds_player            │
        │  (认证服务)   │  │  (玩家域 - 聚合根)        │
        │              │  │                          │
        │  职责：       │  │  职责：                   │
        │  - 账号验证   │  │  - 处理所有玩家命令       │
        │  - Token签发  │  │  - 玩家数据读写(Redis)    │
        │  - 角色创建   │  │  - 编排下游服务调用       │
        │  - 返回服务器 │  │  - 推包回 user_linker    │
        │    分配信息   │  │                          │
        └──────────────┘  └──┬───────┬───────┬───────┘
                             │       │       │
                             ▼       ▼       ▼
                       game_server  ds_alliance  mail_proxy ...
```

### 3.2 去掉的服务

| 去掉的服务 | 原因 | 职责去向 |
|-----------|------|---------|
| logic_control | 80%是转发，20%编排 | 路由下沉到 user_linker；编排下沉到 ds_player |
| user_session_mgr | 重复维护在线状态 | user_linker 自己维护在线用户索引 |

### 3.3 通信模式变化

```
=== 之前（请求链路）===
Client → user_linker → logic_control → ds_player → logic_control → user_linker → Client
                                          ↓
                                    game_server

=== 之后 ===
Client → user_linker → ds_player → user_linker → Client
                           ↓
                     game_server (ds_player 自己调用)


=== 之前（推送链路）===
ds_player → user_session_mgr → user_linker → Client

=== 之后 ===
ds_player → user_linker → Client（直推，按 uid 路由到对应 linker）
```

---

## 4. user_linker 重构设计

### 4.1 定位
纯网关服务，不含业务逻辑。职责边界清晰：

```
对外（Client侧）：
  - 管理 TCP 长连接
  - 加解密（RC4）、压缩（gzip）
  - Protobuf 编解码（ClientRequest/ClientResponse）
  - 连接保活/超时断开

对内（Backend侧）：
  - 请求路由：login 命令 → login_center，其他 → ds_player
  - 推包接收：后端服务发来的推包 → 找到对应 uid 的连接 → 下发
  - 在线索引：维护 uid → connection 映射（支持单播和群播）
```

### 4.2 执行模型选择

user_linker 适合 **EventLoop** 模型：

```
原因：
  - 它管理全局连接池（共享状态）
  - 不做业务计算，只做 IO 转发
  - libevent 天然是 event loop

结构：
  IO线程 (libevent): 收发 TCP 数据
  逻辑线程 (EventLoop): 路由决策、连接管理、在线索引维护
  下行线程: 接收后端推包，投递到逻辑线程
```

### 4.3 路由规则（极简）

```cpp
// 路由逻辑：只有两条规则
RouteTarget UserLinker::Route(const ClientRequest& req) {
    if (req.service_type() == SERVICE_TYPE_LOGIN) {
        return RouteToLoginCenter();  // 登录走 login_center
    }
    // 其他所有请求，按 uid 路由到 ds_player
    return RouteToDsPlayer(req.uid());
}
```

### 4.4 在线索引（取代 user_session_mgr）

```cpp
// user_linker 自己维护的在线用户索引
class OnlineIndex {
    // 核心映射
    std::unordered_map<uint64_t, ConnHandle*> m_uid_to_conn;  // uid → 连接

    // 群播索引
    std::unordered_map<uint64_t, std::unordered_set<uint64_t>> m_sid_to_uids;
    std::unordered_map<uint64_t, std::unordered_set<uint64_t>> m_aid_to_uids;

public:
    void OnUserLogin(uint64_t uid, uint64_t sid, uint64_t aid, ConnHandle* conn);
    void OnUserLogout(uint64_t uid);

    // 单播
    ConnHandle* GetConn(uint64_t uid);

    // 群播
    std::vector<ConnHandle*> GetConnsBySid(uint64_t sid);
    std::vector<ConnHandle*> GetConnsByAid(uint64_t aid);
};
```

### 4.5 推送接口

后端服务（ds_player 等）推包给客户端时，直接发给 user_linker：

```
推送消息格式：
{
    "push_type": "uid" | "sid" | "aid",
    "target": 12345,
    "except_uids": [111, 222],  // 可选，排除列表
    "data": <序列化的推送内容>
}

user_linker 收到后：
  - push_type=uid → 查 m_uid_to_conn 直接推
  - push_type=sid → 查 m_sid_to_uids 广播
  - push_type=aid → 查 m_aid_to_uids 广播
```

---

## 5. login_center 重构设计

### 5.1 定位
无状态认证服务。处理登录、注册、账号绑定，签发 token，返回服务器分配信息。

### 5.2 执行模型选择

login_center 适合 **Actor** 模型（按 device_id 或 account_key 分片）：

```
原因：
  - 登录请求之间互相独立
  - 需要调用外部服务（account DB, lock_svr）等待回包
  - Actor 挂起等回包不影响其他请求

分片策略：
  - 按 device_id hash 分片
  - 同一设备的并发登录请求串行处理（避免竞态）
```

### 5.3 简化后的登录流程

```
Client → user_linker → login_center:

Step 1: 验证参数（platform, version, device_id, account_key）
Step 2: 查询账号数据（调 account DB）
Step 3: 判定状态（新用户/老用户/封号等）
Step 4: 新用户 → 分配 sid → 创建角色
        老用户 → 获取 uid/sid
Step 5: 签发 session_token
Step 6: 返回 {uid, sid, token, server_info}

Client 拿到结果后：
  → 带着 token 发游戏请求给 user_linker
  → user_linker 验证 token 后路由到 ds_player
```

### 5.4 与 user_linker 的交互

```
之前：login_center 和 user_linker 强耦合（共享连接状态）
之后：完全解耦

user_linker:
  1. 收到 login 请求 → 转发给 login_center
  2. login_center 返回 {uid, sid, aid, token}
  3. user_linker 本地绑定 uid ↔ connection
  4. 更新在线索引（OnUserLogin）
  5. 后续请求携带 token，user_linker 本地验证后直接路由到 ds_player
```

---

## 6. ds_player 重构设计

### 6.1 定位
**玩家域聚合根**。所有玩家命令的入口和编排者。

### 6.2 执行模型选择

Actor 模型，**按 uid 分片**：

```
每个 uid 是一个逻辑 actor：
  - 同一玩家的请求严格串行（无并发问题）
  - 不同玩家的请求并行处理（高吞吐）
  - Actor 内部可挂起等待下游回包（协程/回调）
```

### 6.3 Lua 层改造

当前 ds_player 的 Lua 已经接近 Actor 模型（每个请求在独立 VM 线程处理，按 uid 路由）。主要改造点：

```lua
-- 当前：ds_player 只能本地处理，不能主动调下游
-- 改造后：支持 service_call 异步调用

function Cmd_march_troops.ProcessCmd(process_cache)
    local uid = process_cache.user_db.m_player.m_uid
    local troops = process_cache.request_data.request.param.troops

    -- 1. 本地逻辑：扣兵、校验
    local ok = Troop_logic.DeductTroops(process_cache, troops)
    if not ok then
        process_cache.ret_info.ret_code = RetCodeDef.NotEnoughTroop
        return
    end

    -- 2. 调用 game_server（框架提供的异步接口，协程挂起等回包）
    local result = service_call("game_server", {
        cmd = "create_march",
        uid = uid,
        troops = troops,
        target = process_cache.request_data.request.param.target
    })

    -- 3. 处理结果
    if result.ret_code ~= 0 then
        -- 回滚
        Troop_logic.RestoreTroops(process_cache, troops)
        process_cache.ret_info.ret_code = result.ret_code
        return
    end

    -- 4. 更新本地数据
    process_cache.user_db.m_march:AddMarch(result.march_info)
end
```

### 6.4 框架为 Lua 提供的接口

```lua
-- 框架注入到 Lua 环境的接口

-- 同步调用其他服务（内部挂起协程，业务感知为同步）
-- 框架保证：挂起期间不会有其他请求进入同一 actor
local result = service_call(service_name, request_data)

-- 推送给客户端
push_to_client(uid, push_data)
push_to_sid(sid, push_data, except_uids)
push_to_aid(aid, push_data, except_uids)

-- 定时器（在本 actor 上下文中回调）
set_timer(delay_ms, callback)
set_repeat_timer(interval_ms, callback)
```

### 6.5 ds_player 调用下游服务的场景

```
┌─────────────────────────────────────────────────────────────┐
│  ds_player (Actor per uid)                                   │
│                                                             │
│  收到命令 → 本地处理 → 需要下游？                             │
│                            │                                │
│              ┌─────────────┼─────────────────┐              │
│              ▼             ▼                 ▼              │
│        game_server    ds_alliance      mail_proxy          │
│        (地图操作)      (联盟操作)       (发邮件)            │
│                                                             │
│  框架保证：                                                  │
│  - 调用下游时 actor 挂起，不处理该 uid 的其他请求             │
│  - 下游回包后恢复执行，继续后续逻辑                          │
│  - 业务代码看起来是同步的直线逻辑                            │
└─────────────────────────────────────────────────────────────┘
```

### 6.6 命令字注册（取代 logic_control 的 cmd_def.json）

```lua
-- ds_player 内部的命令注册表
-- 直接在 ds_player 里，不需要外部编排器

Cmd_registry = {
    -- 纯本地命令（80%）
    ["upgrade_building"]    = {handler = Cmd_upgrade_building.ProcessCmd},
    ["train_soldier"]       = {handler = Cmd_train_soldier.ProcessCmd},
    ["claim_reward"]        = {handler = Cmd_claim_reward.ProcessCmd},

    -- 需要调下游的命令（20%）
    ["march_troops"]        = {handler = Cmd_march_troops.ProcessCmd},
    ["create_alliance"]     = {handler = Cmd_create_alliance.ProcessCmd},
    ["alliance_donate"]     = {handler = Cmd_alliance_donate.ProcessCmd},
}

-- 不需要区分"哪些命令走 logic_control 编排"
-- 因为所有命令都在 ds_player 内部处理，需要调下游就调
```

---

## 7. 完整请求链路示例

### 7.1 登录流程

```
Client                  user_linker              login_center           Redis/AccountDB
  │                         │                         │                      │
  │─── LoginReq ──────────→│                         │                      │
  │   (device_id,platform)  │── route(login) ───────→│                      │
  │                         │                         │── query account ────→│
  │                         │                         │←── account data ─────│
  │                         │                         │                      │
  │                         │                         │  [判定: 新用户/老用户]
  │                         │                         │                      │
  │                         │←── {uid,sid,token} ─────│                      │
  │                         │                         │                      │
  │                         │  [绑定 uid↔conn]        │                      │
  │                         │  [更新在线索引]          │                      │
  │                         │                         │                      │
  │←── LoginResp ───────────│                         │                      │
  │   (uid,sid,token,       │                         │                      │
  │    server_info)         │                         │                      │
```

### 7.2 普通游戏请求（纯本地）

```
Client              user_linker            ds_player              Redis
  │                     │                      │                    │
  │── GameReq ─────────→│                      │                    │
  │  (token,cmd=        │── route(uid) ───────→│                    │
  │   upgrade_building) │                      │── get user data ──→│
  │                     │                      │←── user data ──────│
  │                     │                      │                    │
  │                     │                      │ [升级建筑:          │
  │                     │                      │  检查资源/扣资源/   │
  │                     │                      │  更新建筑等级]      │
  │                     │                      │                    │
  │                     │                      │── save changes ───→│
  │                     │                      │←── ack ────────────│
  │                     │←── Response ─────────│                    │
  │←── GameResp ────────│                      │                    │
```

### 7.3 需要调下游的请求

```
Client          user_linker         ds_player          game_server
  │                 │                    │                   │
  │── march ───────→│                    │                   │
  │                 │── route(uid) ─────→│                   │
  │                 │                    │ [扣兵/校验]        │
  │                 │                    │                   │
  │                 │                    │── create_march ──→│
  │                 │                    │  (service_call)   │
  │                 │                    │                   │ [创建行军对象]
  │                 │                    │                   │ [设到达定时器]
  │                 │                    │←── march_info ────│
  │                 │                    │                   │
  │                 │                    │ [更新本地行军表]    │
  │                 │←── Response ───────│                   │
  │←── GameResp ────│                    │                   │
```

### 7.4 推送（ds_player → 客户端）

```
ds_player                        user_linker              Client
  │                                   │                      │
  │  [定时器触发/事件发生]              │                      │
  │  [需要通知玩家]                    │                      │
  │                                   │                      │
  │── push(uid=123, data) ───────────→│                      │
  │                                   │ [查 uid→conn]         │
  │                                   │── TCP push ─────────→│
  │                                   │                      │
  │  [群推: 通知整个联盟]              │                      │
  │── push(aid=456, data) ──────────→│                      │
  │                                   │ [查 aid→uids→conns]  │
  │                                   │── TCP push ────────→│(多个)
```

---

## 8. 框架实现要点

### 8.1 Actor 调度器

```cpp
class ActorScheduler {
    // Actor 池
    std::vector<std::unique_ptr<ActorSlot>> m_actors;

    // 就绪队列（有消息待处理的 actor）
    ConcurrentQueue<ActorId> m_ready_queue;

    // Worker 线程池
    std::vector<std::thread> m_workers;

public:
    void Dispatch(ActorId id, Message msg) {
        auto& slot = m_actors[id];
        slot->mailbox.push(std::move(msg));

        // 如果 actor 当前没在运行，放入就绪队列
        if (slot->state.compare_exchange(IDLE, QUEUED)) {
            m_ready_queue.push(id);
        }
    }

    // Worker 线程主循环
    void WorkerLoop() {
        while (!m_stop) {
            ActorId id = m_ready_queue.pop();  // 阻塞等待
            auto& slot = m_actors[id];
            slot->state = RUNNING;

            // 执行 actor 的消息（批量处理 mailbox 中的消息）
            while (auto msg = slot->mailbox.try_pop()) {
                slot->handler->OnMessage(slot->context, *msg);
            }

            slot->state = IDLE;

            // 如果执行期间又有新消息进来，重新入队
            if (!slot->mailbox.empty()) {
                if (slot->state.compare_exchange(IDLE, QUEUED)) {
                    m_ready_queue.push(id);
                }
            }
        }
    }
};
```

### 8.2 协程支持（Lua service_call）

```
ds_player 的 Lua Actor 需要支持 "调用下游等回包" 而不阻塞线程：

方案：Lua 协程 (coroutine)

当 Lua 调用 service_call() 时：
  1. C++ 层发送请求给目标服务
  2. 将当前协程挂起 (coroutine.yield)
  3. Worker 线程释放，去处理其他 Actor
  4. 目标服务回包 → 投递到该 Actor 的 mailbox
  5. Actor 被重新调度 → 恢复协程 (coroutine.resume)
  6. Lua 代码继续执行，拿到返回值

关键保证：
  - 挂起期间该 Actor 不接受新消息（串行语义不变）
  - 或者：挂起期间允许新消息排队，但不执行（等当前请求完成）
```

### 8.3 中间件热插拔

```cpp
// 中间件注册方式
class DsPlayerApp : public IApplication {
    void Configure(Framework& fw) override {
        // 中间件按需加载
        fw.UseMiddleware<ZkRegistry>("../conf/zk.json");
        fw.UseMiddleware<TcpServer>(port);        // 接收 user_linker 的请求
        fw.UseMiddleware<ServiceClient>();         // 调用下游服务
        fw.UseMiddleware<RedisClient>("../conf/redis.json");
        fw.UseMiddleware<MetricsReporter>();
        fw.UseMiddleware<TimerManager>();

        // 执行模型
        fw.UseExecutor(ExecutorType::Actor, {
            .shard_key = "uid",
            .actor_count = 1024,        // actor 槽位数
            .worker_threads = 8,
            .lua_vm_per_worker = true   // 每个 worker 一个 Lua VM
        });
    }
};
```

---

## 9. 迁移计划

### Phase 1: 搭建框架骨架（1-2周）

```
目标：框架能跑起来，能处理简单的 echo 请求

交付物：
  - Framework Core: 生命周期、信号处理、Worker 池、Actor 调度器
  - Middleware: TcpServer (基于 libevent)、基础 Config 加载
  - 示例 Application: echo 服务
```

### Phase 2: user_linker（1-2周）

```
目标：新 user_linker 能接受客户端连接，路由请求

内容：
  - 客户端 TCP 连接管理（libevent）
  - 加解密 / 压缩 / protobuf 编解码
  - 路由：login → login_center，其他 → ds_player (按uid)
  - 在线索引（uid/sid/aid → conn）
  - 推包下发接口
```

### Phase 3: login_center（1周）

```
目标：新 login_center 基于框架

内容：
  - Actor 模型（按 device_id 分片）
  - 登录状态机、账号查询、角色创建
  - 签发 token 返回 uid/sid
```

### Phase 4: ds_player（2-3周）

```
目标：新 ds_player 基于框架，支持 service_call

内容：
  - Actor 调度 + Lua VM 管理
  - Lua 命令处理复用
  - 新增 service_call 协程接口
  - 推包直发 user_linker
```

---

## 10. 注意事项

### 10.1 数据一致性
- ds_player 调下游时如果挂起后崩溃，需要考虑回滚
- 建议：关键操作采用"先预扣→调下游→确认/回滚"模式

### 10.2 性能验证
- 新框架的 Actor 调度开销需要 benchmark
- Lua 协程挂起/恢复的开销需要验证
