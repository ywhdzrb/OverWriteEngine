// 网络同步基础：快照/输入编解码、快照插值缓冲、UDP socket。
// 只提供传输与状态层，不包含游戏逻辑、实体生命周期或可靠性策略。
#pragma once

#include "ow/net/codec.hpp"
#include "ow/net/prediction.hpp"
#include "ow/net/reliable.hpp"
#include "ow/net/snapshot_buffer.hpp"
#include "ow/net/socket.hpp"
#include "ow/net/types.hpp"
