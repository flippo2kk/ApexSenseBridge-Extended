#ifdef NDEBUG
#undef NDEBUG
#endif

#include "dualsense/Apex6AudioHapticSession.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace asb::dualsense;
using namespace std::chrono_literals;
using Clock = Apex6HapticArbiter::Clock;

DualSenseFeedback waveform(std::uint32_t sequence, std::int16_t value, bool wide = false) {
    DualSenseFeedback feedback{};
    feedback.kind = wide ? FeedbackKind::AudioHapticWaveform2k : FeedbackKind::AudioHapticWaveform;
    feedback.audioSequence = sequence;
    if (wide) feedback.leftHapticSamples2k.fill(value);
    else feedback.leftHapticSamples.fill(value);
    return feedback;
}

struct Output {
    std::mutex mutex;
    std::vector<DualSenseFeedback> received;

    Apex6HapticArbiter::Sink sink() {
        return [this](const DualSenseFeedback& feedback) {
            std::lock_guard lock(mutex);
            received.push_back(feedback);
        };
    }
    std::size_t size() {
        std::lock_guard lock(mutex);
        return received.size();
    }
    DualSenseFeedback last() {
        std::lock_guard lock(mutex);
        return received.back();
    }
};

void testNativePassesUnchanged() {
    Output output;
    Apex6HapticArbiter arbiter(output.sink());
    const auto now = Clock::now();
    for (const std::uint32_t sequence : {0xFFFFFFFEU, 0xFFFFFFFFU, 0U, 0U, 0xFFFFFFFFU, 5U}) {
        arbiter.native(waveform(sequence, 4000), now);
        assert(output.last().audioSequence == sequence);
    }
    assert(!arbiter.translated(waveform(1, 4000), now));
    assert(output.size() == 6);
    DualSenseFeedback report{};
    arbiter.native(report, now);
    assert(output.size() == 7 && output.last().kind == FeedbackKind::HidOutput);
}

void testTranslationReplacesSilentStream() {
    Output output;
    Apex6HapticArbiter arbiter(output.sink());
    auto now = Clock::now();
    arbiter.native(waveform(100, 0), now);
    arbiter.beginTranslation();
    assert(arbiter.translated(waveform(1, 9000), now));
    assert(output.size() == 2 && output.last().audioSequence == 101);
    assert(output.last().translatedGameAudio);
    arbiter.native(waveform(101, 0, true), now);
    arbiter.native(waveform(102, 50), now);
    assert(output.size() == 2);
    arbiter.translated(waveform(2, 9000), now);
    assert(output.last().audioSequence == 102);
    now += 300ms;
    arbiter.native(waveform(103, 0), now);
    assert(output.size() == 4 && output.last().audioSequence == 103);
    assert(!output.last().translatedGameAudio);
    arbiter.endTranslation();
    arbiter.native(waveform(104, 0), now);
    assert(output.last().audioSequence == 104);
}

void testGameHapticsWin() {
    Output output;
    Apex6HapticArbiter arbiter(output.sink());
    auto now = Clock::now();
    arbiter.beginTranslation();
    arbiter.translated(waveform(1, 9000), now);
    arbiter.native(waveform(500, 6000, true), now);
    assert(output.size() == 2 && output.last().kind == FeedbackKind::AudioHapticWaveform2k);
    assert(output.last().audioSequence == 2);
    assert(!arbiter.translated(waveform(2, 9000), now + 1s));
    assert(output.size() == 2);
    assert(!arbiter.gameOwnsHaptics());
    arbiter.translated(waveform(3, 9000), now + 2100ms);
    assert(output.size() == 3 && output.last().audioSequence == 3);
    for (unsigned index = 1; index < Apex6HapticArbiter::kGameHapticBlocks; ++index) {
        arbiter.native(waveform(500 + index, 6000), now + 3s);
    }
    assert(arbiter.gameOwnsHaptics());
    const auto before = output.size();
    arbiter.translated(waveform(4, 9000), now + 60s);
    assert(output.size() == before);
    arbiter.native(waveform(600, 0), now + 60s);
    assert(output.size() == before + 1);
    arbiter.beginTranslation();
    assert(!arbiter.gameOwnsHaptics());
}

void testRumbleMovesToTheTranslation() {
    Output output;
    Apex6HapticArbiter arbiter(output.sink());
    auto now = Clock::now();
    DualSenseFeedback report{};
    report.enableBits1 = 0x0D;
    report.rumbleLeft = 200;
    report.rumbleRight = 90;
    report.leftTriggerEffect[0] = 0x26;
    arbiter.beginTranslation();
    arbiter.native(report, now);
    assert(output.last().rumbleLeft == 200);
    arbiter.translated(waveform(1, 9000), now);
    assert(output.size() == 3);
    assert(output.received[1].requestsRumbleUpdate() && !output.received[1].hasRumble());
    assert(!output.received[1].hasTriggerEffect() && output.received[1].enableBits1 == 0x01);
    arbiter.native(report, now);
    assert(output.last().rumbleLeft == 0 && output.last().rumbleRight == 0);
    assert(output.last().enableBits1 == 0x0D && output.last().leftTriggerEffect[0] == 0x26);
    arbiter.refresh(now + 100ms);
    assert(output.size() == 4);
    arbiter.refresh(now + 1s);
    assert(output.size() == 5 && output.last().rumbleLeft == 200 && output.last().rumbleRight == 90);
    arbiter.translated(waveform(2, 9000), now + 1s);
    assert(output.size() == 7 && !output.received[5].hasRumble());
    arbiter.native(waveform(900, 6000), now + 1s);
    assert(output.size() == 9 && output.received[7].rumbleLeft == 200);
    arbiter.translated(waveform(3, 9000), now + 4s);
    assert(output.size() == 11 && !output.received[9].hasRumble());
    arbiter.endTranslation();
    assert(output.size() == 12 && output.last().rumbleLeft == 200);
    report.rumbleLeft = report.rumbleRight = 0;
    arbiter.native(report, now + 4s);
    arbiter.beginTranslation();
    arbiter.translated(waveform(4, 9000), now + 4s);
    arbiter.endTranslation();
    assert(output.size() == 14);
}

std::vector<std::uint8_t> openModel() {
    std::vector<std::uint8_t> bytes{'A', 'S', 'B', 'E'};
    const auto word = [&bytes](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    };
    const auto real = [&word](float value) { word(std::bit_cast<std::uint32_t>(value)); };
    constexpr std::uint32_t kProjection = 2;
    constexpr std::uint32_t kHidden = 2;
    constexpr std::uint32_t kOutputs = 2;
    for (const std::uint32_t value : {1U, 128U, kProjection, kHidden, kOutputs}) word(value);
    real(0.0F);
    real(1.0F);
    constexpr std::size_t kWeights = kProjection * 128 + kProjection + 3 * kHidden * kProjection +
                                     3 * kHidden * kHidden + 6 * kHidden + kOutputs * kHidden;
    for (std::size_t index = 0; index < kWeights; ++index) real(0.0F);
    real(8.0F);
    real(8.0F);
    return bytes;
}

struct FakeAudio {
    std::atomic_bool running{false};
    std::atomic_bool exited{false};
    std::atomic_bool refuse{false};
    std::atomic_uint starts{0};
    std::atomic_uint stops{0};
    std::atomic_uint32_t process{0};
    std::mutex mutex;
    GameAudioSource::Handler handler;

    void play(double seconds, double level, bool focused = true) {
        std::vector<float> samples(960);
        const auto packets = static_cast<int>(seconds * 100.0);
        for (int packet = 0; packet < packets; ++packet) {
            for (std::size_t frame = 0; frame < 480; ++frame) {
                const double time = static_cast<double>(packet * 480 + static_cast<int>(frame)) / 48000.0;
                const double beat = std::fmod(time, 0.5);
                const double value = level * std::exp(-beat * 20.0) * std::sin(2.0 * 3.14159265 * 60.0 * time);
                samples[frame * 2] = static_cast<float>(value);
                samples[frame * 2 + 1] = static_cast<float>(value);
            }
            std::lock_guard lock(mutex);
            if (handler) handler(samples.data(), 480, focused);
        }
    }
};

class FakeSource final : public GameAudioSource {
public:
    explicit FakeSource(std::shared_ptr<FakeAudio> audio) : audio_(std::move(audio)) {}
    bool start(std::uint32_t processId, Handler handler, std::string& error) override {
        ++audio_->starts;
        if (audio_->refuse) {
            error = "refused";
            return false;
        }
        std::lock_guard lock(audio_->mutex);
        audio_->handler = std::move(handler);
        audio_->process = processId;
        audio_->exited = false;
        audio_->running = true;
        return true;
    }
    void stop() noexcept override {
        std::lock_guard lock(audio_->mutex);
        audio_->handler = nullptr;
        audio_->running = false;
        ++audio_->stops;
    }
    bool running() const noexcept override { return audio_->running; }
    bool processExited() const noexcept override { return audio_->exited; }
    std::string error() const override { return audio_->exited ? std::string() : std::string("lost"); }

private:
    std::shared_ptr<FakeAudio> audio_;
};

template <typename Condition>
bool eventually(Condition condition) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return condition();
}

void testSessionFollowsTheGame() {
    Output output;
    auto audio = std::make_shared<FakeAudio>();
    Apex6AudioHapticSession session(output.sink(), openModel(),
                                    [audio] { return std::make_unique<FakeSource>(audio); }, {}, 20ms);
    const auto state = [&](Apex6AudioHapticState wanted) {
        return eventually([&] { return session.status().state == wanted; });
    };
    assert(session.status() == Apex6AudioHapticStatus{});
    Apex6AudioHapticSettings settings;
    settings.processId = 40;
    session.update(settings);
    std::this_thread::sleep_for(20ms);
    assert(audio->starts == 0);

    settings.processId = 0;
    settings.enabled = true;
    session.update(settings);
    assert(state(Apex6AudioHapticState::WaitingForGame));

    settings.processId = 40;
    session.update(settings);
    assert(state(Apex6AudioHapticState::Listening));
    assert(audio->process == 40U && session.status().processId == 40U);
    audio->play(1.2, 0.5);
    const auto felt = [&] {
        std::lock_guard lock(output.mutex);
        for (const auto& feedback : output.received) {
            for (const auto sample : feedback.leftHapticSamples) {
                if (sample != 0) return true;
            }
        }
        return false;
    };
    assert(felt());

    audio->exited = true;
    audio->running = false;
    assert(state(Apex6AudioHapticState::WaitingForGame));
    const auto starts = audio->starts.load();
    std::this_thread::sleep_for(300ms);
    assert(audio->starts == starts);

    settings.processId = 44;
    session.update(settings);
    assert(state(Apex6AudioHapticState::Listening) && audio->process == 44U);
    audio->play(0.1, 0.5);
    for (std::uint32_t index = 0; index < 30; ++index) session.native(waveform(index, 8000));
    assert(state(Apex6AudioHapticState::GameHaptics) && !audio->running);

    settings.processId = 48;
    session.update(settings);
    assert(state(Apex6AudioHapticState::Listening));
    settings.enabled = false;
    session.update(settings);
    assert(state(Apex6AudioHapticState::Off) && !audio->running);

    audio->refuse = true;
    settings.enabled = true;
    session.update(settings);
    assert(state(Apex6AudioHapticState::Failed));
    audio->refuse = false;
    assert(state(Apex6AudioHapticState::Listening));
    audio->running = false;
    assert(eventually([&] { return audio->running.load(); }));
    session.stop();
    assert(!audio->running && session.status().state == Apex6AudioHapticState::Off);
    session.native(waveform(900, 8000));
    session.update({});
}

std::vector<int> renderStrength(unsigned strength, unsigned delayMs) {
    Output output;
    auto audio = std::make_shared<FakeAudio>();
    Apex6AudioHapticSession session(output.sink(), openModel(),
                                    [audio] { return std::make_unique<FakeSource>(audio); });
    Apex6AudioHapticSettings settings;
    settings.enabled = true;
    settings.processId = 8;
    settings.strengthPercent = strength;
    settings.delayMs = delayMs;
    session.update(settings);
    assert(eventually([&] { return session.status().state == Apex6AudioHapticState::Listening; }));
    audio->play(1.5, 0.3);
    session.stop();
    std::vector<int> samples;
    for (const auto& feedback : output.received) {
        if (feedback.kind != FeedbackKind::AudioHapticWaveform) continue;
        for (const auto sample : feedback.leftHapticSamples) samples.push_back(sample);
    }
    return samples;
}

void testStrengthAndDelay() {
    const auto normal = renderStrength(100, 104);
    const auto half = renderStrength(50, 104);
    const auto none = renderStrength(0, 104);
    const auto late = renderStrength(100, 200);
    assert(normal.size() == half.size() && normal.size() == none.size());
    assert(late.size() == normal.size());
    bool active = false;
    for (std::size_t index = 0; index < normal.size(); ++index) {
        assert(std::abs(half[index] * 2 - normal[index]) <= 2 && none[index] == 0);
        if (index < 104) assert(normal[index] == 0);
        if (index + 96 < late.size()) assert(late[index + 96] == normal[index]);
        active = active || normal[index] != 0;
    }
    assert(active);
}

void testBackgroundAudioIsSilent() {
    Output output;
    auto audio = std::make_shared<FakeAudio>();
    Apex6AudioHapticSession session(output.sink(), openModel(),
                                    [audio] { return std::make_unique<FakeSource>(audio); });
    Apex6AudioHapticSettings settings;
    settings.enabled = true;
    settings.processId = 8;
    session.update(settings);
    assert(eventually([&] { return session.status().state == Apex6AudioHapticState::Listening; }));
    audio->play(1.2, 0.5);
    const auto activeBefore = session.activeOutputBlocks();
    assert(activeBefore > 0);

    const auto backgroundStart = output.size();
    audio->play(1.2, 0.9, false);
    assert(session.activeOutputBlocks() == activeBefore);
    const auto backgroundEnd = output.size();
    assert(backgroundEnd > backgroundStart);
    {
        std::lock_guard lock(output.mutex);
        for (auto index = backgroundStart; index < backgroundEnd; ++index) {
            const auto& feedback = output.received[index];
            assert(feedback.translatedGameAudio);
            assert(feedback.kind == FeedbackKind::AudioHapticWaveform);
            for (const auto sample : feedback.leftHapticSamples) assert(sample == 0);
            for (const auto sample : feedback.rightHapticSamples) assert(sample == 0);
        }
    }

    audio->play(0.5, 0);
    assert(session.activeOutputBlocks() == activeBefore);
    audio->play(1.2, 0.5);
    assert(session.activeOutputBlocks() > activeBefore);
    assert(audio->starts == 1);
    session.stop();
}

struct Felt {
    std::vector<int> samples;
    unsigned directRumble = 0;
};

Felt playRumble(bool keep, bool rumble) {
    Output output;
    auto audio = std::make_shared<FakeAudio>();
    Apex6AudioHapticSession session(output.sink(), openModel(),
                                    [audio] { return std::make_unique<FakeSource>(audio); });
    Apex6AudioHapticSettings settings;
    settings.enabled = true;
    settings.processId = 8;
    settings.keepGameVibration = keep;
    session.update(settings);
    assert(eventually([&] { return session.status().state == Apex6AudioHapticState::Listening; }));
    DualSenseFeedback report{};
    report.enableBits1 = 0x03;
    audio->play(0.2, 0.0);
    report.rumbleLeft = rumble ? 220 : 0;
    session.native(report);
    std::this_thread::sleep_for(20ms);
    audio->play(0.12, 0.0);
    report.rumbleLeft = 0;
    session.native(report);
    std::this_thread::sleep_for(20ms);
    audio->play(0.5, 0.0);
    session.stop();
    Felt felt;
    for (const auto& feedback : output.received) {
        if (feedback.hasRumble()) ++felt.directRumble;
        if (feedback.kind != FeedbackKind::AudioHapticWaveform) continue;
        for (const auto sample : feedback.leftHapticSamples) felt.samples.push_back(sample);
    }
    return felt;
}

void testGameRumbleIsPlayedWithTheSound() {
    const auto kept = playRumble(true, true);
    assert(kept.directRumble == 0);
    std::size_t first = kept.samples.size();
    std::size_t last = 0;
    int highest = 0;
    for (const auto sample : kept.samples) highest = (std::max)(highest, std::abs(sample));
    for (std::size_t index = 0; index < kept.samples.size(); ++index) {
        if (std::abs(kept.samples[index]) * 5 < highest) continue;
        first = (std::min)(first, index);
        last = index;
    }
    assert(highest > 8000);
    assert(first >= 190 + 104 && first < 230 + 104);
    assert(last > first + 80 && last < first + 220);
    for (const auto& silent : {playRumble(false, true), playRumble(true, false)}) {
        assert(silent.directRumble == 0);
        for (const auto sample : silent.samples) assert(sample == 0);
    }
}

void testMissingModel() {
    for (const auto& model : {std::vector<std::uint8_t>{}, std::vector<std::uint8_t>(64, 7)}) {
        Output output;
        auto audio = std::make_shared<FakeAudio>();
        Apex6AudioHapticSession session(output.sink(), model,
                                        [audio] { return std::make_unique<FakeSource>(audio); });
        Apex6AudioHapticSettings settings;
        settings.enabled = true;
        settings.processId = 8;
        session.update(settings);
        assert(session.status().state == Apex6AudioHapticState::ModelMissing);
        std::this_thread::sleep_for(20ms);
        assert(audio->starts == 0);
        session.native(waveform(7, 8000));
        assert(output.size() == 1 && output.last().audioSequence == 7);
        settings.enabled = false;
        session.update(settings);
        assert(session.status().state == Apex6AudioHapticState::Off);
    }
}

void testFeltSettings() {
    const auto config = apex6AudioHapticConfig({});
    assert(config.haptics.translator.eventFocus == 5.0 && config.haptics.translator.eventReleaseFocus == 2.0);
    assert(config.haptics.makeup.initialGain == 4.0 && config.haptics.makeup.maximumGain == 12.0);
    assert(config.haptics.makeup.targetRms == 0.4 && config.gate.delayMs == 104.0 && config.gate.floor == 0.0);
    assert(config.gate.rhythmStrength == 0.8 && config.gate.rhythmScore == 0.6);
    assert(config.gate.actionStrength == 1 && config.gate.waterStrength == 1);
    assert(config.haptics.translator.lowGainDb == 0 && config.haptics.translator.bands[2].gainDb == 10);
    Apex6AudioHapticSettings settings;
    settings.mix.values = {15, 50, 100, 160, 0, 300, 0, 75, 120, 25, 50, 200, 0, 100, 4, 95};
    const auto custom = apex6AudioHapticConfig(settings);
    assert(custom.gate.effects.strength[3] == 1.6 && custom.gate.effects.strength[4] == 0);
    assert(custom.gate.effects.strength[5] == 2 && custom.gate.rhythmFrequencyHz == 95);
    assert(custom.gate.actionStrength == 0.75 && custom.gate.waterStrength == 0);
    assert(custom.gate.highScore == 0.6 && custom.gate.floor == 0.25);
    assert(custom.haptics.translator.lowGainDb < -6 && custom.haptics.translator.attackMs == 4);
    assert(custom.haptics.translator.bands[0].gainDb > 12 && custom.haptics.translator.bands[1].gainDb < -100);
    auto gateConfig = custom.gate;
    gateConfig.delayMs = 0;
    gateConfig.floor = 1;
    Apex6EventGate gate(gateConfig);
    auto sound = waveform(1, 20000);
    gate.handle(sound, [](const auto& result) { assert(result.leftHapticSamples[0] == 15000); });
}

void testWaterTransitions() {
    WaterDetector detector;
    const auto observe = [&](int hops, bool splash, bool diffuse, bool rising, bool muffled) {
        WaterFrame frame;
        for (int n = 0; n < hops; ++n) {
            frame = {};
            frame.level = 0.1F;
            detector.update(frame, splash, diffuse, rising, muffled, false);
        }
        return frame.scores;
    };
    const WaterScores none{};
    assert(observe(60, false, true, false, false) == none);
    assert(observe(1, true, true, true, false)[0] > 0);
    assert(observe(45, false, true, false, false)[5] > 0);
    assert(observe(1, false, true, true, false)[1] > 0);
    WaterFrame silence{};
    detector.update(silence, false, false, false, false, false);
    assert(silence.scores == none);
    assert(observe(12, false, false, false, true)[2] > 0);
    assert(observe(18, false, false, false, true)[3] > 0);
    assert(observe(4, false, true, false, false)[4] > 0);
    observe(501, false, false, false, false);
    assert(observe(60, false, true, false, false) == none);

    WaterFrame personal{};
    personal.trained = 1;
    personal.level = 0.1F;
    personal.scores[0] = 0.1F;
    detector.update(personal, true, true, true, false, false);
    assert(personal.scores[0] == 0.1F);
}

void testWaterVoices() {
    Apex6WaterMix mix;
    for (std::size_t i = 0; i < kWaterCount; ++i) {
        WaterFrame frame;
        frame.level = 0.1F;
        frame.trained = 1U << i;
        frame.scores[i] = 0.1F;
        WaterVoices voices(mix);
        for (int n = 0; n < 10; ++n) voices.observe(frame);
        for (int n = 0; n < 100; ++n) assert(voices.next()[0] == 0);
        frame.scores[i] = 0.98F;
        auto muted = mix;
        muted.values[i * Apex6WaterMix::Fields] = 0;
        WaterVoices disabled(muted);
        double peak = 0, panMin = 0, panMax = 0;
        for (int n = 0; n < 3200; ++n) {
            if (n % 10 == 0) {
                voices.observe(frame);
                disabled.observe(frame);
            }
            const auto v = voices.next();
            assert(disabled.next()[0] == 0);
            peak = (std::max)(peak, std::abs(v[0]));
            const double pan = std::abs(v[0]) - std::abs(v[1]);
            panMin = (std::min)(panMin, pan);
            panMax = (std::max)(panMax, pan);
            // Learned impulses start on the second 10 ms observation.
            if (i == 0 || i == 2 || i == 4) {
                const auto end = 10 + mix.values[i * Apex6WaterMix::Fields + Apex6WaterMix::Duration];
                if (n < 10 || static_cast<unsigned>(n) >= end) assert(v[0] == 0);
            }
        }
        assert(peak > 1);
        if (i == 1) assert(panMin < -10 && panMax > 10);
        voices.reset();
        assert(voices.next()[0] == 0);
    }
}

void testWaterRecognition(const std::vector<std::uint8_t>& original) {
    auto model = original;
    const auto appendWord = [&](std::uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8)
            model.push_back(static_cast<std::uint8_t>(value >> shift));
    };
    appendWord(0x31525457U);
    appendWord(1U << 1);
    const auto hidden = original[16] + original[17] * 256U;
    for (std::size_t i = 0; i < kWaterCount; ++i) {
        model.resize(model.size() + hidden * sizeof(float), 0);
        appendWord(std::bit_cast<std::uint32_t>(8.0F));
    }
    std::string error;
    Apex6EventRecognizer net;
    assert(net.parse(model, error));
    std::vector<float> input(48000 * 2);
    for (unsigned t = 0; t < 48000; ++t)
        input[2*t] = input[2*t+1] = 0.2F * std::sin(0.06F * t);
    std::vector<float> scores;
    std::vector<Apex6EventFrame> events;
    net.process(input.data(), input.size()/2, scores, nullptr, &events);
    assert(events.size() > 90);
    for (const auto& event : events) {
        assert(event.water.trained == 2 && event.water.scores[1] > 0.99F);
        assert(event.water.scores[0] == 0 && event.water.scores[4] == 0);
    }
    auto config = apex6AudioHapticConfig({});
    config.gate.actionStrength = 0;
    config.gate.effects.strength.fill(0);
    config.gate.rhythmStrength = 0;
    Apex6RecognizedHaptics pipeline(config);
    assert(pipeline.parse(model, error));
    int peak = 0;
    pipeline.process(input.data(), input.size()/2, [&](const DualSenseFeedback& feedback) {
        for (auto sample : feedback.leftHapticSamples) peak = (std::max)(peak, std::abs(int(sample)));
    });
    assert(peak > 1000);
    model.resize(model.size() - 1);
    assert(!net.parse(model, error));
    assert(net.parse(original, error));
    events.clear();
    net.process(input.data(), 2400, scores, nullptr, &events);
    assert(!events.empty() && events.front().water.trained == 0);
    assert(events.back().water.scores[kWaterCount] == 0);
    for (unsigned t = 0; t < 48000; ++t)
        input[2*t] = input[2*t+1] = 0.15F * std::sin(0.19634954F * t); // 1500 Hz
    events.clear();
    net.process(input.data(), input.size()/2, scores, nullptr, &events);
    assert(events.back().water.scores[kWaterCount] > 0.9F);
    config.gate.waterStrength = 0;
    for (unsigned gain : {0U, 100U}) {
        config.gate.water.values[24] = gain;
        Apex6RecognizedHaptics whistle(config);
        assert(whistle.parse(original, error));
        peak = 0;
        whistle.process(input.data(), input.size()/2, [&](const DualSenseFeedback& feedback) {
            for (auto sample : feedback.leftHapticSamples) peak = (std::max)(peak, std::abs(int(sample)));
        });
        assert(gain ? peak > 1000 : peak == 0);
    }
}

void testWaterImpact(const std::vector<std::uint8_t>& model) {
    // A burst of filtered noise with a fading tail, followed by a second
    // splash during the cooldown. A sustained bass note should not trigger it.
    constexpr std::size_t rate = Apex6EventRecognizer::kInputRate;
    std::vector<float> input(2 * rate * 2);
    for (std::size_t frame = 0; frame < rate / 3; ++frame) {
        const auto tone = 0.25F * std::sin(2.0F * 3.14159265F * 90.0F * static_cast<float>(frame) / rate);
        input[2 * frame] = input[2 * frame + 1] = tone;
    }
    for (const auto start : {rate / 2, rate}) {
        std::uint32_t seed = 12345;
        float filtered = 0.0F;
        for (std::size_t frame = 0; frame < rate / 4; ++frame) {
            seed = 1664525U * seed + 1013904223U;
            const float noise = static_cast<float>(seed >> 8) / 8388608.0F - 1.0F;
            filtered += 0.25F * (noise - filtered);
            const auto value = filtered * 0.4F * std::exp(-static_cast<float>(frame) / 6500.0F);
            input[2 * (start + frame)] = input[2 * (start + frame) + 1] = value;
        }
    }

    Apex6EventRecognizer recognizer;
    std::string error;
    assert(recognizer.parse(model, error));
    std::vector<float> scores;
    std::vector<Apex6EventFrame> events;
    for (std::size_t frame = 0; frame < 2 * rate; frame += 480) {
        recognizer.process(input.data() + frame * 2, 480, scores, nullptr, &events);
    }
    Apex6RecognizedHaptics monitored;
    assert(monitored.parse(model, error));
    monitored.process(input.data(), input.size() / 2, {});
    assert((monitored.recognitionPeak() >> 24) <= 100 && (monitored.recognitionPeak() >> 24) > 0);
    monitored.reset();
    assert(monitored.recognitionPeak() == 0);
    const auto splash = [](const Apex6EventFrame& event) { return event.splash; };
    assert(std::count_if(events.begin(), events.end(), splash) == 1);
    const auto start = std::find_if(events.begin(), events.end(), splash) - events.begin();
    assert(start >= 50 && start < 62);

    // A detected splash must follow the actual stereo signal and its gaps.
    // Triggering a standalone impact here would vibrate even on silent input.
    for (auto& event : events) event.effects = {};
    for (const unsigned delay : {40U, 200U}) {
        Apex6EventGateConfig config;
        config.delayMs = delay;
        Apex6EventGate gate(config);
        gate.addScores(std::vector<float>(scores.size()), {}, events);
        unsigned time = 0;
        int peak = 0;
        const auto sink = [&](const DualSenseFeedback& feedback) {
            for (std::size_t i = 0; i < feedback.leftHapticSamples.size(); ++i, ++time) {
                const int left = feedback.leftHapticSamples[i];
                const int right = feedback.rightHapticSamples[i];
                if (time >= 560 && time < 600) {
                    assert(left > 0 && right < 0 && std::abs(left + 2 * right) <= 1);
                    peak = (std::max)(peak, left);
                } else if (time >= 640 && time < 680) {
                    assert(left == 0 && right > 0);
                } else {
                    assert(left == 0 && right == 0);
                }
            }
        };
        for (unsigned block = 0; block < 240; ++block) {
            auto stereo = waveform(block, 0);
            const auto ms = block * 8;
            if (ms >= 560 && ms < 600) {
                stereo.leftHapticSamples.fill(26000);
                stereo.rightHapticSamples.fill(-13000);
            }
            if (ms >= 640 && ms < 680) stereo.rightHapticSamples.fill(21000);
            gate.handle(waveform(block, 0), sink, &stereo);
        }
        assert(peak > 1800 && peak < 8400);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        std::ifstream file(argv[1], std::ios::binary);
        const std::vector<std::uint8_t> realModel((std::istreambuf_iterator<char>(file)), {});
        Apex6RecognizedHaptics recognizer;
        std::string error;
        assert(!realModel.empty() && recognizer.parse(realModel, error));
        testWaterImpact(realModel);
        testWaterRecognition(realModel);
        testWaterTransitions();
        testWaterVoices();
    }
    testNativePassesUnchanged();
    testTranslationReplacesSilentStream();
    testGameHapticsWin();
    testRumbleMovesToTheTranslation();
    testGameRumbleIsPlayedWithTheSound();
    testMissingModel();
    testFeltSettings();
    testStrengthAndDelay();
    testBackgroundAudioIsSilent();
    testSessionFollowsTheGame();
    return 0;
}
