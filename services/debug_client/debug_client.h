#pragma once

#include "framework/core/message.h"
#include "framework/net/tcp_listener.h"
#include "framework/util/platform.h"
#include "framework/util/logger.h"

#include <string>
#include <vector>
#include <functional>
#include <thread>
#include <atomic>
#include <mutex>
#include <random>
#include <chrono>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace ice {

// ============================================================
// 简易 TCP 客户端（连接到服务端）
// ============================================================
class TcpClient {
public:
    int Connect(const std::string& ip, uint16_t port) {
#ifdef ICE_PLATFORM_WINDOWS
        static bool wsa_init = false;
        if (!wsa_init) { WSADATA w; WSAStartup(MAKEWORD(2,2), &w); wsa_init = true; }
#endif
        m_fd = (int)socket(AF_INET, SOCK_STREAM, 0);
        if (m_fd < 0) return -1;

        struct sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        inet_pton(AF_INET, ip.c_str(), &addr.sin_addr);

        if (connect(m_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
            LOG_ERROR("Connect failed: %s:%u", ip.c_str(), port);
            return -1;
        }
        return 0;
    }

    void Close() {
        if (m_fd >= 0) {
#ifdef ICE_PLATFORM_WINDOWS
            closesocket(m_fd);
#else
            close(m_fd);
#endif
            m_fd = -1;
        }
    }

    // 发送: 4字节长度头 + payload
    int Send(const std::string& payload) {
        uint32_t len = (uint32_t)payload.size();
        if (::send(m_fd, (const char*)&len, 4, 0) != 4) return -1;
        if (::send(m_fd, payload.c_str(), (int)len, 0) != (int)len) return -1;
        return 0;
    }

    // 接收一个完整包（阻塞）
    std::string Recv(int timeout_ms = 3000) {
        // 设置超时
#ifdef ICE_PLATFORM_WINDOWS
        DWORD tv = timeout_ms;
        setsockopt(m_fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
#else
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        setsockopt(m_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
        // 读长度头
        uint32_t len = 0;
        int n = recv(m_fd, (char*)&len, 4, MSG_WAITALL);
        if (n != 4) return "";

        // 读 payload
        std::string buf(len, '\0');
        n = recv(m_fd, buf.data(), (int)len, MSG_WAITALL);
        if (n != (int)len) return "";
        return buf;
    }

    int Fd() const { return m_fd; }

private:
    int m_fd = -1;
};

// ============================================================
// 命令构建器
// ============================================================
struct CmdPacket {
    std::string cmd;
    int64_t uid = 0;
    std::string params;  // JSON 参数

    std::string Serialize() const {
        // 简单 JSON 格式
        return R"({"cmd":")" + cmd +
               R"(","uid":)" + std::to_string(uid) +
               R"(,"params":)" + (params.empty() ? "{}" : params) + "}";
    }
};

// ============================================================
// Bot 行为配置
// ============================================================
struct BotAction {
    std::string cmd;
    std::string params;
    int weight = 1;                     // 随机权重
    int min_interval_ms = 1000;         // 最小间隔
    int max_interval_ms = 5000;         // 最大间隔
    std::string trigger_on_response;    // 收到某个回包后触发（空=定时触发）
};

struct BotConfig {
    std::vector<BotAction> actions;
    int think_min_ms = 500;     // 两次操作间最小间隔
    int think_max_ms = 3000;    // 两次操作间最大间隔
};

// ============================================================
// 调试客户端
// ============================================================
class DebugClient {
public:
    struct Config {
        std::string server_ip = "127.0.0.1";
        uint16_t server_port = 9003;
        int64_t default_uid = 10001;
        std::string mode = "debug";     // debug | stress | bot
        int stress_user_count = 1;
        std::string script_file;        // 命令脚本文件
        std::string bot_config_file;    // bot 配置文件
    };

    int Run(const Config& cfg) {
        m_config = cfg;

        if (cfg.mode == "debug") {
            return RunDebugMode();
        } else if (cfg.mode == "stress") {
            return RunStressMode();
        } else if (cfg.mode == "bot") {
            return RunBotMode();
        }
        LOG_ERROR("Unknown mode: %s", cfg.mode.c_str());
        return -1;
    }

private:
    // ============================================================
    // Debug 模式：交互式命令行
    // ============================================================
    int RunDebugMode() {
        TcpClient client;
        if (client.Connect(m_config.server_ip, m_config.server_port) != 0) {
            LOG_ERROR("Cannot connect to server");
            return -1;
        }
        LOG_INFO("Connected to %s:%u as uid=%ld",
                 m_config.server_ip.c_str(), m_config.server_port, m_config.default_uid);
        LOG_INFO("Commands: <cmd> [json_params]  |  :quit  |  :uid <new_uid>");
        LOG_INFO("Example:  upgrade_building {\"building_id\":1}");

        // 后台接收回包的线程
        std::atomic<bool> running{true};
        std::thread recv_thread([&client, &running]() {
            while (running) {
                std::string resp = client.Recv(500);
                if (!resp.empty()) {
                    printf("\n  <- %s\n> ", resp.c_str());
                    fflush(stdout);
                }
            }
        });

        // 主循环：读用户输入
        char line[4096];
        while (true) {
            printf("> ");
            fflush(stdout);
            if (!fgets(line, sizeof(line), stdin)) break;

            std::string input(line);
            // 去掉换行
            while (!input.empty() && (input.back() == '\n' || input.back() == '\r'))
                input.pop_back();
            if (input.empty()) continue;

            if (input == ":quit" || input == ":q") break;

            if (input.substr(0, 4) == ":uid") {
                m_config.default_uid = std::stoll(input.substr(5));
                LOG_INFO("Switched to uid=%ld", m_config.default_uid);
                continue;
            }

            // 解析: cmd [json_params]
            CmdPacket pkt;
            pkt.uid = m_config.default_uid;
            size_t space = input.find(' ');
            if (space == std::string::npos) {
                pkt.cmd = input;
            } else {
                pkt.cmd = input.substr(0, space);
                pkt.params = input.substr(space + 1);
            }

            std::string data = pkt.Serialize();
            if (client.Send(data) != 0) {
                LOG_ERROR("Send failed");
                break;
            }
            printf("  -> %s\n", data.c_str());
        }

        running = false;
        recv_thread.join();
        client.Close();
        return 0;
    }

    // ============================================================
    // Stress 模式：多用户按脚本顺序发命令
    // ============================================================
    int RunStressMode() {
        // 加载命令脚本
        auto script = LoadScript(m_config.script_file);
        if (script.empty()) {
            // 默认脚本
            script = {
                {"upgrade_building", R"({"building_id":1})"},
                {"train_soldier", R"({"type":1,"count":100})"},
                {"claim_reward", R"({"reward_id":1})"},
            };
        }

        int user_count = m_config.stress_user_count;
        LOG_INFO("Stress mode: %d users, %zu commands each", user_count, script.size());

        auto start_time = std::chrono::steady_clock::now();
        std::atomic<int> total_sent{0};
        std::atomic<int> total_recv{0};
        std::atomic<int> total_err{0};

        // 每个用户一个线程
        std::vector<std::thread> threads;
        for (int i = 0; i < user_count; ++i) {
            int64_t uid = m_config.default_uid + i;
            threads.emplace_back([this, uid, &script, &total_sent, &total_recv, &total_err]() {
                TcpClient client;
                if (client.Connect(m_config.server_ip, m_config.server_port) != 0) {
                    total_err++;
                    return;
                }

                for (auto& [cmd, params] : script) {
                    CmdPacket pkt{cmd, uid, params};
                    if (client.Send(pkt.Serialize()) != 0) {
                        total_err++;
                        break;
                    }
                    total_sent++;

                    std::string resp = client.Recv(5000);
                    if (!resp.empty()) {
                        total_recv++;
                    } else {
                        total_err++;
                    }
                }
                client.Close();
            });
        }

        for (auto& t : threads) t.join();

        auto elapsed = std::chrono::steady_clock::now() - start_time;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();

        LOG_INFO("=== Stress Result ===");
        LOG_INFO("Duration: %lld ms", (long long)ms);
        LOG_INFO("Sent: %d, Recv: %d, Error: %d", total_sent.load(), total_recv.load(), total_err.load());
        if (ms > 0) {
            LOG_INFO("QPS: %.1f", total_sent.load() * 1000.0 / ms);
        }
        return 0;
    }

    // ============================================================
    // Bot 模式：模拟玩家行为
    // ============================================================
    int RunBotMode() {
        auto bot_cfg = LoadBotConfig(m_config.bot_config_file);
        if (bot_cfg.actions.empty()) {
            // 默认 bot 配置
            bot_cfg.actions = {
                {"upgrade_building", R"({"building_id":1})", 3, 2000, 5000, ""},
                {"train_soldier", R"({"type":1,"count":50})", 2, 3000, 8000, ""},
                {"claim_reward", R"({"reward_id":1})", 1, 10000, 30000, ""},
                {"march_troops", R"({"target":[100,200]})", 1, 5000, 15000, ""},
            };
            bot_cfg.think_min_ms = 500;
            bot_cfg.think_max_ms = 2000;
        }

        int user_count = m_config.stress_user_count;
        LOG_INFO("Bot mode: %d bots, %zu action types", user_count, bot_cfg.actions.size());
        LOG_INFO("Press Ctrl+C to stop");

        std::atomic<bool> running{true};
        std::atomic<int> total_actions{0};

        // 统计打印线程
        std::thread stat_thread([&running, &total_actions]() {
            while (running) {
                ice_sleep_ms(5000);
                if (running) LOG_INFO("Bot stats: total_actions=%d", total_actions.load());
            }
        });

        // 每个 bot 一个线程
        std::vector<std::thread> bots;
        for (int i = 0; i < user_count; ++i) {
            int64_t uid = m_config.default_uid + i;
            bots.emplace_back([this, uid, &bot_cfg, &running, &total_actions]() {
                RunOneBot(uid, bot_cfg, running, total_actions);
            });
        }

        // 等 Ctrl+C
        while (running) {
            ice_sleep_ms(100);
            // 检测外部停止（简化：跑 60 秒后自动停）
            // 实际可以用 signal handler
        }

        running = false;
        for (auto& t : bots) t.join();
        stat_thread.join();

        LOG_INFO("Bot mode finished: total_actions=%d", total_actions.load());
        return 0;
    }

    void RunOneBot(int64_t uid, const BotConfig& cfg,
                   std::atomic<bool>& running, std::atomic<int>& total_actions) {
        TcpClient client;
        if (client.Connect(m_config.server_ip, m_config.server_port) != 0) {
            LOG_ERROR("Bot uid=%ld: connect failed", uid);
            return;
        }

        std::mt19937 rng(std::random_device{}());

        // 计算权重总和
        int total_weight = 0;
        for (auto& a : cfg.actions) total_weight += a.weight;

        while (running) {
            // 按权重随机选一个动作
            std::uniform_int_distribution<int> dist(0, total_weight - 1);
            int roll = dist(rng);
            const BotAction* chosen = nullptr;
            int acc = 0;
            for (auto& a : cfg.actions) {
                acc += a.weight;
                if (roll < acc) { chosen = &a; break; }
            }
            if (!chosen) chosen = &cfg.actions[0];

            // 发送命令
            CmdPacket pkt{chosen->cmd, uid, chosen->params};
            if (client.Send(pkt.Serialize()) != 0) break;
            total_actions++;

            // 等回包
            std::string resp = client.Recv(5000);
            if (!resp.empty() && !chosen->trigger_on_response.empty()) {
                // 根据回包触发后续动作
                if (resp.find(chosen->trigger_on_response) != std::string::npos) {
                    // TODO: 触发关联动作
                }
            }

            // 思考时间（随机间隔）
            std::uniform_int_distribution<int> think_dist(cfg.think_min_ms, cfg.think_max_ms);
            ice_sleep_ms(think_dist(rng));
        }

        client.Close();
    }

    // ============================================================
    // 配置加载
    // ============================================================
    using ScriptEntry = std::pair<std::string, std::string>;  // cmd, params

    std::vector<ScriptEntry> LoadScript(const std::string& path) {
        std::vector<ScriptEntry> result;
        if (path.empty()) return result;

        std::ifstream f(path);
        if (!f.is_open()) {
            LOG_WARN("Cannot open script: %s", path.c_str());
            return result;
        }

        // 格式：每行一个命令
        // upgrade_building {"building_id":1}
        // train_soldier {"type":1}
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            size_t space = line.find(' ');
            if (space == std::string::npos) {
                result.push_back({line, "{}"});
            } else {
                result.push_back({line.substr(0, space), line.substr(space + 1)});
            }
        }
        LOG_INFO("Loaded script: %zu commands from %s", result.size(), path.c_str());
        return result;
    }

    BotConfig LoadBotConfig(const std::string& path) {
        BotConfig cfg;
        if (path.empty()) return cfg;

        std::ifstream f(path);
        if (!f.is_open()) {
            LOG_WARN("Cannot open bot config: %s", path.c_str());
            return cfg;
        }

        // 格式：每行一个动作
        // cmd weight min_ms max_ms [params] [trigger]
        // upgrade_building 3 2000 5000 {"building_id":1}
        // train_soldier 2 3000 8000 {"type":1}
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream iss(line);
            BotAction action;
            iss >> action.cmd >> action.weight >> action.min_interval_ms >> action.max_interval_ms;

            // 剩余部分作为 params
            std::string rest;
            std::getline(iss, rest);
            if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
            action.params = rest.empty() ? "{}" : rest;

            cfg.actions.push_back(action);
        }
        LOG_INFO("Loaded bot config: %zu actions from %s", cfg.actions.size(), path.c_str());
        return cfg;
    }

    Config m_config;
};

} // namespace ice
