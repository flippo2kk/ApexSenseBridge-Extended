#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace asb::platform {

struct ProcessAudioCaptureStats {
    std::uint64_t packets = 0;
    std::uint64_t frames = 0;
    std::uint64_t silentFrames = 0;
    std::uint64_t discontinuities = 0;
    std::uint64_t timestampErrors = 0;
    std::uint64_t maximumPacketFrames = 0;
    std::uint64_t maximumHandlerUs = 0;
};

class ProcessAudioCapture {
public:
    static constexpr std::uint32_t kSampleRate = 48000;
    using Handler = std::function<void(const float* interleavedStereo, std::size_t frames)>;
    // WASAPI supplies the first frame's QPC position in 100 ns units.
    // qpcValid is false when WASAPI marks the timestamp as unreliable.
    struct PacketTime {
        std::uint64_t qpc100ns = 0;
        bool qpcValid = false;
        bool discontinuity = false;
    };
    using TimedHandler = std::function<void(const float*, std::size_t, PacketTime)>;

    ProcessAudioCapture();
    ~ProcessAudioCapture();
    ProcessAudioCapture(const ProcessAudioCapture&) = delete;
    ProcessAudioCapture& operator=(const ProcessAudioCapture&) = delete;

    [[nodiscard]] bool start(std::uint32_t processId, Handler handler, std::string& error);
    [[nodiscard]] bool startTimed(std::uint32_t processId, TimedHandler handler, std::string& error);
    void stop() noexcept;
    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] bool processExited() const noexcept;
    [[nodiscard]] bool monitorsExit() const noexcept;
    [[nodiscard]] std::string error() const;
    [[nodiscard]] ProcessAudioCaptureStats stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace asb::platform
