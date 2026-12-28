#pragma once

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
    void bound() noexcept;
    bool operator==(const Apex6WaterMix&) const = default;
};

struct WaterFrame {
    WaterScores scores{};
    std::uint32_t trained = 0;
    float level = 0;
};

class WaterDetector {
public:
    // Called at the recognizer's 10 ms hop. Learned scores take precedence.
    void update(WaterFrame& frame, bool splash, bool diffuse, bool rising, bool muffled, bool busy) noexcept;
private:
    unsigned context_ = 0;
    unsigned darkHops_ = 0;
    unsigned brightHops_ = 0;
    unsigned washHops_ = 0;
    unsigned strokeGap_ = 0;
    unsigned swimming_ = 0;
    bool submerged_ = false;
};

class WaterVoices {
public:
    explicit WaterVoices(Apex6WaterMix mix);
    void reset() noexcept;
    void observe(const WaterFrame& frame) noexcept;
    [[nodiscard]] std::array<double, 2> next(bool quietBlock = false) noexcept;
private:
    struct Voice {
        unsigned evidence = 0;
        unsigned age = 0;
        unsigned quiet = 0;
        bool active = false;
        bool armed = true;
        bool learned = false;
        double phase = 0;
        double gain = 0;
        double target = 0;
    };
    Apex6WaterMix mix_;
    std::array<Voice, kWaterCount> voices_{};
};

} // namespace asb::dualsense
