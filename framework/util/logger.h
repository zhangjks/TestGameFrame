#pragma once

#include "platform.h"
#include <cstdio>
#include <cstdarg>
#include <ctime>
#include <string>

namespace ice {

enum class LogLevel { Debug, Info, Warn, Error };

class Logger {
public:
    static Logger& Instance() {
        static Logger inst;
        return inst;
    }

    void SetLevel(LogLevel level) { m_level = level; }
    void SetName(const std::string& name) { m_name = name; }

    void Log(LogLevel level, const char* fmt, ...) {
        if (level < m_level) return;

        time_t now = time(nullptr);
        struct tm tm_buf;
        localtime_r(&now, &tm_buf);

        char time_str[32];
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", &tm_buf);

        const char* level_str[] = {"DBG", "INF", "WRN", "ERR"};
        fprintf(stdout, "[%s][%s][%s] ", time_str, level_str[(int)level], m_name.c_str());

        va_list args;
        va_start(args, fmt);
        vfprintf(stdout, fmt, args);
        va_end(args);
        fprintf(stdout, "\n");
        fflush(stdout);
    }

private:
    LogLevel m_level = LogLevel::Info;
    std::string m_name = "ice";
};

#define LOG_DEBUG(fmt, ...) ice::Logger::Instance().Log(ice::LogLevel::Debug, fmt, ##__VA_ARGS__)
#define LOG_INFO(fmt, ...)  ice::Logger::Instance().Log(ice::LogLevel::Info, fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...)  ice::Logger::Instance().Log(ice::LogLevel::Warn, fmt, ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) ice::Logger::Instance().Log(ice::LogLevel::Error, fmt, ##__VA_ARGS__)

} // namespace ice
