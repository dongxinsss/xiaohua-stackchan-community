#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace wake_metrics {
// The wake recognizer receives 16 kHz mono after channel selection and resampling.
class Levels {
public:
    void Add(const int16_t* data, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            const int32_t sample = data[i];
            const int32_t magnitude = sample < 0 ? -sample : sample;
            if (magnitude > peak_) peak_ = magnitude;
            energy_ += static_cast<uint32_t>(sample * sample);
            if (sample == INT16_MIN || sample == INT16_MAX) ++rails_;
        }
        samples_ += count;
    }
    bool Due() const { return samples_ >= 5 * 16000; }
    unsigned Samples() const { return samples_; }
    unsigned Rails() const { return rails_; }
    float PeakDb() const { return Db(static_cast<float>(peak_) * peak_); }
    float RmsDb() const { return Db(samples_ ? static_cast<float>(energy_) / samples_ : 0); }
    void Reset() { *this = Levels{}; }

private:
    // Cap the silence reading at the approximate 16-bit noise floor.
    static float Db(float power) {
        return power <= 0.25f ? -96.0f : 10.0f * std::log10(power / 1073741824.0f);
    }
    uint64_t energy_ = 0;
    int32_t peak_ = 0;
    unsigned samples_ = 0;
    unsigned rails_ = 0;
};
}  // namespace wake_metrics
