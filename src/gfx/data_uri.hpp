// data URI 解码（内部工具）：支持 base64 与百分号编码，供 glTF 贴图加载使用。
#pragma once

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace ow::gfx::detail {

// 解析 `data:[mediatype][;base64],payload`；成功返回 true 并写入 out。
// 失败时 out 清空。只处理 RFC 2397 单段数据，不校验 media type。
bool decodeDataUri(std::string_view uri, std::vector<std::byte>& out);

// 解码 base64（允许换行与空白，忽略结尾填充）；失败返回 false。
bool decodeBase64(std::string_view input, std::vector<std::byte>& out);

// 编码 base64（标准字母表，带 = 填充）。
std::string encodeBase64(std::span<const std::byte> input);

} // namespace ow::gfx::detail
