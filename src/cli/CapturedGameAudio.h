#pragma once

#include "dualsense/Apex6AudioHapticSession.h"
#include "platform/ProcessAudioCapture.h"

#include <cstdint>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace asb::cli {

class CapturedGameAudio final : public asb::dualsense::GameAudioSource {
public:
    bool start(std::uint32_t processId, Handler handler, std::string& error) override {
        return capture_.start(processId,
            [processId, handler = std::move(handler)](const float* samples, std::size_t frames) {
                bool focused = true;
#ifdef _WIN32
                DWORD foregroundProcess = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
                focused = foregroundProcess == processId;
#endif
                handler(samples, frames, focused);
            }, error);
    }
    void stop() noexcept override { capture_.stop(); }
    bool running() const noexcept override { return capture_.running(); }
    bool processExited() const noexcept override { return capture_.processExited(); }
    std::string error() const override { return capture_.error(); }

private:
    asb::platform::ProcessAudioCapture capture_;
};

} // namespace asb::cli
