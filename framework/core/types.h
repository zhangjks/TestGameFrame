#pragma once

#include <cstdint>
#include <string>
#include <functional>
#include <memory>
#include <vector>

namespace ice {

using ActorId = uint32_t;
using TimerId = uint64_t;
using SessionId = uint64_t;
using Uid = int64_t;
using Sid = int64_t;
using Aid = int64_t;

constexpr ActorId INVALID_ACTOR = UINT32_MAX;

enum class ServiceType : uint8_t {
    UserLinker = 1,
    LoginCenter = 2,
    DsPlayer = 3,
    GameServer = 4,
    DsAlliance = 5,
};

enum class ExecutorType : uint8_t {
    Actor,      // 按 key 分片，同一 actor 串行
    EventLoop,  // 单线程事件循环
};

} // namespace ice
