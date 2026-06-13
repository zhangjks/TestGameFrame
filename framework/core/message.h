#pragma once

#include "types.h"
#include <string>
#include <any>
#include <unordered_map>

namespace ice {

// 服务间通信的消息
struct Message {
    std::string cmd;                                    // 命令字
    Uid uid = 0;
    Sid sid = 0;
    Aid aid = 0;
    SessionId session_id = 0;                           // 用于回包关联
    std::string payload;                                // JSON 或序列化数据
    std::unordered_map<std::string, std::string> headers;

    // 便捷构造
    static Message MakeRequest(const std::string& cmd, Uid uid, const std::string& payload) {
        Message msg;
        msg.cmd = cmd;
        msg.uid = uid;
        msg.payload = payload;
        return msg;
    }

    static Message MakeResponse(SessionId sid, int ret_code, const std::string& payload) {
        Message msg;
        msg.cmd = "__response__";
        msg.session_id = sid;
        msg.headers["ret_code"] = std::to_string(ret_code);
        msg.payload = payload;
        return msg;
    }
};

// 推送给客户端的消息
struct PushMessage {
    enum class TargetType { Uid, Sid, Aid };

    TargetType target_type = TargetType::Uid;
    int64_t target = 0;
    std::vector<Uid> except_uids;
    std::string data;
};

} // namespace ice
