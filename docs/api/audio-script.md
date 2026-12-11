# 音频与脚本

[API 索引](README.md) · 上一篇：[物理](physics.md) · 下一篇：[工具与插件](tooling.md)

音频用 miniaudio 封装，脚本用 Lua 5.4 + sol2。两个子系统互不依赖，放一篇只是方便查。

## 音频

头文件：`ow/audio/audio.hpp`

```cpp
ow::audio::AudioEngine audio;              // 无设备时抛 runtime_error
ow::audio::Sound bgm(audio, "bgm.ogg", true, 0.8f, true);  // 循环、流式
bgm.play();

ow::audio::Sound sfx(audio, "hit.wav");
sfx.play();
audio.playOneShot("click.wav");            // 失败只记警告
```

| 接口 | 说明 |
| --- | --- |
| `Sound(engine, path, loop=false, volume=1, streaming=false)` | 短音效解码到内存，长音乐用 `streaming=true` |
| `Sound::play/stop/setVolume/setLooping/playing` | 实例控制 |
| `AudioEngine::setMasterVolume(volume)` | 0..1，内部钳制 |
| `AudioEngine::playOneShot(path)` | 一次性播放，失败不抛 |

`Sound` 必须早于 `AudioEngine` 销毁。

## 脚本

头文件：`ow/script/script_engine.hpp`

```cpp
ow::script::ScriptEngine scripts;
scripts.bindScene(scene);
scripts.bindInput(input);
scripts.bindAssets(assets);
scripts.runFile("scripts/main.lua");
scripts.update(delta_seconds);
```

Lua 侧可用：

- `ow.scene`：增删实体、读写 Transform、按资产名挂网格/材质。
- `ow.input`：按字符串键名查询按键。
- `ow.log`：分级日志。
- `ow.onUpdate(fn)`：注册每帧回调。

主程序可以双向传值：

```cpp
scripts.setEntityHandle("player", player_handle);
scripts.setNumber("speed", 5.0);
double value = 0.0;
scripts.getNumber("score", value);
```

脚本语法/运行错误只记录日志并返回 false；`onUpdate` 回调失败后自动移除，不会每帧刷屏。`state()` 暴露 sol2 状态，用于自定义绑定。

热重载：`runWatchedFile(path)` 记住文件路径与 mtime，`update()` 每帧自动轮询；检测以 mtime 变化为准（内容变了但 mtime 未变不会触发；删除后以相同 mtime 重建同样不会重载）。文件变化后先移除该脚本上一版注册的 `onUpdate`，再重新执行。重载失败只记录错误，全局变量保持修改前的值（不回滚），该脚本的回调（含本次执行中已注册的）全部丢弃；`pollHotReload()` 可手动触发一次，`stopWatching()` 停止监视并移除回调。重载后的回调在同一帧的 `update()` 内即可执行。只有文件顶层执行期间注册的回调带该脚本的 generation；在 `onUpdate` 回调内再动态注册的回调按一次性回调处理，不随热重载清理。

沙箱：不开放 `io` / `os` / `debug` / `package` / `coroutine`，并显式禁用 base 库的
`dofile` / `loadfile` / `require` / `load` / `print` / `warn` / `collectgarbage`，
`string.dump` 也被移除。`runString`、`runFile` 和每个 `onUpdate` 回调都有指令预算
（默认 100 万，`setInstructionBudget()` 可调；0 = 不限制），死循环会以 Lua 错误
中止，Lua 状态仍可继续使用。预算错误即使被 `pcall` 捕获也会被宿主判失败并移除
回调；`setmetatable` 被包装为用 raw 读取拒绝 `__gc` 终结器（Lua 在 GC 元方法中
关闭 hook，否则可绕过预算），同时保留 `setmetatable(t, nil)` 移除元表和
`__metatable` 保护语义。`setMemoryBudget()` 可限制 Lua 堆字节数（默认 0 = 不限制）；
超限时分配失败、脚本以内存错误中止，`memoryBudgetExceeded()` 记录最近一次执行，
Lua 状态仍可继续使用。`setMaxAllocationSize()` 限制单次分配（默认 64MiB，0 = 关闭），
在分配器层拒绝大块增长，`string.rep` 等单次大分配受它和内存预算共同约束。
内存预算只覆盖 Lua 堆，不含宿主绑定内部的 C++ 分配；指令预算
只限制 VM 指令，`string.rep` 等 Lua 堆分配只受内存约束。内存错误即使被 `pcall`
捕获也会被宿主判失败（与指令预算一致），`update` 的失败标记按整帧累积；
`setMemoryBudget()`/`setMaxAllocationSize()` 会清除当前失败标记。count hook 会让纯 Lua 紧循环约 2 倍开销，
可信脚本可显式设预算 0。脚本创建的实体归场景所有。
