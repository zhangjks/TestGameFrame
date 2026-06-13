#include "framework.h"
#include "../util/logger.h"
#include "../util/platform.h"

#include <atomic>
#include <csignal>
#include <thread>
#include <vector>

namespace ice {

static std::atomic<bool> g_stop_flag{false};

static void SignalHandler(int sig) {
    LOG_INFO("Received signal %d, shutting down...", sig);
    g_stop_flag = true;
}

void Framework::SetupSignals() {
    signal(SIGINT, SignalHandler);
    signal(SIGTERM, SignalHandler);
#ifdef ICE_PLATFORM_LINUX
    signal(SIGQUIT, SignalHandler);
    signal(SIGPIPE, SIG_IGN);
#endif
}

void Framework::AddMiddleware(std::unique_ptr<IMiddleware> mw) {
    m_middlewares.push_back(std::move(mw));
}

void Framework::RunInitTasks(const std::vector<InitTask>& tasks, int concurrency) {
    if (tasks.empty()) return;

    LOG_INFO("Running %zu init tasks with %d threads...", tasks.size(), concurrency);
    auto start_time = std::chrono::steady_clock::now();

    // 任务队列索引
    std::atomic<size_t> task_idx{0};
    std::atomic<size_t> done_count{0};
    size_t total = tasks.size();

    // 启动 worker 线程并行消费任务
    std::vector<std::thread> workers;
    for (int i = 0; i < concurrency; ++i) {
        workers.emplace_back([&tasks, &task_idx, &done_count, total, i]() {
            while (true) {
                size_t idx = task_idx.fetch_add(1);
                if (idx >= total) break;
                tasks[idx]();
                size_t finished = done_count.fetch_add(1) + 1;
                if (finished % 100 == 0 || finished == total) {
                    LOG_INFO("Init progress: %zu/%zu", finished, total);
                }
            }
        });
    }

    for (auto& t : workers) t.join();

    auto elapsed = std::chrono::steady_clock::now() - start_time;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    LOG_INFO("Init tasks done: %zu tasks in %lld ms", total, (long long)ms);
}

int Framework::Run(IApplication* app) {
    m_app = app;

    // 配置
    auto config = app->Configure();
    Logger::Instance().SetName(config.name);
    LOG_INFO("=== %s starting ===", config.name.c_str());

    // 信号
    SetupSignals();

    // 初始化中间件
    for (auto& mw : m_middlewares) {
        LOG_INFO("Init middleware: %s", mw->Name());
        if (mw->Init(config.config_path) != 0) {
            LOG_ERROR("Failed to init middleware: %s", mw->Name());
            return -1;
        }
    }

    // 启动中间件（网络 bind+listen 在这里，占住端口）
    // 连接进来排在内核 backlog 里，但 IO 线程还没 accept
    for (auto& mw : m_middlewares) {
        LOG_INFO("Start middleware: %s", mw->Name());
        if (mw->Start() != 0) {
            LOG_ERROR("Failed to start middleware: %s", mw->Name());
            return -1;
        }
    }

    // ====== 并行初始化阶段 ======
    // 端口已 listen，上游不会 connection refused
    // 但 Actor 调度器还没启动 → 请求不会被消费
    // 用 worker 线程并行恢复数据
    auto init_tasks = app->GetInitTasks();
    if (!init_tasks.empty()) {
        RunInitTasks(init_tasks, config.actor_config.worker_threads);
    }

    // 初始化调度器
    auto* handler = app->CreateHandler();
    m_scheduler.Init(config.actor_config, handler);

    // 启动调度器（从这里开始处理请求）
    m_scheduler.Start();

    // 应用启动回调（业务额外的启动逻辑）
    app->OnStart();

    LOG_INFO("=== %s started successfully ===", config.name.c_str());
    m_running = true;

    // 主循环
    while (!g_stop_flag) {
        for (auto& mw : m_middlewares) {
            mw->Update();
        }
        ice_sleep_ms(10);
    }

    // 停止
    LOG_INFO("=== %s stopping ===", config.name.c_str());
    m_running = false;
    app->OnStop();
    m_scheduler.Stop();

    for (auto it = m_middlewares.rbegin(); it != m_middlewares.rend(); ++it) {
        (*it)->Stop();
    }

    LOG_INFO("=== %s stopped ===", config.name.c_str());
    return 0;
}

void Framework::Shutdown() {
    g_stop_flag = true;
}

void Framework::Dispatch(int64_t key, Message msg) {
    m_scheduler.Dispatch(key, std::move(msg));
}

} // namespace ice
