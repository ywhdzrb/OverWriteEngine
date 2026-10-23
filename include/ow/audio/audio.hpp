// 音频：设备/混音器与声音播放（miniaudio 高层引擎封装）。
// 能力：一次性音效（自动回收）、可循环/停止的长声音、主音量。
// 所有权：AudioEngine 持有设备；Sound 持有声音实例，必须早于 AudioEngine 销毁。
// 线程安全：创建/播放/停止限主线程；混音由 miniaudio 内部线程完成。
// 约束：无音频设备的环境（无声容器）下构造会抛 std::runtime_error，调用方可降级为静音。

#pragma once

#include <memory>
#include <string_view>

namespace ow::audio {

class AudioEngine;

// 声音实例：加载后可反复播放、循环、调音量
class Sound {
public:
    // path 支持 miniaudio 解码的格式（wav/mp3/flac/ogg 等）。
    // streaming = true 适合长音乐（边播边读），false（默认）解码到内存适合短音效。
    Sound(AudioEngine& engine, std::string_view path, bool loop = false,
          float volume = 1.0f, bool streaming = false);
    ~Sound();
    Sound(const Sound&) = delete;
    Sound& operator=(const Sound&) = delete;
    Sound(Sound&&) = delete;
    Sound& operator=(Sound&&) = delete;

    void play();
    void stop();
    void setVolume(float volume);  // 0..1（超出范围由 miniaudio 接受为增益，调用方自行钳制）
    void setLooping(bool loop);
    [[nodiscard]] bool playing() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class AudioEngine {
public:
    // 初始化音频设备；失败（无设备/驱动）抛 std::runtime_error
    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;
    AudioEngine(AudioEngine&&) = delete;
    AudioEngine& operator=(AudioEngine&&) = delete;

    // 主音量：0..1（内部钳制）
    void setMasterVolume(float volume);
    [[nodiscard]] float masterVolume() const;

    // 一次性播放（快速短音效）：音量由主音量控制；失败记录警告，不抛异常
    // （音效缺失不应中断游戏）
    void playOneShot(std::string_view path);

private:
    friend class Sound;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ow::audio
