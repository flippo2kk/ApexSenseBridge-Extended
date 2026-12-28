#include "dualsense/Apex6Water.h"

#include <algorithm>
#include <cmath>

namespace asb::dualsense {
namespace {
constexpr double tau = 6.283185307179586;
constexpr std::size_t slot(WaterEvent event) { return static_cast<std::size_t>(event); }
bool continuous(WaterEvent event) {
    return event == WaterEvent::Swim || event == WaterEvent::Underwater || event == WaterEvent::Waves;
}
} // namespace

void Apex6WaterMix::bound() noexcept {
    for (std::size_t i = 0; i < values.size(); ++i)
        values[i] = std::clamp(values[i], (i >= 24 && i % Fields == Duration) ? 20u : minimum[i % Fields], maximum[i % Fields]);
}

void WaterDetector::update(WaterFrame& frame, bool splash, bool diffuse, bool rising,
                           bool muffled, bool busy) noexcept {
    const auto suggest = [&](WaterEvent event, float score) {
        if ((frame.trained & (1U << slot(event))) == 0) frame.scores[slot(event)] = score;
    };
    // A splash establishes a short water context. A dull sound or a loud
    // transient alone is insufficient to identify a dive or a stroke.
    if (context_) --context_;
    if (swimming_) --swimming_;
    if (strokeGap_ < 300) ++strokeGap_;
    const bool audible = frame.level > 0.002F && !busy;
    const bool wash = audible && diffuse && !muffled;
    if (splash && !submerged_ && (!context_ || strokeGap_ > 220)) {
        suggest(WaterEvent::Entry, 0.95F);
        context_ = 500;
        strokeGap_ = 0;
    }
    if (frame.scores[slot(WaterEvent::Entry)] >= 0.75F && audible) context_ = 500;
    if (!context_) {
        darkHops_ = brightHops_ = washHops_ = swimming_ = 0;
        submerged_ = false;
        return;
    }
    darkHops_ = audible && muffled ? (std::min)(darkHops_ + 1, 100U) : 0;
    brightHops_ = wash ? (std::min)(brightHops_ + 1, 100U) : 0;
    if (!submerged_ && darkHops_ >= 12) {
        submerged_ = true;
        swimming_ = 0;
        suggest(WaterEvent::Dive, 0.90F);
    }
    if (submerged_ && brightHops_ >= 4) {
        submerged_ = false;
        suggest(WaterEvent::Surface, 0.92F);
        strokeGap_ = 0;
        context_ = 500;
    }
    if (submerged_) {
        if (darkHops_ >= 30) {
            suggest(WaterEvent::Underwater, 0.85F);
            context_ = 500;
        }
        return;
    }
    if (wash && rising && strokeGap_ >= 32) {
        if (strokeGap_ <= 200) swimming_ = 130;
        strokeGap_ = 0;
        context_ = 500;
    }
    washHops_ = wash ? (std::min)(washHops_ + 1, 100U) : 0;
    if (swimming_ && audible) suggest(WaterEvent::Swim, 0.85F);
    else if (washHops_ >= 45) {
        suggest(WaterEvent::Waves, 0.80F);
        context_ = 500;
    }
}

WaterVoices::WaterVoices(Apex6WaterMix mix) : mix_(mix) { mix_.bound(); }
void WaterVoices::reset() noexcept { voices_ = {}; }

void WaterVoices::observe(const WaterFrame& frame) noexcept {
    using M = Apex6WaterMix;
    // Competing binary classifiers may all respond to the same splash.
    // Play the strongest passing category, preferring personal classifiers.
    std::size_t winner = kWaterCount;
    float best = 0;
    for (std::size_t i = 0; i < kWaterCount; ++i) {
        const auto* params = mix_.values.data() + i * M::Fields;
        if (!params[M::Strength] || frame.level <= 0.0005F ||
            frame.scores[i] * 100 < params[M::Threshold]) continue;
        const float rank = frame.scores[i] + ((frame.trained & (1U << i)) ? 1.0F : 0.0F);
        if (rank > best) {
            winner = i;
            best = rank;
        }
    }
    for (std::size_t i = 0; i < kWaterCount; ++i) {
        auto& v = voices_[i];
        const auto event = static_cast<WaterEvent>(i);
        if (winner != i) {
            v.evidence = 0;
            if (v.quiet < 12) ++v.quiet;
            if (v.quiet == 12) v.armed = true;
            if (continuous(event) && (v.quiet >= 5 || winner != kWaterCount)) v.target = 0;
            continue;
        }
        v.quiet = 0;
        const bool learned = (frame.trained & (1U << i)) != 0;
        const unsigned needed = continuous(event) ? 4 : (learned ? 2 : 1);
        v.evidence = (std::min)(v.evidence + 1, needed);
        if (v.evidence < needed) continue;
        if (!v.active && (v.armed || continuous(event))) {
            v.active = true;
            v.learned = learned;
            v.armed = false;
            v.phase = 0;
            v.age = 0;
        }
        if (v.active) v.target = frame.level / (frame.level + 0.018);
    }
}

std::array<double, 2> WaterVoices::next(bool quietBlock) noexcept {
    using M = Apex6WaterMix;
    std::array<double, 2> output{};
    for (std::size_t i = 0; i < kWaterCount; ++i) {
        auto& v = voices_[i];
        if (!v.active) continue;
        const auto event = static_cast<WaterEvent>(i);
        const auto* params = mix_.values.data() + i * M::Fields;
        const auto duration = params[M::Duration];
        const double t = static_cast<double>(v.age) / duration;
        v.gain += (v.target - v.gain) * (v.target > v.gain ? 0.16 : 0.035);
        const double wave = std::sin(v.phase) * v.gain * params[M::Strength] / 100.0;
        v.phase = std::fmod(v.phase + tau * params[M::Frequency] / 1000.0, tau);
        double envelope = 0;
        double pan = 0;
        switch (event) {
        case WaterEvent::Entry:      envelope = 90 * std::exp(-4 * t); break;
        case WaterEvent::Swim:       envelope = 38; pan = 0.85 * std::sin(tau * t); break;
        case WaterEvent::Dive:       envelope = 68 * t * (std::min)(1.0, 6 * (1 - t)); break;
        case WaterEvent::Underwater: envelope = 24 + 4 * std::sin(tau * t); break;
        case WaterEvent::Surface:    envelope = 72 * std::exp(-5 * t); break;
        case WaterEvent::Waves:      envelope = 26 * (1 - std::cos(tau * t)); break;
        default: break;
        }
        if (!continuous(event)) envelope *= (std::min)(1.0, (duration - v.age) / 18.0);
        // Preserve gaps in the original stereo texture for rule-based effects.
        if (!quietBlock || v.learned) {
            output[0] += wave * envelope * (1 + pan);
            output[1] += wave * envelope * (1 - pan);
        }
        if (++v.age >= duration) {
            if (continuous(event)) v.age = 0;
            else v.active = false;
        }
        if (!v.target && v.gain < 0.001) v.active = false;
        if (!v.active) v.gain = v.target = 0;
    }
    return output;
}

} // namespace asb::dualsense
