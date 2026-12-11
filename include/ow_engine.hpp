// OverWriteEngine 主公共头：引擎对外的总入口。
// 职责：暴露引擎版本信息与全局基础约定；子系统头在稳定后逐步并入本文件。
// 依赖：仅标准库。本文件不包含任何第三方或子系统头，保证可被任意模块安全包含。
// 约束：版本宏由构建系统从顶层 version 文件注入（该文件为唯一真相源），绕过 CMake 直接编译会在下方报错。

#pragma once

#include <string_view>

#ifndef OW_VERSION_MAJOR
#error "OW_VERSION_MAJOR 未定义：请通过 CMake 构建，不要绕过构建系统直接编译本头文件"
#endif

static_assert(__cplusplus >= 202002L, "OverWriteEngine 需要 C++20");

namespace ow {

// 返回引擎版本号，格式 "主.次.修订"。
// 版本由构建系统注入；本函数是运行时查询版本（日志横幅、窗口标题等场景）的唯一入口。
std::string_view version() noexcept;

} // namespace ow
