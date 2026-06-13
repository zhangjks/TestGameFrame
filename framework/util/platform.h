#pragma once

// 平台抽象层

#ifdef _WIN32
    #define ICE_PLATFORM_WINDOWS
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #include <windows.h>
    #pragma comment(lib, "ws2_32.lib")

    #define SIGPIPE 0
    #define SIGQUIT 0
    #define MSG_NOSIGNAL 0

    static inline void ice_sleep_ms(int ms) { Sleep(ms); }
    static inline struct tm* localtime_r(const time_t* t, struct tm* buf) {
        localtime_s(buf, t);
        return buf;
    }
#else
    #define ICE_PLATFORM_LINUX
    #include <unistd.h>
    #include <signal.h>
    #include <sys/socket.h>
    #include <sys/epoll.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <fcntl.h>

    static inline void ice_sleep_ms(int ms) { usleep(ms * 1000); }
#endif

#include <cerrno>
#include <cstring>
