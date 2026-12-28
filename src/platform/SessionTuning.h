#pragma once

#include "dualsense/Apex6AudioMix.h"

#include <cstdint>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace asb::platform {

inline constexpr std::uint32_t kSessionTuningMagic = 0x54425341;
inline constexpr std::uint32_t kSessionTuningVersion = 1;
inline constexpr std::uint32_t kSessionTuningKeep = 0xFFFFFFFFU;
inline constexpr std::uint32_t kSessionTuningNoSlot = 0xFFU;
// Extended audio config packed with keepGameVibration; old clients use 0/1.
inline constexpr std::uint32_t kSessionTuningAudioTriggerConfig = 0x80000000U;
inline constexpr std::uint32_t kSessionTuningAudioMixSupported = 0x400U;
inline constexpr std::uint32_t kSessionTuningWaterSupported = 0x800U;
inline constexpr std::uint32_t kSessionTuningWaterPresent = 0x20000000U;
inline constexpr std::uint32_t kSessionTuningAudioMixPresent = 0x40000000U;
inline constexpr std::uint32_t kSessionTuningAudioTriggerSupported = 0x200U;
inline constexpr std::uint32_t kSessionTuningAudioTriggersEnabled = 0x02U;
inline constexpr std::uint32_t kSessionTuningAudioTriggersPressedOnly = 0x04U;
// Packed live touchpad configuration in the formerly reserved request word:
// bit 31 = present, bits 16..17 = TouchpadStickMode, bits 0..7 = selected buttons.
inline constexpr std::uint32_t kSessionTuningTouchpadStickFlag = 0x80000000U;
// bit 8 of the same packed word: 0 = hold modifier button(s), 1 = press to
// toggle the stick touchpad on/off. Older Trad builds leave it 0 (hold).
inline constexpr std::uint32_t kSessionTuningTouchpadStickToggleFlag = 0x00000100U;

struct SessionTuningRequest {
    std::uint32_t sequence = 0;
    std::uint32_t triggerStrengthPercent = kSessionTuningKeep;
    std::uint32_t vibrationStrengthPercent = kSessionTuningKeep;
    std::uint32_t gripMute = kSessionTuningKeep;
    std::uint32_t triggerEffectsOff = kSessionTuningKeep;
    std::uint32_t touchpadProfile = kSessionTuningKeep;
    std::uint32_t apexProfileSlot = kSessionTuningKeep;
    // 0 (old Tray builds leave the word untouched) and 0xFFFFFFFF both mean
    // "no touchpad change"; a present config carries the flag above.
    std::uint32_t touchpadStickConfig = 0;
};
static_assert(sizeof(SessionTuningRequest) == 32);

struct SessionTuningApplied {
    std::uint32_t sequence = 0;
    std::uint32_t requestSequence = 0;
    std::uint32_t triggerStrengthPercent = 0;
    std::uint32_t vibrationStrengthPercent = 0;
    std::uint32_t gripMute = 0;
    std::uint32_t triggerEffectsOff = 0;
    std::uint32_t touchpadProfile = 0;
    std::uint32_t apexProfileSlot = kSessionTuningNoSlot;
    std::uint32_t sampleRateHz = 0;
    std::uint32_t controllerModel = 0;
    std::uint32_t touchpadStickMode = 0;
    std::uint32_t touchpadStickButtons = 0;
};
static_assert(sizeof(SessionTuningApplied) == 48);

struct SessionTuningAudioFields {
    std::uint32_t enabled = kSessionTuningKeep;
    std::uint32_t processId = kSessionTuningKeep;
    std::uint32_t strengthPercent = kSessionTuningKeep;
    std::uint32_t delayMs = kSessionTuningKeep;
    std::uint32_t hoovesPercent = kSessionTuningKeep;
    std::uint32_t keepGameVibration = kSessionTuningKeep;
};

struct SessionTuningAudio : SessionTuningAudioFields {
    std::optional<dualsense::Apex6AudioMix> mix;
};

struct SessionTuningBlock {
    std::uint32_t magic = kSessionTuningMagic;
    std::uint32_t version = kSessionTuningVersion;
    SessionTuningRequest request{};
    SessionTuningApplied applied{};
    SessionTuningAudioFields audio{};
    std::uint32_t audioState = 0;
    std::uint32_t audioProcessId = 0;
    std::uint32_t audioCapturedFrames = 0;
    std::uint32_t audioOutputBlocks = 0;
    dualsense::Apex6AudioMix mix{};
};
static_assert(offsetof(SessionTuningBlock, mix) == 128);
static_assert(offsetof(dualsense::Apex6AudioMix, water) == 64);
static_assert(sizeof(SessionTuningBlock) == 416);

inline constexpr std::size_t kSessionTuningBlockSize = sizeof(SessionTuningBlock);

struct SessionTuningLimits {
    std::uint32_t maxTriggerPercent = 100;
    std::uint32_t maxVibrationPercent = 100;
    std::uint32_t maxTouchpadProfile = 0;
    std::uint32_t maxApexSlot = 3;
    std::uint32_t maxTouchpadStickMode = 4;
};

struct SessionTuningChange {
    std::optional<std::uint32_t> triggerStrengthPercent;
    std::optional<std::uint32_t> vibrationStrengthPercent;
    std::optional<bool> gripMute;
    std::optional<bool> triggerEffectsOff;
    std::optional<std::uint32_t> touchpadProfile;
    std::optional<std::uint32_t> apexProfileSlot;
    std::optional<std::uint32_t> touchpadStickMode;
    std::optional<std::uint32_t> touchpadStickButtons;
    std::optional<bool> touchpadStickToggle;

    [[nodiscard]] bool any() const noexcept {
        return triggerStrengthPercent || vibrationStrengthPercent || gripMute ||
               triggerEffectsOff || touchpadProfile || apexProfileSlot ||
               touchpadStickMode || touchpadStickButtons || touchpadStickToggle;
    }
};

[[nodiscard]] std::string sessionTuningMappingName(std::string_view token);

[[nodiscard]] SessionTuningChange interpretSessionTuningRequest(
    const SessionTuningRequest& request,
    const SessionTuningLimits& limits) noexcept;

class SessionTuning {
public:
    virtual ~SessionTuning() = default;

    [[nodiscard]] virtual bool poll(SessionTuningRequest& request) noexcept = 0;
    virtual SessionTuningAudio audio() const noexcept { return {}; }
    virtual void publishAudio(std::uint32_t, std::uint32_t, std::uint32_t = 0, std::uint32_t = 0) noexcept {}
    virtual void publishApplied(const SessionTuningApplied& applied) noexcept = 0;
};

[[nodiscard]] std::unique_ptr<SessionTuning> openSessionTuning(
    std::string_view token, std::string& error);

[[nodiscard]] std::unique_ptr<SessionTuning> createSessionTuning(
    std::string_view token, std::string& error);

} // namespace asb::platform
