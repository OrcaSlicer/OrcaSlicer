#pragma once

#include <cstddef>
#include <string>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Tokens.hpp"
#include "CanvasUi/Types.hpp"

namespace Slic3r {
namespace GUI {

namespace CanvasUi {
class Context;
struct Metrics;
struct Theme;
} // namespace CanvasUi

// What the files that draw the preview timeline share.
namespace timeline_parts {

inline constexpr double SPEEDS[] = {1.0, 10.0, 100.0, 1000.0};

// The heights of the bands of the bar, which the bar's height sums before it is drawn.
inline constexpr auto ROW_HEIGHT      = CanvasUi::space<48>();
inline constexpr auto OVERVIEW_MARKS  = CanvasUi::space<14>();
inline constexpr auto OVERVIEW_HEIGHT = CanvasUi::space<48>();
// Room over the ribbon for the label of the playhead and the glyphs of the marks.
inline constexpr auto RIBBON_GAP      = CanvasUi::space<16>();
inline constexpr auto RIBBON_HEIGHT   = CanvasUi::space<40>();
inline constexpr auto BOTTOM_PADDING  = CanvasUi::space<8>();

// The sizes of the timeline at a scale, and the opacities that keep its parts apart.
struct TimelineSizes
{
    static constexpr float BAND_ALPHA        = 0.10f;
    static constexpr float BAR_ALPHA         = 0.75f;
    static constexpr float CLIP_AFTER_ALPHA  = 0.5f;
    static constexpr float HATCH_ALPHA       = 0.35f;
    static constexpr float SPAN_BEFORE_ALPHA = 0.3f;
    static constexpr float SPAN_AFTER_ALPHA  = 0.35f;
    static constexpr float MARK_TINT_ALPHA   = 0.16f;

    explicit TimelineSizes(const CanvasUi::Metrics& m);

    // The bar and its bands.
    float side_pad, row, overview_marks, overview, ribbon_gap, ribbon;
    // The tracks of the filaments and what stands left of them.
    float tracks_top, track, track_pitch, nozzle_gap, gutter, nozzle_gutter, track_swatch_gap, nozzle_letter_raise;
    // The row.
    float play_grow, zone_gap, stat_gap, caption_gap, value_pad, glyph_box, glyph_slot_gap, swatch, swatch_gap, chevron, jump_offset;
    // The popovers.
    float footer_gap, range_width, jump_width, mark_width, mark_code_height;
    // The overview.
    float bars_room_top, ruler_spacing, ruler_label_gap, ruler_tick, ruler_patch, arm, stroke, playhead, glyph_radius, overview_glyph_box,
        group_gap, target, count_pad, drag_threshold;
    // The ribbon.
    float strip, tools, inset, number_pad, text_top, move_tick, label_lift, label_pad, label_side, glyph_gap, mark_line_top,
        glyph_lift, hatch_step, clip_min, move_min, move_detail;
};

// The shape a mark of the type is drawn in.
CanvasUi::MarkShape mark_shape(CustomGCode::Type type);
// The bracket of the In point, its arms to the right.
void draw_bracket(const CanvasUi::Painter& paint, const CanvasUi::Color& color, float x, float top, float bottom, float arm, float width);
// The line of a playhead, whole pixels wide and centred on x.
void draw_playhead_line(const CanvasUi::Painter& paint, const CanvasUi::Color& color, float x, float top, float bottom, float width);

const CanvasUi::Context& ui();
const CanvasUi::Theme&   theme();
const CanvasUi::Metrics& metrics();

std::string mark_type_name(CustomGCode::Type type);
std::string trimmed(const std::string& text);
std::string speed_label(double speed);
// The division of the time ruler, in one unit when it is round.
std::string ruler_label(double seconds);
std::string layer_z_text(double z);
std::string layer_text(size_t layer, double z);

} // namespace timeline_parts
} // namespace GUI
} // namespace Slic3r
