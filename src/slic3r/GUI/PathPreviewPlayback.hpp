#pragma once

#include <vector>

namespace Slic3r {
namespace GUI {

// Where toolpath playback is in the preview: a value of the layers slider (its higher thumb) and how far
// through that layer's moves the moves slider is, from 0 (no move of the layer shown) to 1 (all of them).
struct PathPreviewPosition
{
    int    layer    = 0;
    double progress = 0.0;
};

// The timing rules of toolpath playback in the preview, kept free of wx, ImGui and the viewer so they can be
// tested on their own. PathPreviewPlayer reads the sliders into a PathPreviewPosition, asks this class where
// playback has got to, and moves the sliders there.
//
// Playback runs on a clock of its own, not on the print's estimated time: a layer takes the same time
// whatever it holds, so a quick first layer and a long infill layer both stay watchable.
class PathPreviewPlayback
{
public:
    enum class Mode
    {
        Moves,  // draws the moves of each layer one after another, then goes on to the next layer
        Layers, // shows each layer whole, one layer after another
    };

    // Seconds a layer takes at 1x speed.
    static constexpr double MovesSecondsPerLayer  = 2.0;
    static constexpr double LayersSecondsPerLayer = 1.0;

    // The playback speeds offered, as multiples of the base rate, slowest first. 1x is among them.
    static const std::vector<double>& speeds();

    Mode   mode() const { return m_mode; }
    double speed() const { return m_speed; }
    bool   is_playing() const { return m_playing; }

    void set_mode(Mode mode);
    // Speeds of zero or less are ignored: playback would stand still while showing it is playing.
    void set_speed(double speed);

    // Starts playing from `pos`. When `pos` is already at the end of `last_layer`, playback starts over at the
    // start of `first_layer`, so pressing play after a run has finished plays it again. Returns where
    // playback starts.
    PathPreviewPosition play(PathPreviewPosition pos, int first_layer, int last_layer);
    void                pause();

    // Moves `pos` on by `dt` seconds of wall time. A step longer than a layer goes on across as many layers
    // as it covers, so a slow frame doesn't slow playback down. Reaching the end of `last_layer` pauses.
    // Returns `pos` unchanged while paused.
    PathPreviewPosition advance(PathPreviewPosition pos, int last_layer, double dt);

private:
    Mode   m_mode    = Mode::Moves;
    double m_speed   = 1.0;
    bool   m_playing = false;
    // Layers mode only: time gathered towards the next layer. Moves mode keeps its partial layer in
    // PathPreviewPosition::progress instead.
    double m_layer_time = 0.0;
};

} // namespace GUI
} // namespace Slic3r
