#pragma once

#include "dualsense/EffectStrength.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <optional>

namespace asb::dualsense {

inline constexpr unsigned kApex6GripDuckStartPosition = 20;
inline constexpr unsigned kApex6GripDuckFullPosition = 100;
inline constexpr unsigned kApex6TriggerCeilingMinimumPercent = 20;
inline constexpr unsigned kApex6GripNoDuckPermille = 1000;
inline constexpr std::uint8_t kApex6AudioTriggerPressThreshold = 12;

// The trigger motor uses lower drive amplitudes than the grip PCM stream.
// Compress the waveform gently so quiet, short audio events remain perceptible.
[[nodiscard]] inline std::int8_t apex6AudioTriggerSample(std::int16_t left, std::int16_t right,
                                                        unsigned strengthPercent) noexcept {
    const int leftMagnitude = std::abs(int(left));
    const int rightMagnitude = std::abs(int(right));
    const int sample = leftMagnitude >= rightMagnitude ? int(left) : int(right);
    const double level = std::sqrt((std::min)(1.0, std::abs(double(sample)) / 32767.0));
    const int drive = static_cast<int>(std::lround(127.0 * level * (std::min)(strengthPercent, 100U) / 100.0));
    return static_cast<std::int8_t>(sample < 0 ? -drive : drive);
}

// Preserve an existing adaptive effect: an opposing audio sample must not
// cancel it. The optional sound contribution is added once, then peaks are
// clipped to the selected trigger limiter.
[[nodiscard]] constexpr std::int8_t mixApex6AudioTrigger(std::int8_t nativeSample,
                                                         std::int8_t audioSample,
                                                         int peakLimit) noexcept {
    const int native = int(nativeSample);
    const int audio = int(audioSample);
    const int mixed = (native != 0 && audio != 0 && (native < 0) != (audio < 0))
        ? native : native + audio;
    const int limit = std::clamp(peakLimit, 0, 127);
    return static_cast<std::int8_t>(std::clamp(mixed, -limit, limit));
}

// Every motor block represents 8 ms at either stream rate. Keep a short
// impact at its configured strength, then fade prolonged strong audio down.
// A quiet passage re-arms the full strength for the next impact.
class Apex6AudioSustainGuard {
public:
    using Clock = std::chrono::steady_clock;

    [[nodiscard]] unsigned update(unsigned peak, Clock::time_point now) noexcept {
        constexpr unsigned kStrongPeak = 52;
        constexpr unsigned kQuietPeak = 36;
        constexpr unsigned kStrongBlocks = 100;
        constexpr unsigned kQuietBlocks = 32;
        constexpr unsigned kSustainedGain = 350;
        constexpr unsigned kFadeStep = 25;
        if (lastBlock_ && now - *lastBlock_ >= std::chrono::milliseconds(256)) {
            reset();
        }
        lastBlock_ = now;
        if (peak <= kQuietPeak) {
            if (++quietBlocks_ >= kQuietBlocks) reset();
            else if (strongBlocks_ != 0 && strongBlocks_ < kStrongBlocks) --strongBlocks_;
        } else {
            quietBlocks_ = 0;
            if (strongBlocks_ < kStrongBlocks) {
                if (peak >= kStrongPeak) ++strongBlocks_;
                else if (strongBlocks_ != 0) --strongBlocks_;
            }
        }
        if (strongBlocks_ >= kStrongBlocks) {
            gain_ = (std::max)(kSustainedGain, gain_ - kFadeStep);
        }
        return gain_;
    }

private:
    void reset() noexcept {
        strongBlocks_ = quietBlocks_ = 0;
        gain_ = 1000;
    }

    std::optional<Clock::time_point> lastBlock_;
    unsigned strongBlocks_ = 0;
    unsigned quietBlocks_ = 0;
    unsigned gain_ = 1000;
};

[[nodiscard]] constexpr unsigned apex6GripDuckGainPermille(
    std::uint8_t leftPosition, std::uint8_t rightPosition, unsigned duckPercent) noexcept {
    const auto duck = (std::min)(duckPercent, 100U);
    if (duck == 0) return kApex6GripNoDuckPermille;
    const unsigned position = (std::max)(leftPosition, rightPosition);
    if (position <= kApex6GripDuckStartPosition) return kApex6GripNoDuckPermille;
    constexpr unsigned span = kApex6GripDuckFullPosition - kApex6GripDuckStartPosition;
    const unsigned travel = (std::min)(position - kApex6GripDuckStartPosition, span);
    return kApex6GripNoDuckPermille - duck * 10U * travel / span;
}

[[nodiscard]] constexpr std::int8_t applyApex6GripDuck(
    std::int8_t sample, unsigned gainPermille) noexcept {
    if (gainPermille >= kApex6GripNoDuckPermille) return sample;
    return static_cast<std::int8_t>(
        static_cast<std::int32_t>(sample) * static_cast<std::int32_t>(gainPermille) / 1000);
}

[[nodiscard]] constexpr int boostApex6Magnitude(
    int magnitude, unsigned percent, int ceiling) noexcept {
    if (magnitude >= ceiling || percent <= 100) return magnitude;

    // Apply the requested gain up to 75% of full scale. A quadratic knee
    // then tapers it into the ceiling, with matching slopes at both ends.
    const int amplified = magnitude * static_cast<int>((std::min)(percent, 200U));
    if (amplified <= ceiling * 75) return amplified / 100;
    const std::int64_t remaining = ceiling * 125 - amplified;
    if (remaining <= 0) return ceiling;
    const std::int64_t divisor = ceiling * 10000;
    const int limited = ceiling - static_cast<int>((remaining * remaining + divisor - 1) / divisor);
    return (std::max)(magnitude, limited);
}

[[nodiscard]] constexpr std::int8_t limitApex6TriggerSample(
    std::int8_t sample, unsigned ceilingPercent) noexcept {
    const auto percent = std::clamp(ceilingPercent, kApex6TriggerCeilingMinimumPercent, 100U);
    if (percent >= 100U || sample == 0) return sample;
    const double ceiling = 127.0 * static_cast<double>(percent) / 100.0;
    const double knee = ceiling * 0.5;
    const double magnitude = sample < 0
        ? -static_cast<double>(sample) : static_cast<double>(sample);
    if (magnitude <= knee) return sample;
    const double excess = (magnitude - knee) / (ceiling - knee);
    const double limited = knee + (ceiling - knee) * excess / (1.0 + excess);
    const auto rounded = (std::min)(static_cast<std::int32_t>(limited + 0.5),
                                    static_cast<std::int32_t>(ceiling + 0.5));
    return static_cast<std::int8_t>(sample < 0 ? -rounded : rounded);
}

} // namespace asb::dualsense
