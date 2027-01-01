#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace asb::dualsense {

// Order is shared by the ASBE extension, live settings and tray.
enum class WaterEvent : std::size_t { Entry, Swim, Dive, Underwater, Surface, Waves, Count };
inline constexpr std::size_t kWaterCount = static_cast<std::size_t>(WaterEvent::Count);
inline constexpr std::size_t kExtraCount = kWaterCount + 1; // water plus whistle
using WaterScores = std::array<float, kExtraCount>;

struct Apex6WaterMix {
    enum Field : std::size_t { Strength, Frequency, Duration, Threshold, Fields };
    static constexpr std::array<unsigned, Fields> minimum{0, 20, 100, 20};
    static constexpr std::array<unsigned, Fields> maximum{200, 200, 3000, 95};
    std::array<std::uint32_t, (kExtraCount + 7) * Fields> values{
        100, 85, 450, 65,   75, 55, 900, 65,   90, 45, 600, 65,
         45, 35, 1500, 70,  85, 95, 350, 65,   60, 50, 2000, 70,
        85, 145, 350, 70, // whistle
        100,150,240,50, 100,62,240,50, 100,90,130,50, 100,95,240,50,
        100,78,240,35, 100,36,500,75, 100,70,70,60
    };
    void bound() noexcept {
        for (std::size_t i = 0; i < values.size(); ++i)
            values[i] = std::clamp(values[i], (i >= 24 && i % Fields == Duration) ? 20u : minimum[i % Fields], maximum[i % Fields]);
    }
    bool operator==(const Apex6WaterMix&) const = default;
};

} // namespace asb::dualsense
