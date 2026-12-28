#include "dualsense/Apex6RecognizedHaptics.h"

namespace asb::dualsense {

Apex6AudioHapticConfig Apex6RecognizedHaptics::rhythmConfig(const Apex6RecognizedHapticsConfig& config) {
    auto haptics = config.haptics;
    haptics.translator.eventFocus = config.rhythmFocus;
    haptics.translator.eventReleaseFocus = config.rhythmReleaseFocus;
    return haptics;
}

Apex6RecognizedHaptics::Apex6RecognizedHaptics(const Apex6RecognizedHapticsConfig& config)
    : config_(config), action_(config.haptics), rhythm_(rhythmConfig(config)), gate_(config.gate) {}

bool Apex6RecognizedHaptics::load(const std::string& path, std::string& error) {
    return recognizer_.load(path, error);
}

bool Apex6RecognizedHaptics::parse(const std::vector<std::uint8_t>& bytes, std::string& error) {
    return recognizer_.parse(bytes, error);
}

void Apex6RecognizedHaptics::reset() {
    action_.reset();
    rhythm_.reset();
    recognizer_.reset();
    gate_.reset();
    peakHops_ = peakClass_ = recognitionPeak_ = 0;
    peakScore_ = 0;
}

void Apex6RecognizedHaptics::process(const float* interleavedStereo, std::size_t frames, const Sink& sink) {
    if (!recognizes()) {
        action_.process(interleavedStereo, frames, sink);
        return;
    }
    scores_.clear();
    rhythmScores_.clear();
    events_.clear();
    recognizer_.process(interleavedStereo, frames, scores_, rhythmic() ? &rhythmScores_ : nullptr,
                        expressive() ? &events_ : nullptr);
    for (std::size_t i = 0; i < events_.size(); ++i) {
        const auto consider = [&](float score, std::uint32_t target) {
            if (score > peakScore_) {
                peakClass_ = target;
                peakScore_ = score;
            }
        };
        for (std::uint32_t j = 0; j < kApex6EffectCount; ++j) consider(events_[i].effects[j], j + 1);
        if (i < rhythmScores_.size()) consider(rhythmScores_[i], kApex6EffectCount + 1);
        const auto& water = events_[i].water;
        for (std::uint32_t j = 0; j < kExtraCount; ++j) {
            if (water.level > 0.0005F && (water.trained & (1U << j)))
                consider(water.scores[j], kApex6EffectCount + 2 + j);
        }
        if (++peakHops_ * Apex6EventRecognizer::kHopMs == 1000) {
            const auto percent = static_cast<std::uint32_t>(peakScore_ * 100 + 0.5F);
            recognitionPeak_ = percent == 0 ? 0 : (peakClass_ << 16) | (percent << 24);
            peakHops_ = peakClass_ = 0;
            peakScore_ = 0;
        }
    }
    gate_.addScores(scores_, rhythmScores_, events_);
    if (!rhythmic()) {
        action_.process(interleavedStereo, frames, [&](const DualSenseFeedback& feedback) {
            gate_.handle(feedback, sink);
        });
        return;
    }
    rhythmMessages_.clear();
    rhythm_.process(interleavedStereo, frames, [&](const DualSenseFeedback& feedback) {
        rhythmMessages_.push_back(feedback);
    });
    std::size_t next = 0;
    bool awake = false;
    action_.process(interleavedStereo, frames, [&](const DualSenseFeedback& feedback) {
        if (feedback.kind != FeedbackKind::AudioHapticWaveform) {
            awake = true;
            gate_.handle(feedback, sink);
            return;
        }
        const DualSenseFeedback* softer = nullptr;
        while (next < rhythmMessages_.size() && !softer) {
            const auto& message = rhythmMessages_[next++];
            if (message.kind == FeedbackKind::AudioHapticWaveform) softer = &message;
            else if (!awake) gate_.handle(message, sink);
        }
        awake = false;
        gate_.handle(feedback, sink, softer);
    });
}

} // namespace asb::dualsense
