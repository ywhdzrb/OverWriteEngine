// OverWriteEngine 核心编译单元。
// 当前职责：版本查询实现；后续子系统实现单元在 src/ 下按模块独立成文件。

#include "ow_engine.hpp"

// 宏值转字符串需要两级展开：直接 #x 得到的是参数名，而非其展开值
#define OW_STRINGIFY_IMPL(x) #x
#define OW_STRINGIFY(x) OW_STRINGIFY_IMPL(x)

namespace ow {

std::string_view version() noexcept {
    return OW_STRINGIFY(OW_VERSION_MAJOR) "." OW_STRINGIFY(OW_VERSION_MINOR) "." OW_STRINGIFY(OW_VERSION_PATCH);
}

} // namespace ow
