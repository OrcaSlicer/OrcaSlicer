#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>

namespace Slic3r {
namespace GUI {

// The frames a canvas built: how long each took and what it did, for the frames overlay. The time of a frame runs from
// the start of its build to its swap, or to where it stopped for showing what is already on screen, so time between
// frames, when nothing is built, counts nowhere.
class FrameStats
{
public:
    using Clock = std::chrono::steady_clock;

    enum class Kind : unsigned char {
        // The 3D scene was drawn again.
        Scene,
        // The scene came from the cache under a new overlay.
        Cached,
        // Built, and not shown: it was the frame already on screen.
        Unchanged,
    };

    struct Summary
    {
        // Over the last frames, whenever they were built; nothing before the first one.
        std::optional<double> mean_ms;
        std::optional<double> p95_ms;
        std::optional<double> scene_mean_ms;
        std::optional<double> overlay_mean_ms;
        // In the second up to now.
        int frames{0};
        int scene{0};
        int cached{0};
        int unchanged{0};
    };

    static constexpr std::size_t LAST_FRAMES = 120;

    void    add(Clock::time_point start, Clock::time_point end, Kind kind);
    Summary summary(Clock::time_point now) const;
    void    reset();

private:
    struct Frame
    {
        Clock::time_point end;
        double            ms;
        Kind              kind;
    };
    std::array<Frame, LAST_FRAMES> m_frames{};
    std::size_t                    m_count{0};
    std::size_t                    m_next{0};
};

} // namespace GUI
} // namespace Slic3r
