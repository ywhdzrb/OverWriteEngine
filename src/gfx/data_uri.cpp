// data URI 与 base64 解码实现。

#include "data_uri.hpp"

#include <cstdint>
#include <string>

namespace ow::gfx::detail {
namespace {

int hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int base64Value(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+' || c == '-') {
        return 62;
    }
    if (c == '/' || c == '_') {
        return 63;
    }
    return -1;
}

} // namespace

bool decodeBase64(std::string_view input, std::vector<std::byte>& out) {
    out.clear();
    out.reserve(input.size() * 3 / 4);
    std::uint32_t accumulator = 0;
    int bits = 0;
    for (char raw : input) {
        if (raw == '=') {
            break;
        }
        if (raw == '\n' || raw == '\r' || raw == ' ' || raw == '\t') {
            continue;
        }
        const int value = base64Value(raw);
        if (value < 0) {
            out.clear();
            return false;
        }
        accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::byte>((accumulator >> bits) & 0xFFU));
        }
    }
    return true;
}

bool decodeDataUri(std::string_view uri, std::vector<std::byte>& out) {
    out.clear();
    constexpr std::string_view kPrefix = "data:";
    if (!uri.starts_with(kPrefix)) {
        return false;
    }
    const std::size_t comma = uri.find(',');
    if (comma == std::string_view::npos) {
        return false;
    }
    const std::string_view metadata = uri.substr(kPrefix.size(), comma - kPrefix.size());
    const std::string_view payload = uri.substr(comma + 1);
    if (metadata.find(";base64") != std::string_view::npos) {
        return decodeBase64(payload, out);
    }
    // 非 base64：按 RFC 3986 百分号编码解码，其余字节原样保留
    out.reserve(payload.size());
    for (std::size_t i = 0; i < payload.size(); ++i) {
        const char c = payload[i];
        if (c == '%' && i + 2 < payload.size()) {
            const int high = hexValue(payload[i + 1]);
            const int low = hexValue(payload[i + 2]);
            if (high < 0 || low < 0) {
                out.clear();
                return false;
            }
            out.push_back(static_cast<std::byte>((high << 4) | low));
            i += 2;
            continue;
        }
        out.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
    }
    return true;
}

std::string encodeBase64(std::span<const std::byte> input) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((input.size() + 2) / 3 * 4);
    std::size_t i = 0;
    while (i + 3 <= input.size()) {
        const std::uint32_t block =
            (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(input[i])) << 16U) |
            (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(input[i + 1])) << 8U) |
            static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(input[i + 2]));
        out.push_back(kAlphabet[(block >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(block >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(block >> 6U) & 0x3FU]);
        out.push_back(kAlphabet[block & 0x3FU]);
        i += 3;
    }
    const std::size_t remaining = input.size() - i;
    if (remaining == 1) {
        const std::uint32_t block =
            static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(input[i])) << 16U;
        out.push_back(kAlphabet[(block >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(block >> 12U) & 0x3FU]);
        out += "==";
    } else if (remaining == 2) {
        const std::uint32_t block =
            (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(input[i])) << 16U) |
            (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(input[i + 1])) << 8U);
        out.push_back(kAlphabet[(block >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(block >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(block >> 6U) & 0x3FU]);
        out.push_back('=');
    }
    return out;
}

} // namespace ow::gfx::detail
