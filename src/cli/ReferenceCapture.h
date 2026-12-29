#pragma once

#include "dualsense/DualSenseFeedback.h"
#include "platform/ProcessAudioCapture.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace asb::cli {

// 100-ns units on the Windows QPC timebase (the same units as WASAPI's
// GetBuffer position). Native VIIPER packets have no clock timestamp, so
// their delivery time and sequence provide only an approximate alignment.
std::int64_t referenceNow100ns() noexcept;

class ReferenceClip {
public:
    explicit ReferenceClip(unsigned seconds);
    void arm(std::int64_t origin100ns) noexcept;
    void disarm() noexcept;
    [[nodiscard]] bool active() const noexcept { return active_.load(std::memory_order_acquire); }
    void audio(const float* stereo, std::size_t frames,
               platform::ProcessAudioCapture::PacketTime time,
               std::int64_t received100ns) noexcept;
    void native(const dualsense::DualSenseFeedback& feedback,
                std::int64_t received100ns) noexcept;
    // Call only from the recording worker after stopping audio and disarming.
    // The destination is an exclusively created directory.
    void write(const std::filesystem::path& directory, std::int64_t end100ns,
               std::uint32_t pid, const char* stopReason);

private:
    struct Packet {
        std::int64_t start = 0, received = 0, firstFrame = 0;
        std::uint32_t frames = 0, sequence = 0, flags = 0, copied = 0, overlaps = 0;
    };
    template<class Sample> struct Track {
        unsigned rate;
        std::vector<Sample> samples;
        std::vector<std::uint8_t> valid;
        std::vector<Packet> packets;
        std::uint64_t droppedMetadata = 0, missingSequence = 0, duplicates = 0, resets = 0;
        bool haveSequence = false;
        std::uint32_t lastSequence = 0;
        std::int64_t lastStart = 0;
        Track(unsigned sampleRate, unsigned seconds);
        void append(std::span<const Sample> values, std::int64_t t, std::int64_t received,
                    std::int64_t origin, std::uint32_t sequence, std::uint32_t flags) noexcept;
    };
    const unsigned seconds_;
    std::int64_t origin_ = 0;
    std::atomic_bool active_{false};
    std::atomic_uint64_t audioContention_{0}, nativeContention_{0};
    std::mutex audioMutex_, nativeMutex_;
    Track<float> audio_;
    Track<std::int16_t> native1k_, native2k_;
};

enum class ReferencePhase : std::uint32_t { Idle, Starting, Recording, Saving, Complete, Failed, Cancelled };
struct ReferenceStatus {
    ReferencePhase phase = ReferencePhase::Idle;
    std::uint32_t elapsedMs = 0;
};

// Starts the private, process-scoped capture only when the explicit bridge
// command requests it. No hardware writes or translated haptics are involved.
class ReferenceCapture {
public:
    ReferenceCapture(std::filesystem::path directory, std::uint32_t pid, unsigned seconds,
                     std::uint64_t expectedCreationFileTime = 0);
    ~ReferenceCapture();
    ReferenceCapture(const ReferenceCapture&) = delete;
    ReferenceCapture& operator=(const ReferenceCapture&) = delete;
    void start();
    // Disarm without waiting on I/O; bridge hardware cleanup must go first.
    void requestStop() noexcept;
    void stop() noexcept;
    void native(const dualsense::DualSenseFeedback& packet) noexcept;
    [[nodiscard]] ReferenceStatus status() const noexcept;

private:
    void run() noexcept;
    const std::filesystem::path directory_;
    const std::uint32_t pid_;
    const unsigned seconds_;
    const std::uint64_t expectedCreationFileTime_;
    std::atomic<ReferencePhase> phase_{ReferencePhase::Idle};
    std::atomic_int64_t origin100ns_{0};
    std::atomic_uint32_t elapsedMs_{0};
    ReferenceClip clip_;
    std::atomic_bool stopRequested_{false};
    std::thread worker_;
};

} // namespace asb::cli
