#pragma once

#include "types.h"
#include "message.h"
#include "middleware.h"
#include "actor_scheduler.h"

#include <string>
#include <vector>
#include <memory>
#include <functional>

namespace ice {

// 应用配置
struct AppConfig {
    std::string name;
    std::string config_path = "../conf/";

    // 执行模型
    ExecutorType executor_type = ExecutorType::Actor;
    ActorSchedulerConfig actor_config;
};

// 初始化任务（并行加载用）
using InitTask = std::function<void()>;

// 应用接口 —— 每个服务实现这个
class IApplication {
public:
    virtual ~IApplication() = default;
    virtual const char* Name() const = 0;
    virtual AppConfig Configure() = 0;
    virtual IActorHandler* CreateHandler() = 0;
    virtual void OnStart() {}
    virtual void OnStop() {}

    // 返回需要并行执行的初始化任务列表
    // 框架会用 worker 线程池并行跑这些任务，全部完成后才开始接收请求
    virtual std::vector<InitTask> GetInitTasks() { return {}; }
};

// 框架主类
class Framework {
public:
    Framework() = default;
    ~Framework() = default;

    // 注册中间件
    void AddMiddleware(std::unique_ptr<IMiddleware> mw);

    // 获取中间件
    template <typename T>
    T* GetMiddleware() {
        for (auto& mw : m_middlewares) {
            T* ptr = dynamic_cast<T*>(mw.get());
            if (ptr) return ptr;
        }
        return nullptr;
    }

    // 启动框架（阻塞直到收到停止信号）
    int Run(IApplication* app);

    // 并行执行初始化任务（Init 阶段调用，此时还没接受请求）
    void RunInitTasks(const std::vector<InitTask>& tasks, int concurrency);

    // 停止
    void Shutdown();

    // 投递消息到本地 actor
    void Dispatch(int64_t key, Message msg);

    // 获取调度器
    ActorScheduler& GetScheduler() { return m_scheduler; }

private:
    void SetupSignals();

    IApplication* m_app = nullptr;
    ActorScheduler m_scheduler;
    std::vector<std::unique_ptr<IMiddleware>> m_middlewares;
    bool m_running = false;
};

} // namespace ice
