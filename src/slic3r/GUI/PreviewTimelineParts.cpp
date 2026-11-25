#include "PreviewTimelineParts.hpp"

#include <cmath>
#include <cstdio>
#include <string>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Context.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Tokens.hpp"
#include "CanvasUi/Types.hpp"
#include "I18N.hpp"
#include "LegendText.hpp"
#include "PreviewPanelParts.hpp"
#include "format.hpp"

namespace Slic3r {
namespace GUI {
namespace timeline_parts {

using namespace CustomGCode;

const CanvasUi::Context& ui() { return *CanvasUi::Context::current(); }
const CanvasUi::Theme&   theme() { return ui().theme(); }
const CanvasUi::Metrics& metrics() { return ui().metrics(); }

std::string mark_type_name(Type type)
{
    switch (type) {
    case PausePrint: return _u8L("Pause");
    case ColorChange: return _u8L("Color Change");
    case ToolChange: return _u8L("Change Filament");
    case Custom: return _u8L("Custom G-code");
    // TRN A mark of the preview timeline that runs the template custom G-code of the printer before its layer.
    case Template: return _u8L("Custom Template");
    default: return {};
    }
}

std::string trimmed(const std::string& text)
{
    const size_t end = text.find_last_not_of(" \t\r\n");
    return end == std::string::npos ? std::string() : text.substr(0, end + 1);
}

std::string speed_label(double speed)
{
    // TRN The speed of the playback of the print in the preview, as a multiple of real time: "10×".
    return format(_u8L("%1%×"), int(speed));
}

std::string ruler_label(double seconds)
{
    const long s = std::lround(seconds);
    if (s == 0)
        return "0";
    if (s % 86400 == 0)
        // TRN Whole days on the time ruler of the preview timeline, as "2d".
        return format(_u8L_CONTEXT("%1%d", "Legend time"), s / 86400);
    if (s % 3600 == 0)
        // TRN Whole hours on the time ruler of the preview timeline, as "3h".
        return format(_u8L_CONTEXT("%1%h", "Legend time"), s / 3600);
    if (s % 60 == 0 && s < 3600)
        // TRN Whole minutes on the time ruler of the preview timeline, as "10m".
        return format(_u8L_CONTEXT("%1%m", "Legend time"), s / 60);
    return legend_time(float(seconds), translated_legend_units());
}

std::string layer_text(size_t layer, double z)
{
    // TRN A layer of the print on the preview timeline: its number from 1 and its height, as "Layer 96 · Z 7.80 mm".
    return format(_u8L("Layer %1% · Z %2% mm"), layer + 1, layer_z_text(z));
}

std::string layer_z_text(double z)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", z);
    return buffer;
}

TimelineSizes::TimelineSizes(const CanvasUi::Metrics& m)
{
    using CanvasUi::space;
    side_pad            = m.px(space<8>());
    row                 = m.whole_px(ROW_HEIGHT);
    overview_marks      = m.whole_px(OVERVIEW_MARKS);
    overview            = m.whole_px(OVERVIEW_HEIGHT);
    ribbon_gap          = m.whole_px(RIBBON_GAP);
    ribbon              = m.whole_px(RIBBON_HEIGHT);
    tracks_top          = m.whole_px(space<4>());
    track               = m.whole_px(space<4>());
    track_pitch         = m.whole_px(space<8>());
    nozzle_gap          = m.whole_px(space<6>());
    gutter              = m.px(space<12>());
    nozzle_gutter       = m.px(space<22>());
    track_swatch_gap    = m.px(space<8>());
    nozzle_letter_raise = m.px(space<1>());
    play_grow           = m.px(space<4>());
    zone_gap            = m.px(space<28>());
    stat_gap            = m.px(space<16>());
    caption_gap         = m.px(space<2>());
    value_pad           = m.px(space<4>());
    glyph_box           = 2.f * std::round(0.5f * m.px(space<18>()));
    // A gap past the reach of the layer value's hover, so that the glyph's target keeps 24 around its centre.
    glyph_slot_gap      = m.px(space<8>());
    swatch              = m.px(space<10>());
    swatch_gap          = m.px(space<4>());
    chevron             = m.px(space<12>());
    jump_offset         = m.px(space<12>());
    footer_gap           = m.px(space<8>());
    range_width         = m.px(space<280>());
    jump_width          = m.px(space<240>());
    mark_width          = m.px(space<320>());
    mark_code_height    = m.px(space<96>());
    bars_room_top       = m.px(space<4>());
    ruler_spacing       = m.px(space<80>());
    ruler_label_gap     = m.px(space<2>());
    ruler_tick          = m.px(space<6>());
    ruler_patch         = m.px(space<1>());
    arm                 = m.px(space<4>());
    stroke              = std::round(m.px(CanvasUi::Stroke::md));
    playhead            = m.whole_px(space<2>());
    glyph_radius        = m.px(space<4>());
    overview_glyph_box  = 2.f * std::round(0.5f * m.px(space<14>()));
    group_gap           = m.px(space<2>());
    target              = m.px(space<24>());
    count_pad           = m.px(space<8>());
    drag_threshold      = m.px(space<4>());
    strip               = m.px(space<6>());
    tools               = m.px(space<4>());
    inset               = m.px(space<2>());
    // Small enough that a clip of the least width holds a number of three digits.
    number_pad          = m.px(space<4>());
    text_top            = m.px(space<2>());
    move_tick           = m.px(space<4>());
    label_lift          = m.whole_px(space<1>());
    label_pad           = m.px(space<12>());
    label_side          = m.px(space<6>());
    glyph_gap           = m.px(space<4>());
    mark_line_top       = m.px(space<4>());
    glyph_lift          = m.px(space<8>());
    hatch_step          = m.px(space<6>());
    clip_min            = m.px(space<28>());
    move_min            = m.px(space<4>());
    move_detail         = m.px(space<2>());
}

CanvasUi::MarkShape mark_shape(Type type)
{
    switch (type) {
    case PausePrint: return CanvasUi::MarkShape::Bars;
    case Custom:
    case Template: return CanvasUi::MarkShape::Diamond;
    case ToolChange: return CanvasUi::MarkShape::Nozzle;
    default: return CanvasUi::MarkShape::Dot;
    }
}

void draw_bracket(const CanvasUi::Painter& paint, const CanvasUi::Color& color, float x, float top, float bottom, float arm, float width)
{
    paint.line(CanvasUi::Point(x, top), CanvasUi::Point(x, bottom), color, width);
    paint.line(CanvasUi::Point(x, top), CanvasUi::Point(x + arm, top), color, width);
    paint.line(CanvasUi::Point(x, bottom), CanvasUi::Point(x + arm, bottom), color, width);
}

void draw_playhead_line(const CanvasUi::Painter& paint, const CanvasUi::Color& color, float x, float top, float bottom, float width)
{
    const float left = x - std::round(0.5f * width);
    paint.fill_rect(CanvasUi::Rect(left, top, left + width, bottom), color);
}

} // namespace timeline_parts
} // namespace GUI
} // namespace Slic3r
