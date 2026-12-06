# 音频与脚本

[API 索引](README.md) · 上一篇：[物理](physics.md) · 下一篇：[工具与插件](tooling.md)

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

不开放 `io` / `debug` 库，没有沙箱隔离。脚本创建的实体归场景所有。
