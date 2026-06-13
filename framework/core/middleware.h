#pragma once

#include <string>

namespace ice {

class IMiddleware {
public:
    virtual ~IMiddleware() = default;
    virtual const char* Name() const = 0;
    virtual int Init(const std::string& config_path) = 0;
    virtual int Start() = 0;
    virtual void Stop() = 0;
    virtual void Update() {}  // 可选周期更新
};

} // namespace ice
