#pragma once

#include "dualsense/Apex6EffectVoices.h"
#include "dualsense/Apex6Water.h"
#include "dualsense/DualSenseFeedback.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace asb::dualsense {

struct Apex6EventFrame {
    Apex6EffectScores effects{};
    float waterLevel = 0.0F;
    bool splash = false;
    WaterFrame water{};
};

class Apex6EventRecognizer {
public:
    static constexpr std::size_t kInputRate = 48000;
    static constexpr std::size_t kHopMs = 10;
    static constexpr std::size_t kAvailableAfterMs = 27;

    Apex6EventRecognizer();

    [[nodiscard]] bool load(const std::string& path, std::string& error);
    [[nodiscard]] bool parse(const std::vector<std::uint8_t>& bytes, std::string& error);
    [[nodiscard]] bool loaded() const noexcept { return hidden_ != 0; }
    [[nodiscard]] bool hasRhythm() const noexcept { return rhythmOutput_ < outputs_; }
    [[nodiscard]] bool hasEffects() const noexcept { return hasEffects_; }
    void process(const float* interleavedStereo, std::size_t frames, std::vector<float>& scores,
                 std::vector<float>* rhythm = nullptr, std::vector<Apex6EventFrame>* events = nullptr,
                 std::vector<float>* hiddenStates = nullptr);
    void reset();

private:
    friend class Apex6SoundTrainer;
    static constexpr std::size_t kTaps = 145;
    static constexpr std::size_t kDecimation = 3;
    static constexpr std::size_t kWindow = 400;
    static constexpr std::size_t kHop = 160;
    static constexpr std::size_t kTransform = 512;
    static constexpr std::size_t kBins = kTransform / 2 + 1;
    static constexpr std::size_t kMels = 64;

    using Spectrum = std::array<float, kBins>;
    void analyse(const float* window, Spectrum& magnitude);
    void advance();
    [[nodiscard]] float score(std::size_t output) const;
    void analyseSplash(const Spectrum& magnitude, Apex6EventFrame& event);

    // Optional WTR1 trailer after the original ASBE output biases.
    static constexpr std::uint32_t kWaterMagic = 0x31525457U;
    std::size_t baseBytes_ = 0;
    std::uint32_t waterMask_ = 0;
    std::array<std::vector<float>, kExtraCount> waterWeights_;
    unsigned whistleHops_ = 0;
    WaterDetector waterDetector_;
    float bodyBackground_ = 0.0F;
    float sprayBackground_ = 0.0F;
    unsigned splashEvidence_ = 0;
    unsigned splashCooldown_ = 0;

    std::array<float, kTaps> taps_{};
    std::array<float, kWindow> hann_{};
    std::vector<float> melWeights_;
    std::array<float, kTransform / 2> cosine_{};
    std::array<float, kTransform / 2> sine_{};
    std::array<float, kTransform> real_{};
    std::array<float, kTransform> imaginary_{};
    std::array<float, kMels> mel_{};
    std::array<float, kMels> previousMel_{};
    bool hasPrevious_ = false;

    std::vector<float> input_;
    std::vector<float> decimated_;

    std::size_t projection_ = 0;
    std::size_t hidden_ = 0;
    std::size_t outputs_ = 0;
    std::size_t rhythmOutput_ = 0;
    std::size_t secondActionOutput_ = 0;
    std::array<std::size_t, kApex6EffectCount> effectOutputs_{};
    bool hasEffects_ = false;
    float mean_ = 0.0F;
    float deviation_ = 1.0F;
    std::vector<float> projectionWeights_;
    std::vector<float> projectionBias_;
    std::vector<float> inputWeights_;
    std::vector<float> stateWeights_;
    std::vector<float> inputBias_;
    std::vector<float> stateBias_;
    std::vector<float> outputWeights_;
    std::vector<float> outputBias_;
    std::vector<float> projected_;
    std::vector<float> state_;
    std::vector<float> fromInput_;
    std::vector<float> fromState_;
};

struct Apex6EventGateConfig {
    double lowScore = 0.1;
    double highScore = 0.5;
    double floor = 0.0;
    double delayMs = 180.0;
    double activeLevel = 8.0;
    double quietMs = 48.0;
    double smoothing = 0.03;
    double rhythmScore = 0.5;
    double rhythmStrength = 0.8;
    double rhythmFrequencyHz = 70.0;
    double rhythmDecayMs = 16.0;
    double effectStrength = 1.0;
    double actionStrength = 1.0;
    double waterStrength = 1.0;
    Apex6WaterMix water{};
    Apex6EffectVoicesConfig effects{};
};

class Apex6EventGate {
public:
    using Sink = std::function<void(const DualSenseFeedback&)>;

    explicit Apex6EventGate(const Apex6EventGateConfig& config = {});

    void addScores(const std::vector<float>& scores, const std::vector<float>& rhythm = {},
                   const std::vector<Apex6EventFrame>& events = {});
    void handle(const DualSenseFeedback& feedback, const Sink& sink, const DualSenseFeedback* rhythm = nullptr);
    [[nodiscard]] double delayMs() const noexcept;
    [[nodiscard]] double openPercent() const noexcept;
    [[nodiscard]] double beatsPerSecond() const noexcept;
    [[nodiscard]] const Apex6EffectVoices& voices() const noexcept { return voices_; }
    void reset();

private:
    struct Pending {
        DualSenseFeedback action;
        DualSenseFeedback rhythm;
    };

    struct Thump {
        std::size_t age = 0;
        double left = 0.0;
        double right = 0.0;
    };

    static constexpr std::size_t kThumpSamples = 70;
    static constexpr std::size_t kLevelBefore = 15;
    static constexpr std::size_t kLevelAfter = 50;

    void release(Pending pending, const Sink& sink);
    void startThump(const Pending& pending, std::size_t index);
    [[nodiscard]] bool followsGallop() noexcept;
    [[nodiscard]] std::array<double, 2> loudness(const Pending& pending, std::size_t index) const;
    [[nodiscard]] std::uint64_t heardScores() const noexcept;
    [[nodiscard]] double opening() const noexcept;

    Apex6EventGateConfig config_;
    std::size_t delayBlocks_ = 0;
    std::size_t queuedBlocks_ = 0;
    std::deque<Pending> queue_;
    std::deque<float> scores_;
    std::deque<float> rhythmScores_;
    std::deque<Apex6EventFrame> events_;
    std::uint64_t splashStart_ = 0;
    double splashGain_ = 0.0;
    bool splashActive_ = false;
    std::uint64_t firstScore_ = 0;
    std::uint64_t sample_ = 0;
    std::uint64_t quietSamples_ = 0;
    std::uint64_t activeSamples_ = 0;
    std::uint64_t openSamples_ = 0;
    std::uint64_t nextBeatScore_ = 0;
    std::array<std::uint64_t, 4> beatBefore_{};
    std::uint64_t lastStep_ = 0;
    bool expressive_ = false;
    std::uint64_t beats_ = 0;
    double current_ = 0.0;
    double blast_ = 0.0;
    Apex6BeatDetector detector_;
    std::vector<double> thumpShape_;
    unsigned whistleAge_ = 3000, whistleQuiet_ = 0;
    bool whistleArmed_ = true;
    double whistleGain_ = 0;
    std::vector<Thump> thumps_;
    Apex6EffectVoices voices_;
    WaterVoices waterVoices_;
    std::deque<std::array<double, 2>> rhythmHistory_;
};

} // namespace asb::dualsense
