// 转发到系统 zstd：basisu transcoder 以相对路径 ../zstd/zstd.h 引用。
// 引擎统一链接系统 libzstd，避免两份实现同时进入二进制。
#pragma once
#include <zstd.h>
