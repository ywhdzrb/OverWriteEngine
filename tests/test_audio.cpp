// 音频自检：设备初始化、主音量、声音加载与错误路径。
// 无音频设备的环境（无声容器）会跳过运行期用例，避免误报。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/audio/audio.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

// 写一个 0.1 秒的 440Hz 正弦单声道 WAV（16-bit PCM）
std::string writeTestWav() {
    const std::string path = "/tmp/ow_test_audio.wav";
    constexpr int sample_rate = 44100;
    constexpr int sample_count = sample_rate / 10;
    constexpr int data_bytes = sample_count * 2;

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    const auto writeU32 = [&file](std::uint32_t value) {
        char bytes[4] = {static_cast<char>(value & 0xFF), static_cast<char>((value >> 8) & 0xFF),
                         static_cast<char>((value >> 16) & 0xFF),
                         static_cast<char>((value >> 24) & 0xFF)};
        file.write(bytes, 4);
    };
    const auto writeU16 = [&file](std::uint16_t value) {
        char bytes[2] = {static_cast<char>(value & 0xFF),
                         static_cast<char>((value >> 8) & 0xFF)};
        file.write(bytes, 2);
    };

    file.write("RIFF", 4);
    writeU32(36 + data_bytes);
    file.write("WAVE", 4);
    file.write("fmt ", 4);
    writeU32(16);           // fmt 块大小
    writeU16(1);            // PCM
    writeU16(1);            // 单声道
    writeU32(sample_rate);  // 采样率
    writeU32(sample_rate * 2);
    writeU16(2);  // 块对齐
    writeU16(16); // 位深
    file.write("data", 4);
    writeU32(data_bytes);
    for (int i = 0; i < sample_count; ++i) {
        const float envelope = 1.0f - static_cast<float>(i) / static_cast<float>(sample_count);
        const float value = std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) /
                                     static_cast<float>(sample_rate)) *
                            envelope * 0.2f;
        writeU16(static_cast<std::uint16_t>(static_cast<std::int16_t>(value * 32767.0f) +
                                            32768));
    }
    return path;
}

} // namespace

int main() {
    const std::string wav_path = writeTestWav();

    try {
        ow::audio::AudioEngine engine;

        // 主音量钳制与读回
        engine.setMasterVolume(0.5f);
        check(std::abs(engine.masterVolume() - 0.5f) < 0.01f, "主音量读回");
        engine.setMasterVolume(2.0f);
        check(engine.masterVolume() <= 1.01f, "主音量上限钳制");
        engine.setMasterVolume(-1.0f);
        check(engine.masterVolume() >= -0.01f, "主音量下限钳制");
        engine.setMasterVolume(1.0f);

        // 声音加载（不播放，避免测试发声）
        {
            ow::audio::Sound sound(engine, wav_path, /*loop=*/true, /*volume=*/0.5f);
            check(!sound.playing(), "加载后不自动播放");
            sound.setLooping(false);
            sound.setVolume(0.25f);
            sound.play();
            check(sound.playing(), "播放后处于播放状态");
            sound.stop();
            check(!sound.playing(), "停止后不在播放");
        }

        // 不存在的文件必须报错
        bool threw = false;
        try {
            ow::audio::Sound missing(engine, "/tmp/ow_test_missing.wav");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "缺失音频文件抛异常");
    } catch (const std::runtime_error& error) {
        std::printf("[SKIP] 无可用音频设备：%s\n", error.what());
        return 0;
    }

    if (g_failures == 0) {
        std::printf("[OK] 音频系统全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
