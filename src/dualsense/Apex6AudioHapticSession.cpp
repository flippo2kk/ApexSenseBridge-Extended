#include "dualsense/Apex6AudioHapticSession.h"

#include <algorithm>
#include <tuple>
#include <cmath>

namespace asb::dualsense {
namespace {

constexpr auto kPollInterval = std::chrono::milliseconds(250);

} // namespace

Apex6RecognizedHapticsConfig apex6AudioHapticConfig(const Apex6AudioHapticSettings& settings) {
    Apex6RecognizedHapticsConfig config;
    config.haptics.translator.eventFocus = 5.0;
    config.haptics.translator.eventReleaseFocus = 2.0;
    config.haptics.makeup.initialGain = 4.0;
    config.haptics.makeup.maximumGain = 12.0;
    config.haptics.makeup.targetRms = 0.4;
    config.gate.delayMs = static_cast<double>(settings.delayMs);
    using Mix = Apex6AudioMix;
    const auto& mix = settings.mix;
    for (std::size_t i = 0; i < kApex6EffectCount; ++i)
        config.gate.effects.strength[i] = mix[static_cast<Mix::Index>(i)] / 100.0;
    config.gate.waterStrength = mix[Mix::Water] / 100.0;
    config.gate.water = mix.water;
    config.gate.water.bound();
    config.gate.actionStrength = mix[Mix::Action] / 100.0;
    config.gate.lowScore *= mix[Mix::Threshold] / 100.0;
    config.gate.highScore *= mix[Mix::Threshold] / 100.0;
    config.gate.floor = mix[Mix::Floor] / 100.0;
    config.gate.rhythmFrequencyHz = mix[Mix::RhythmHz];
    auto& translator = config.haptics.translator;
    translator.attackMs = mix[Mix::AttackMs];
    const auto db = [](double percent) {
        return percent == 0 ? -1000.0 : 20.0 * std::log10(percent / 100.0);
    };
    translator.lowGainDb += db(mix[Mix::Bass]);
    for (std::size_t i = 0; i < translator.bands.size(); ++i)
        translator.bands[i].gainDb += db(mix[static_cast<Mix::Index>(Mix::Mid + i)]);
    config.gate.rhythmStrength = static_cast<double>(settings.hoovesPercent) / 100.0;
    const auto& detail = config.gate.water.values;
    auto& effects = config.gate.effects;
    for (std::size_t i = 0; i < kApex6EffectCount; ++i) {
        const auto* row = detail.data() + (kExtraCount + i) * Apex6WaterMix::Fields;
        effects.strength[i] *= row[0] / 100.0;
        effects.frequency[i] = row[1];
        effects.duration[i] = row[2];
        effects.threshold[i] = row[3] / 100.0;
    }
    effects.engineOnScore = effects.threshold.back();
    effects.engineOffScore = effects.engineOnScore * 2 / 3;
    config.gate.rhythmStrength *= detail[52] / 100.0;
    config.gate.rhythmFrequencyHz += static_cast<double>(detail[53]) - 70;
    config.gate.rhythmScore = detail[55] / 100.0;
    return config;
}

Apex6AudioHapticSession::Apex6AudioHapticSession(
    Apex6HapticArbiter::Sink sink, std::vector<std::uint8_t> model, SourceFactory factory,
    Log log, std::chrono::milliseconds retryDelay)
    : arbiter_(std::move(sink)), model_(std::move(model)), factory_(std::move(factory)),
      log_(std::move(log)), retryDelay_(retryDelay) {
    if (model_.empty()) return;
    Apex6RecognizedHaptics probe;
    std::string error;
    if (probe.parse(model_, error)) return;
    model_.clear();
    if (log_) log_("the sound recognition model was refused: " + error);
}

Apex6AudioHapticSession::~Apex6AudioHapticSession() { stop(); }

void Apex6AudioHapticSession::update(const Apex6AudioHapticSettings& settings) {
    auto bounded = settings;
    bounded.strengthPercent = (std::min)(bounded.strengthPercent, Apex6AudioHapticSettings::kMaximumStrengthPercent);
    bounded.delayMs = (std::min)(bounded.delayMs, Apex6AudioHapticSettings::kMaximumDelayMs);
    bounded.hoovesPercent = (std::min)(bounded.hoovesPercent, Apex6AudioHapticSettings::kMaximumHoovesPercent);
    std::lock_guard lock(mutex_);
    if (stopping_ || bounded == settings_) return;
    settings_ = bounded;
    strengthPercent_.store(bounded.strengthPercent, std::memory_order_relaxed);
    keepGameVibration_.store(bounded.keepGameVibration, std::memory_order_relaxed);
    if (model_.empty()) {
        status_.state = bounded.enabled ? Apex6AudioHapticState::ModelMissing : Apex6AudioHapticState::Off;
        return;
    }
    dirty_ = true;
    if (!worker_.joinable()) {
        if (!bounded.enabled) return;
        worker_ = std::thread([this] { run(); });
    }
    changed_.notify_all();
}

void Apex6AudioHapticSession::stop() noexcept {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    if (worker_.joinable()) worker_.join();
}

Apex6AudioHapticStatus Apex6AudioHapticSession::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

void Apex6AudioHapticSession::setState(Apex6AudioHapticState state, std::uint32_t processId) {
    std::lock_guard lock(mutex_);
    status_.state = state;
    status_.processId = processId;
}

void Apex6AudioHapticSession::rebuild(const Apex6AudioHapticSettings& settings) {
    auto pipeline = std::make_unique<Apex6FusedHaptics>(apex6AudioHapticConfig(settings));
    std::string ignored;
    (void)pipeline->parse(model_, ignored);
    std::lock_guard lock(pipelineMutex_);
    pipeline_ = std::move(pipeline);
    recognitionPeak_.store(0, std::memory_order_relaxed);
    background_ = false;
    backgroundFrames_ = 0;
}

void Apex6AudioHapticSession::native(const DualSenseFeedback& feedback) {
    if (feedback.requestsRumbleUpdate()) {
        const Apex6GameRumble rumble{feedback.rumbleLeft, feedback.rumbleRight};
        std::lock_guard lock(rumbleMutex_);
        if (rumble != latestRumble_) {
            latestRumble_ = rumble;
            if (rumbleQueue_.size() == kLongestRumbleQueue) rumbleQueue_.pop_front();
            rumbleQueue_.push_back({Clock::now(), rumble});
        }
    }
    arbiter_.native(feedback);
}

void Apex6AudioHapticSession::process(const float* interleavedStereo, std::size_t frames, bool focused) {
    std::lock_guard lock(pipelineMutex_);
    capturedFrames_.fetch_add(static_cast<std::uint32_t>(frames), std::memory_order_relaxed);
    if (!focused) {
        if (!background_) {
            pipeline_->reset();
            recognitionPeak_.store(0, std::memory_order_relaxed);
            background_ = true;
            backgroundFrames_ = 0;
            heardRumble_.clear();
            playedRumble_ = {};
        }
        {
            std::lock_guard rumbleLock(rumbleMutex_);
            rumbleQueue_.clear();
            latestRumble_ = {};
        }
        // Keep the translator's arbitration alive with neutral motor frames.
        // Skip recognition and audio conversion entirely while unfocused.
        constexpr auto framesPerBlock = 48 * Apex6AudioHapticPipeline::kBlockSamples;
        backgroundFrames_ += frames;
        DualSenseFeedback neutral{};
        neutral.kind = FeedbackKind::AudioHapticWaveform;
        while (backgroundFrames_ >= framesPerBlock) {
            (void)arbiter_.translated(neutral);
            backgroundFrames_ -= framesPerBlock;
        }
        return;
    }
    if (background_) {
        background_ = false;
        backgroundFrames_ = 0;
    }
    const auto now = Clock::now();
    {
        std::lock_guard rumbleLock(rumbleMutex_);
        heardRumble_.insert(heardRumble_.end(), rumbleQueue_.begin(), rumbleQueue_.end());
        rumbleQueue_.clear();
    }
    const bool keep = keepGameVibration_.load(std::memory_order_relaxed);
    pipeline_->setStrength(static_cast<double>(strengthPercent_.load(std::memory_order_relaxed)) / 100.0);
    pipeline_->process(
        interleavedStereo, frames,
        [&](unsigned millisecondsAgo) {
            const auto at = now - std::chrono::milliseconds(millisecondsAgo);
            while (!heardRumble_.empty() && heardRumble_.front().at <= at) {
                playedRumble_ = heardRumble_.front().rumble;
                heardRumble_.pop_front();
            }
            return keep ? playedRumble_ : Apex6GameRumble{};
        },
        [this](const DualSenseFeedback& feedback) {
            if (!arbiter_.translated(feedback)) return;
            const auto nonzero = [](const auto& samples) {
                return std::any_of(samples.begin(), samples.end(), [](auto value) { return value != 0; });
            };
            if (nonzero(feedback.leftHapticSamples) || nonzero(feedback.rightHapticSamples) ||
                nonzero(feedback.leftHapticSamples2k) || nonzero(feedback.rightHapticSamples2k)) {
                activeOutputBlocks_.fetch_add(1, std::memory_order_relaxed);
            }
        });
    recognitionPeak_.store(pipeline_->recognitionPeak(), std::memory_order_relaxed);
}

void Apex6AudioHapticSession::run() {
    std::unique_ptr<GameAudioSource> source;
    std::uint32_t capturedProcess = 0;
    std::uint32_t finishedProcess = 0;
    std::uint32_t yieldedProcess = 0;
    std::tuple<unsigned, unsigned, Apex6AudioMix> built;
    auto retryAt = std::chrono::steady_clock::time_point{};
    std::string lastError;

    const auto release = [&] {
        if (source) source->stop();
        source.reset();
        arbiter_.endTranslation();
        capturedProcess = 0;
    };
    const auto fail = [&](const std::string& error, std::uint32_t processId) {
        if (log_ && error != lastError) log_(error);
        lastError = error;
        retryAt = std::chrono::steady_clock::now() + retryDelay_;
        setState(Apex6AudioHapticState::Failed, processId);
    };

    for (;;) {
        Apex6AudioHapticSettings wanted;
        {
            std::unique_lock lock(mutex_);
            changed_.wait_for(lock, kPollInterval, [this] { return stopping_ || dirty_; });
            if (stopping_) break;
            dirty_ = false;
            wanted = settings_;
        }

        if (!wanted.enabled) {
            release();
            finishedProcess = 0;
            yieldedProcess = 0;
            retryAt = {};
            setState(Apex6AudioHapticState::Off, 0);
            continue;
        }

        if (source && capturedProcess != wanted.processId) {
            release();
            retryAt = {};
        }
        if (source && arbiter_.gameOwnsHaptics()) {
            yieldedProcess = capturedProcess;
            release();
            if (log_) log_("the game plays its own haptics; the translation of its sound is paused");
        }
        if (source && !source->running()) {
            const bool exited = source->processExited();
            const auto error = source->error();
            const auto process = capturedProcess;
            release();
            if (exited) finishedProcess = process;
            else fail(error.empty() ? "the sound capture stopped" : error, process);
        }

        arbiter_.refresh();
        const auto shape = std::make_tuple(wanted.delayMs, wanted.hoovesPercent, wanted.mix);
        if (source) {
            if (shape != built) rebuild(wanted);
            built = shape;
            continue;
        }
        if (wanted.processId == 0 || wanted.processId == finishedProcess) {
            setState(Apex6AudioHapticState::WaitingForGame, 0);
            continue;
        }
        finishedProcess = 0;
        if (wanted.processId == yieldedProcess) {
            setState(Apex6AudioHapticState::GameHaptics, wanted.processId);
            continue;
        }
        yieldedProcess = 0;
        if (std::chrono::steady_clock::now() < retryAt) continue;

        source = factory_ ? factory_() : nullptr;
        if (!source) {
            fail("sound capture is not available on this system", wanted.processId);
            continue;
        }
        rebuild(wanted);
        built = shape;
        capturedFrames_.store(0, std::memory_order_relaxed);
        activeOutputBlocks_.store(0, std::memory_order_relaxed);
        arbiter_.beginTranslation();
        std::string error;
        if (!source->start(wanted.processId,
                           [this](const float* samples, std::size_t frames, bool focused) {
                               process(samples, frames, focused);
                           },
                           error)) {
            release();
            fail(error, wanted.processId);
            continue;
        }
        capturedProcess = wanted.processId;
        lastError.clear();
        setState(Apex6AudioHapticState::Listening, capturedProcess);
        if (log_) log_("listening to process " + std::to_string(capturedProcess));
    }
    release();
    setState(Apex6AudioHapticState::Off, 0);
}

} // namespace asb::dualsense
