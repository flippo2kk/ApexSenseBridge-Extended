#include "cli/ReferenceCapture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace asb::cli {
namespace {
constexpr std::int64_t kUnits = 10000000;
constexpr std::int64_t kNativeBlock = 80000;
constexpr std::int64_t kReanchorTolerance = 320000;
constexpr std::uint32_t kEstimatedTime = 1, kDiscontinuity = 2,
                        kSequenceGap = 4, kSequenceReset = 8;
unsigned boundedSeconds(unsigned seconds) {
    if (!seconds || seconds > 60) throw std::invalid_argument("reference duration must be 1..60 seconds");
    return seconds;
}
std::int64_t frameAt(std::int64_t time, std::int64_t origin, unsigned rate) noexcept {
    // Limit out-of-window timestamps before multiplication.
    const auto offset = std::clamp(time - origin, -2 * kUnits, 62 * kUnits);
    return std::llround(static_cast<double>(offset) * rate / kUnits);
}
template<class T> void scalar(std::ostream& out, T value) {
    static_assert(std::endian::native == std::endian::little);
    out.write(reinterpret_cast<const char*>(&value), sizeof(value));
}
template<class T>
void wave(const std::filesystem::path& path, const std::vector<T>& samples,
          unsigned rate, std::size_t frames) {
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("could not create WAV");
    const auto bytes = static_cast<std::uint32_t>(frames * 2 * sizeof(T));
    out.write("RIFF", 4); scalar(out, bytes + 36U);
    out.write("WAVEfmt ", 8); scalar(out, std::uint32_t{16});
    scalar(out, std::uint16_t(std::is_same_v<T, float> ? 3 : 1));
    scalar(out, std::uint16_t{2}); scalar(out, std::uint32_t(rate));
    scalar(out, std::uint32_t(rate * 2 * sizeof(T)));
    scalar(out, std::uint16_t(2 * sizeof(T))); scalar(out, std::uint16_t(8 * sizeof(T)));
    out.write("data", 4); scalar(out, bytes);
    out.write(reinterpret_cast<const char*>(samples.data()), bytes);
    out.close();
    if (!out) throw std::runtime_error("could not finish WAV");
}
} // namespace

std::int64_t referenceNow100ns() noexcept {
#ifdef _WIN32
    LARGE_INTEGER ticks{}, frequency{};
    if (QueryPerformanceCounter(&ticks) && QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0) {
        const auto f = frequency.QuadPart, q = ticks.QuadPart;
        return q / f * kUnits + q % f * kUnits / f;
    }
#endif
    return std::chrono::duration_cast<std::chrono::duration<std::int64_t, std::ratio<1, kUnits>>>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

template<class Sample>
ReferenceClip::Track<Sample>::Track(unsigned sampleRate, unsigned seconds)
    : rate(sampleRate), samples(std::size_t(seconds) * sampleRate * 2),
      valid(std::size_t(seconds) * sampleRate) {
    // Reserve all metadata before the first callback. On overflow, samples
    // are still copied; the missing metadata count is explicitly reported.
    packets.reserve(std::size_t(seconds) * 2000 + 1);
}

template<class Sample>
void ReferenceClip::Track<Sample>::append(std::span<const Sample> values, std::int64_t t,
                                         std::int64_t received, std::int64_t origin,
                                         std::uint32_t sequence, std::uint32_t flags) noexcept {
    const auto first = frameAt(t, origin, rate);
    const auto count = static_cast<std::uint32_t>(values.size() / 2);
    Packet packet{t, received, first, count, sequence, flags};
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto index = first + i;
        if (index < 0 || index >= static_cast<std::int64_t>(valid.size())) continue;
        const auto slot = static_cast<std::size_t>(index);
        if (valid[slot]) {
            ++packet.overlaps;
            // Keep the first sample; never silently replace previously captured data.
            continue;
        }
        samples[slot * 2] = values[i * 2];
        samples[slot * 2 + 1] = values[i * 2 + 1];
        valid[slot] = 1;
        ++packet.copied;
    }
    if (packets.size() < packets.capacity()) packets.push_back(packet);
    else ++droppedMetadata;
}

ReferenceClip::ReferenceClip(unsigned seconds)
    : seconds_(boundedSeconds(seconds)), audio_(48000, seconds_),
      native1k_(1000, seconds_), native2k_(2000, seconds_) {}

void ReferenceClip::arm(std::int64_t origin100ns) noexcept {
    origin_ = origin100ns;
    active_.store(true, std::memory_order_release);
}
void ReferenceClip::disarm() noexcept { active_.store(false, std::memory_order_release); }

void ReferenceClip::audio(const float* stereo, std::size_t frames,
                          platform::ProcessAudioCapture::PacketTime time,
                          std::int64_t received100ns) noexcept {
    if (!active_.load(std::memory_order_acquire) || !stereo || !frames || frames > 48000) return;
    std::unique_lock lock(audioMutex_, std::try_to_lock);
    if (!lock) { audioContention_.fetch_add(1, std::memory_order_relaxed); return; }
    if (!active_.load(std::memory_order_acquire)) return;
    // Timestamp errors are explicitly flagged, including when a delivery
    // timestamp has to approximate the packet's first sample.
    std::uint32_t flags = time.discontinuity ? kDiscontinuity : 0U;
    auto first = static_cast<std::int64_t>(time.qpc100ns);
    if (!time.qpcValid) {
        flags |= kEstimatedTime;
        first = received100ns - static_cast<std::int64_t>(frames) * kUnits / audio_.rate;
    }
    audio_.append({stereo, frames * 2}, first, received100ns, origin_, 0, flags);
}

void ReferenceClip::native(const dualsense::DualSenseFeedback& feedback,
                           std::int64_t received100ns) noexcept {
    using dualsense::FeedbackKind;
    if (!active_.load(std::memory_order_acquire) || feedback.translatedGameAudio ||
        (feedback.kind != FeedbackKind::AudioHapticWaveform &&
         feedback.kind != FeedbackKind::AudioHapticWaveform2k)) return;
    std::unique_lock lock(nativeMutex_, std::try_to_lock);
    if (!lock) { nativeContention_.fetch_add(1, std::memory_order_relaxed); return; }
    if (!active_.load(std::memory_order_acquire)) return;
    auto& track = feedback.kind == FeedbackKind::AudioHapticWaveform2k ? native2k_ : native1k_;
    const auto observed = received100ns - kNativeBlock;
    auto first = observed;
    std::uint32_t flags = kEstimatedTime;
    if (track.haveSequence) {
        const std::uint32_t delta = feedback.audioSequence - track.lastSequence;
        if (!delta) {
            ++track.duplicates;
            return;
        }
        const auto predicted = track.lastStart + static_cast<std::int64_t>(delta) * kNativeBlock;
        // A restart, long pause, rate switch, or callback stall should not
        // move the following samples arbitrarily far in time.
        if (delta > 7500 || std::abs(predicted - observed) > kReanchorTolerance) {
            flags |= kSequenceReset | kDiscontinuity;
            ++track.resets;
        } else {
            first = predicted;
            if (delta > 1) {
                flags |= kSequenceGap;
                track.missingSequence += delta - 1;
            }
        }
    }
    track.haveSequence = true;
    track.lastSequence = feedback.audioSequence;
    track.lastStart = first;
    std::array<std::int16_t, 32> interleaved{};
    const auto count = track.rate / 125;
    for (unsigned i = 0; i < count; ++i) {
        interleaved[2 * i] = track.rate == 2000 ? feedback.leftHapticSamples2k[i] : feedback.leftHapticSamples[i];
        interleaved[2 * i + 1] = track.rate == 2000 ? feedback.rightHapticSamples2k[i] : feedback.rightHapticSamples[i];
    }
    track.append({interleaved.data(), count * 2}, first, received100ns, origin_,
                 feedback.audioSequence, flags);
}

void ReferenceClip::write(const std::filesystem::path& directory, std::int64_t end100ns,
                          std::uint32_t pid, const char* stopReason) {
    disarm();
    std::scoped_lock lock(audioMutex_, nativeMutex_);
    const auto duration = std::clamp(end100ns - origin_, std::int64_t{0},
                                     static_cast<std::int64_t>(seconds_) * kUnits);
    std::ofstream packets(directory / "packets.csv");
    if (!packets) throw std::runtime_error("could not create packet timestamps");
    packets << "track,rate,start_100ns,delivery_100ns,first_frame,frames,sequence,flags,copied,overlaps\n";
    std::ofstream manifest(directory / "manifest.json");
    if (!manifest) throw std::runtime_error("could not create manifest");
    manifest << "{\n  \"format\": \"ASB_DUALSENSE_REFERENCE_1\",\n"
             << "  \"pid\": " << pid << ",\n"
             << "  \"duration_100ns\": " << duration << ",\n"
             << "  \"stop_reason\": \"" << stopReason << "\",\n"
             << "  \"haptic_time\": \"estimated delivery minus 8ms; sequence-aligned, reanchored on discontinuity\",\n"
             << "  \"audio_callback_losses\": " << audioContention_.load() << ",\n"
             << "  \"haptic_callback_losses\": " << nativeContention_.load() << ",\n"
             << "  \"tracks\": [\n";
    bool firstTrack = true;
    const auto exportTrack = [&](const char* name, auto& track, bool required) {
        if (!required && track.packets.empty()) return std::uint64_t{0};
        const auto frames = static_cast<std::size_t>(duration * track.rate / kUnits);
        const auto covered = static_cast<std::uint64_t>(
            std::count(track.valid.begin(), track.valid.begin() + frames, std::uint8_t{1}));
        wave(directory / (std::string(name) + ".wav"), track.samples, track.rate, frames);
        std::ofstream mask(directory / (std::string(name) + ".mask"), std::ios::binary);
        mask.write(reinterpret_cast<const char*>(track.valid.data()), static_cast<std::streamsize>(frames));
        mask.close();
        if (!mask) throw std::runtime_error("could not write validity mask");
        for (const auto& packet : track.packets) {
            packets << name << ',' << track.rate << ',' << packet.start - origin_ << ','
                    << packet.received - origin_ << ',' << packet.firstFrame << ','
                    << packet.frames << ',' << packet.sequence << ',' << packet.flags << ','
                    << packet.copied << ',' << packet.overlaps << '\n';
        }
        if (!firstTrack) manifest << ",\n";
        firstTrack = false;
        manifest << "    {\"name\":\"" << name << "\",\"sample_rate\":" << track.rate
                 << ",\"frames\":" << frames << ",\"valid_frames\":" << covered
                 << ",\"missing_frames\":" << frames - covered
                 << ",\"packets\":" << track.packets.size()
                 << ",\"metadata_losses\":" << track.droppedMetadata
                 << ",\"missing_sequence_blocks\":" << track.missingSequence
                 << ",\"duplicate_blocks\":" << track.duplicates
                 << ",\"sequence_reanchors\":" << track.resets << '}';
        return covered;
    };
    (void)exportTrack("game", audio_, true);
    (void)exportTrack("dualsense-1000", native1k_, false);
    (void)exportTrack("dualsense-2000", native2k_, false);
    // Actual overlap in time, not merely non-empty independent tracks.
    const auto hasOverlap = [&](const auto& track) {
        const auto frames = static_cast<std::size_t>(duration * track.rate / kUnits);
        const auto ratio = audio_.rate / track.rate;
        for (std::size_t i = 0; i < frames; ++i) {
            if (!track.valid[i]) continue;
            const auto offset = i * ratio;
            for (std::size_t j = 0; j < ratio; ++j)
                if (audio_.valid[offset + j]) return true;
        }
        return false;
    };
    manifest << "\n  ],\n  \"has_paired_coverage\": "
             << (hasOverlap(native1k_) || hasOverlap(native2k_) ? "true" : "false")
             << "\n}\n";
    packets.close();
    manifest.close();
    if (!packets || !manifest) throw std::runtime_error("could not finish reference metadata");
}

ReferenceCapture::ReferenceCapture(std::filesystem::path directory, std::uint32_t pid, unsigned seconds,
                                   std::uint64_t expectedCreationFileTime)
    : directory_(std::move(directory)), pid_(pid), seconds_(boundedSeconds(seconds)),
      expectedCreationFileTime_(expectedCreationFileTime), clip_(seconds_) {}
ReferenceCapture::~ReferenceCapture() { stop(); }

void ReferenceCapture::start() {
    phase_.store(ReferencePhase::Starting, std::memory_order_release);
    try { worker_ = std::thread([this] { run(); }); }
    catch (...) { phase_.store(ReferencePhase::Failed); throw; }
}
void ReferenceCapture::requestStop() noexcept {
    stopRequested_.store(true, std::memory_order_relaxed);
    clip_.disarm();
}
void ReferenceCapture::stop() noexcept {
    requestStop();
    if (worker_.joinable()) worker_.join();
}
void ReferenceCapture::native(const dualsense::DualSenseFeedback& packet) noexcept {
    if (clip_.active() && !stopRequested_.load(std::memory_order_relaxed))
        clip_.native(packet, referenceNow100ns());
}

ReferenceStatus ReferenceCapture::status() const noexcept {
    const auto phase = phase_.load(std::memory_order_acquire);
    auto elapsed = elapsedMs_.load(std::memory_order_relaxed);
    if (phase == ReferencePhase::Recording) {
        const auto origin = origin100ns_.load(std::memory_order_relaxed);
        elapsed = static_cast<std::uint32_t>(std::clamp(
            (referenceNow100ns() - origin) / 10000, std::int64_t{0},
            static_cast<std::int64_t>(seconds_) * 1000));
    }
    return {phase, elapsed};
}

void ReferenceCapture::run() noexcept {
    // All nonterminal exits become Failed rather than leaving "Starting"
    // forever. A cancellation or a complete manifest overrides this guard.
    struct FinalState {
        std::atomic<ReferencePhase>& phase;
        ~FinalState() {
            const auto p = phase.load();
            if (p != ReferencePhase::Complete && p != ReferencePhase::Cancelled)
                phase.store(ReferencePhase::Failed, std::memory_order_release);
        }
    } finalState{phase_};
    try {
        if (stopRequested_.load()) { phase_.store(ReferencePhase::Cancelled); return; }
#ifdef _WIN32
        struct ProcessHandle {
            HANDLE value = nullptr;
            ~ProcessHandle() { if (value) CloseHandle(value); }
        } target;
        if (expectedCreationFileTime_) {
            target.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid_);
            FILETIME creation{}, exit{}, kernel{}, user{};
            if (!target.value || !GetProcessTimes(target.value, &creation, &exit, &kernel, &user) ||
                ((static_cast<std::uint64_t>(creation.dwHighDateTime) << 32U) | creation.dwLowDateTime) != expectedCreationFileTime_ ||
                WaitForSingleObject(target.value, 0) != WAIT_TIMEOUT) {
                std::cerr << "Reference capture skipped: selected game process changed or exited.\n";
                return;
            }
        }
#endif
        // Refuse to overwrite any existing files or directory, even if empty.
        if (!std::filesystem::create_directory(directory_)) {
            std::cerr << "Reference capture skipped: output directory already exists.\n";
            return;
        }
        platform::ProcessAudioCapture capture;
        std::string error;
        if (!capture.startTimed(pid_, [this](const float* samples, std::size_t frames,
                                              platform::ProcessAudioCapture::PacketTime time) {
                if (!stopRequested_.load(std::memory_order_relaxed))
                    clip_.audio(samples, frames, time, referenceNow100ns());
            }, error)) {
            std::cerr << "Reference capture audio start failed: " << error << '\n';
            return;
        }
        // Do not record before process-scoped audio is live. Both streams share
        // this origin; callbacks beginning before it are clipped at frame zero.
        if (!capture.monitorsExit()) {
            capture.stop();
            std::cerr << "Reference capture unavailable: cannot monitor the selected process lifetime.\n";
            return;
        }
        if (stopRequested_.load()) { capture.stop(); phase_.store(ReferencePhase::Cancelled); return; }
        const auto origin = referenceNow100ns();
        origin100ns_.store(origin, std::memory_order_relaxed);
        clip_.arm(origin);
        phase_.store(ReferencePhase::Recording, std::memory_order_release);
        const auto deadline = origin + static_cast<std::int64_t>(seconds_) * kUnits;
        std::cout << "Reference capture started for game PID " << pid_
                  << "; bounded to " << seconds_ << " seconds.\n" << std::flush;
        while (!stopRequested_.load() && capture.running() && referenceNow100ns() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto end = referenceNow100ns();
        elapsedMs_.store(static_cast<std::uint32_t>(std::clamp(
            (end - origin) / 10000, std::int64_t{0},
            static_cast<std::int64_t>(seconds_) * 1000)));
        phase_.store(ReferencePhase::Saving, std::memory_order_release);
        clip_.disarm();
        capture.stop();
        const auto reason = stopRequested_.load() ? "bridge_stopped" :
            end >= deadline ? "duration_elapsed" : capture.processExited() ? "process_exited" : "audio_stopped";
        clip_.write(directory_, end, pid_, reason);
        phase_.store(ReferencePhase::Complete, std::memory_order_release);
        std::cout << "Reference capture finished: " << reason << '\n' << std::flush;
        if (!capture.error().empty()) std::cerr << "Reference capture audio: " << capture.error() << '\n';
    } catch (const std::exception& error) {
        clip_.disarm();
        std::cerr << "Reference capture failed: " << error.what() << '\n';
    } catch (...) {
        clip_.disarm();
        std::cerr << "Reference capture failed.\n";
    }
}

} // namespace asb::cli
