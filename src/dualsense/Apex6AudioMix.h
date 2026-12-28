#pragma once

#include "dualsense/Apex6Water.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace asb::dualsense {

// Stable wire order shared with AudioHapticsMix in the tray.
struct Apex6AudioMix {
    enum Index : std::size_t {
        Clash, Strike, Swing, Shot, Step, Engine, Water, Action, Threshold, Floor,
        Bass, Mid, High, Air, AttackMs, RhythmHz, Count
    };
    using Values = std::array<std::uint32_t, Count>;
    static constexpr Values minimum{0,0,0,0,0,0,0,0,20,0,0,0,0,0,1,20};
    static constexpr Values maximum{200,200,200,200,200,200,200,200,180,100,200,200,200,200,30,200};
    Values values{100,100,100,100,100,100,100,100,100,0,100,100,100,100,1,70};

    Apex6WaterMix water{};

    double operator[](Index i) const noexcept {
        return std::clamp(values[i], minimum[i], maximum[i]);
    }
    bool operator==(const Apex6AudioMix&) const = default;
};

} // namespace asb::dualsense
