#pragma once
#include "cli/ReferenceCapture.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace asb::cli {

// Separate versioned, session-token-scoped mapping; no changes to legacy
// Playnite or SessionTuning layouts. The current Tray owner is the only
// supported writer. No arbitrary paths are accepted.
inline constexpr std::uint32_t kReferenceIpcMagic = 0x52425341; // ASBR
inline constexpr std::uint32_t kReferenceIpcVersion = 1;
enum class ReferenceCommand : std::uint32_t { Start = 1, Stop = 2 };
struct ReferenceIpcBlock {
    std::uint32_t magic = kReferenceIpcMagic, version = kReferenceIpcVersion, ownerPid = 0;
    std::uint32_t requestSequence = 0, command = 0, senderPid = 0, gamePid = 0, seconds = 0;
    std::uint32_t creationLow = 0, creationHigh = 0;
    std::uint32_t statusSequence = 0, ackSequence = 0, captureId = 0, phase = 0, elapsedMs = 0, result = 0;
};
static_assert(sizeof(ReferenceIpcBlock) == 64);
static_assert(offsetof(ReferenceIpcBlock, requestSequence) == 12);
static_assert(offsetof(ReferenceIpcBlock, statusSequence) == 40);

[[nodiscard]] bool validReferenceRequest(const ReferenceIpcBlock& request,
                                         std::uint32_t ownerPid) noexcept;

class LiveReferenceCapture {
public:
    LiveReferenceCapture(std::string_view token, std::uint32_t ownerPid);
    ~LiveReferenceCapture();
    LiveReferenceCapture(const LiveReferenceCapture&) = delete;
    LiveReferenceCapture& operator=(const LiveReferenceCapture&) = delete;
    void start();
    void requestStop() noexcept;
    void stop() noexcept;
    void native(const dualsense::DualSenseFeedback& feedback) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace asb::cli
