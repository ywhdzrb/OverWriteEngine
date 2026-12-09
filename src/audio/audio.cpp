// 音频实现：miniaudio 高层引擎的 RAII 包装。

#include "ow/audio/audio.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>

#include <miniaudio.h>

#include "ow/log.hpp"

namespace ow::audio {

struct AudioEngine::Impl {
    ma_engine engine_{};
    bool initialized_ = false;

    ~Impl() {
        if (initialized_) {
            ma_engine_uninit(&engine_);
        }
    }
};

struct Sound::Impl {
    ma_sound sound_{};
    bool initialized_ = false;

    ~Impl() {
        if (initialized_) {
            ma_sound_uninit(&sound_);
        }
    }
};

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {
    const ma_result result = ma_engine_init(nullptr, &impl_->engine_);
    if (result != MA_SUCCESS) {
        throw std::runtime_error(
            std::format("音频设备初始化失败：{}", ma_result_description(result)));
    }
    impl_->initialized_ = true;
    OW_LOG_INFO("音频引擎就绪：{} Hz，{} 声道", ma_engine_get_sample_rate(&impl_->engine_),
                ma_engine_get_channels(&impl_->engine_));
}

AudioEngine::~AudioEngine() = default;

void AudioEngine::setMasterVolume(float volume) {
    const float clamped = std::clamp(volume, 0.0f, 1.0f);
    ma_engine_set_volume(&impl_->engine_, clamped);
}

float AudioEngine::masterVolume() const {
    return ma_engine_get_volume(&impl_->engine_);
}

void AudioEngine::playOneShot(std::string_view path) {
    const std::string file_path(path);
    // 第三个参数为 nullptr：一次性播放，声音由引擎内部回收
    const ma_result result = ma_engine_play_sound(&impl_->engine_, file_path.c_str(), nullptr);
    if (result != MA_SUCCESS) {
        OW_LOG_WARN("音效播放失败：{}（{}）", path, ma_result_description(result));
    }
}

Sound::Sound(AudioEngine& engine, std::string_view path, bool loop, float volume,
             bool streaming)
    : impl_(std::make_unique<Impl>()) {
    const ma_uint32 flags = streaming ? 0 : MA_SOUND_FLAG_DECODE;
    const std::string file_path(path);
    std::error_code file_error;
    if (!std::filesystem::exists(file_path, file_error)) {
        throw std::runtime_error(
            std::format("声音文件不存在：{}", path));
    }
    const ma_result result =
        ma_sound_init_from_file(&engine.impl_->engine_, file_path.c_str(), flags, nullptr,
                                nullptr, &impl_->sound_);
    if (result != MA_SUCCESS) {
        throw std::runtime_error(
            std::format("声音加载失败：{}（{}）", path, ma_result_description(result)));
    }
    impl_->initialized_ = true;
    ma_sound_set_looping(&impl_->sound_, loop ? MA_TRUE : MA_FALSE);
    ma_sound_set_volume(&impl_->sound_, std::max(volume, 0.0f));
}

Sound::~Sound() = default;

void Sound::play() {
    ma_sound_start(&impl_->sound_);
}

void Sound::stop() {
    ma_sound_stop(&impl_->sound_);
}

void Sound::setVolume(float volume) {
    ma_sound_set_volume(&impl_->sound_, std::max(volume, 0.0f));
}

void Sound::setLooping(bool loop) {
    ma_sound_set_looping(&impl_->sound_, loop ? MA_TRUE : MA_FALSE);
}

bool Sound::playing() const {
    return ma_sound_is_playing(&impl_->sound_) == MA_TRUE;
}

} // namespace ow::audio
