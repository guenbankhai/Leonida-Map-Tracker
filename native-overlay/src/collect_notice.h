#pragma once
#include <windows.h>
#include <mmsystem.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace lmap {

// Two soft rising notes, made here rather than shipped: a WAV file in memory, 16-bit mono.
inline std::vector<uint8_t> makeCollectChime() {
    constexpr uint32_t rate = 44100;
    constexpr uint32_t samples = rate * 45 / 100;
    constexpr uint32_t dataBytes = samples * 2;
    std::vector<uint8_t> wav(44 + dataBytes);
    auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&wav[at], &v, 4); };
    auto put16 = [&](size_t at, uint16_t v) { std::memcpy(&wav[at], &v, 2); };
    std::memcpy(&wav[0], "RIFF", 4);
    put32(4, 36 + dataBytes);
    std::memcpy(&wav[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);
    put16(22, 1);
    put32(24, rate);
    put32(28, rate * 2);
    put16(32, 2);
    put16(34, 16);
    std::memcpy(&wav[36], "data", 4);
    put32(40, dataBytes);

    auto note = [](double t, double start, double hz) {
        t -= start;
        if (t < 0.0) return 0.0;
        const double attack = t < 0.006 ? t / 0.006 : 1.0;  // no click at the start
        const double w = 2.0 * 3.14159265358979 * hz * t;
        return attack * std::exp(-t * 11.0) * (std::sin(w) + 0.25 * std::sin(2.0 * w));
    };
    for (uint32_t i = 0; i < samples; ++i) {
        const double t = static_cast<double>(i) / rate;
        const double left = static_cast<double>(samples - i) / rate;
        const double fade = left < 0.03 ? left / 0.03 : 1.0;  // nor at the end
        const double v = 0.16 * fade * (note(t, 0.0, 987.77) + note(t, 0.09, 1318.51));
        put16(44 + i * 2, static_cast<uint16_t>(static_cast<int16_t>(std::lround(v * 32767.0))));
    }
    return wav;
}

// Returns at once. The buffer must outlive the sound: it lives as long as the plugin.
inline void playCollectChime() {
    static const std::vector<uint8_t> wav = makeCollectChime();
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

}  // namespace lmap
