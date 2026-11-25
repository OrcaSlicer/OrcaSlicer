#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Types.hpp"
#include "Shortcuts.hpp"
#include "TimelineMarks.hpp"
#include "TimelineModel.hpp"

namespace Slic3r {
namespace GUI {

// The bar along the bottom of the preview, in place of both sliders when it is chosen: the transport row, the overview of
// the whole print and the ribbon around the playhead, on the print-time axis. It holds the marks of the layers and hands
// the viewer the layers and the move to show.
class PreviewTimeline
{
public:
    void set_moves(TimelineMoves moves);
    TimelineMarks&       marks() { return m_marks; }
    const TimelineMarks& marks() const { return m_marks; }
    // The colours of the line types, by the role a move carries; a role past the end is not drawn.
    void set_role_colors(std::vector<CanvasUi::Color> colors) { m_role_colors = std::move(colors); }

    bool   empty() const { return m_model.empty(); }
    size_t layers_count() const { return m_model.layers_count(); }
    size_t in_layer() const { return m_cursor.in_layer(); }
    size_t playhead_layer() const { return m_model.empty() ? 0 : m_cursor.playhead_layer(m_model); }
    double layer_z(size_t layer) const;
    bool   in_at_first() const { return m_cursor.in_layer() == 0; }
    bool   playhead_at_last() const { return playhead_layer() + 1 >= layers_count(); }
    void   set_span(size_t in, size_t playhead_layer);
    void   restore(const TimelineAnchor& anchor);
    TimelineAnchor anchor() const { return m_cursor.anchor(m_model); }
    // Where the result before the last set_moves() was shown, and the height of its top layer; nothing for a first result.
    // Once restore() has put it back, the layers set again for the same result keep where the cursor stands.
    std::optional<TimelineAnchor> previous_anchor() const;
    float                         previous_top_z() const;
    // The plate or the file the result comes from; whether it differs from the last one's.
    bool set_source(std::string source)
    {
        const bool changed = source != m_source;
        m_source           = std::move(source);
        return changed;
    }

    // The viewer reset what it shows, as after a line type was hidden: the next frame gives it the layers and the move again.
    void     invalidate_view() { m_layers_changed = m_move_changed = true; }
    bool     shows_all() const { return !m_model.empty() && m_cursor.in_layer() == 0 && m_cursor.playhead() + 1 == m_model.moves_count(); }
    // What changed since the viewer last took it: the layers shown, or only the move.
    bool     view_change_pending() const { return m_layers_changed || m_move_changed; }
    bool     take_layers_change();
    bool     take_move_change();
    uint32_t playhead_vertex() const;
    size_t   playhead_move_in_layer() const;
    size_t   moves_in_playhead_layer() const;

    void step_moves(long steps);
    void step_layers(long steps);
    void to_layer_first_move();
    void to_layer_last_move();
    void jump_to_vertex(uint32_t vertex);
    void jump_to_layer(size_t layer);
    void toggle_single_layer();
    bool single_layer() const { return m_cursor.single_layer(); }
    void set_in_here();
    void reset_in();
    void toggle_playback();
    bool playing() const { return m_playback.playing(); }
    void stop_playback() { m_playback.stop(); }
    void open_go_to_layer() { m_go_to_layer_requested = true; }
    // The keys of the preview on the timeline; faster for the steps taken five at a time. Whether it took the key.
    bool handle_shortcut(Shortcut shortcut, bool faster);

    bool collapsed() const { return m_collapsed; }
    void set_collapsed(bool collapsed) { m_collapsed = collapsed; }
    bool snap() const { return m_snap; }
    void set_snap(bool snap) { m_snap = snap; }
    // The settings the user changed in this frame, for the app config.
    bool take_settings_change();

    // Whether the wheel over the overview or the ribbon of the last frame moved or zoomed the timeline.
    bool on_wheel(const CanvasUi::Point& pos, float steps, bool faster, bool zoom);
    bool dragging() const { return m_drag != Drag::None; }

    float height(float scale) const;
    void  render(const CanvasUi::Rect& rect);

private:
    enum class Drag : unsigned char { None, Overview, Ribbon, Bracket };

    // A step of the zoom buttons, and the finer one of the wheel.
    static constexpr double ZOOM_STEP       = 1.5;
    static constexpr double WHEEL_ZOOM_STEP = 1.25;

    struct Areas
    {
        CanvasUi::Rect bar;
        CanvasUi::Rect row;
        CanvasUi::Rect overview;
        CanvasUi::Rect curve;
        CanvasUi::Rect ribbon;
    };

    void cursor_changed(size_t old_layer, size_t old_in);
    template<class Change> void change_cursor(Change&& change)
    {
        const size_t old_layer = playhead_layer();
        const size_t old_in    = m_cursor.in_layer();
        change();
        cursor_changed(old_layer, old_in);
    }
    void set_playhead(size_t move);
    void rebuild_scale();
    void fit_layer();
    double playhead_time() const;
    double ribbon_offset() const;
    double zoom_min() const;
    double zoom_max() const;
    void   set_zoom_fraction(float fraction);
    void   zoom_by(double factor);
    void   toggle_snap();
    float  zoom_fraction() const;

    Areas areas(const CanvasUi::Rect& rect) const;
    void  draw_transport(const Areas& a);
    void  draw_overview(const Areas& a);
    void  draw_ribbon(const Areas& a);
    void  draw_mark_glyph(const CanvasUi::Point& center, CustomGCode::Type type, const CanvasUi::Color& color, float radius) const;
    void  draw_marks_list();
    void  draw_mark_popover();
    void  draw_go_to_layer();
    void  draw_layer_menu();
    void  draw_overflow_menu();
    void  draw_speed_menu(const CanvasUi::Rect& anchor);
    void  draw_filament_menu();
    void  open_mark(size_t layer, const CanvasUi::Point& at);

    TimelineModel                m_model;
    std::optional<TimelineAnchor> m_previous_anchor;
    float                         m_previous_top_z{0.f};
    bool                          m_restored{false};
    std::string                   m_source;
    RibbonScale                  m_scale;
    TimelineCursor               m_cursor;
    TimelinePlayback             m_playback;
    std::vector<CanvasUi::Color> m_role_colors;
    TimelineMarks                m_marks;
    float                        m_z_max{0.f};
    size_t                       m_moves_max{0};
    // The overview's profile, a column per pixel, kept until the moves or the size of the curve change.
    struct ProfileColumn
    {
        size_t layer;
        double time;
        float  height;
    };
    std::vector<ProfileColumn> m_profile;
    CanvasUi::Size             m_profile_size;


    bool m_layers_changed{true};
    bool m_move_changed{true};
    bool m_settings_changed{false};
    bool m_collapsed{false};
    bool m_snap{false};

    double m_zoom{0.0};
    float  m_scale_factor{1.f};
    float  m_ribbon_width{0.f};
    bool   m_scale_dirty{true};

    Drag   m_drag{Drag::None};
    double m_drag_start_offset{0.0};
    float  m_drag_start_x{0.f};
    bool   m_drag_moved{false};
    double m_last_frame_time{0.0};
    bool   m_playback_clock{false};

    Areas  m_areas;
    size_t m_mark_layer{0};
    CanvasUi::Point m_mark_anchor;
    std::string     m_mark_draft;
    bool            m_mark_requested{false};
    bool            m_go_to_layer_requested{false};
    long long       m_go_to_layer{1};
    size_t          m_menu_layer{0};
    CanvasUi::Point m_menu_anchor;
    CanvasUi::Rect  m_filament_anchor;
    CanvasUi::Point m_overflow_anchor;
    // The groups of the transport row that went into the overflow menu in the last frame.
    struct Overflowed
    {
        bool speed{false};
        bool steps{false};
        bool range{false};
        bool snap{false};
        bool zoom{false};
    } m_overflowed;
    bool            m_overflow_requested{false};
    bool            m_overflow_open{false};
    bool            m_menu_requested{false};
    size_t          m_filament_layer{0};
    bool            m_filaments_requested{false};
    std::vector<size_t> m_list_layers;
    CanvasUi::Rect      m_list_anchor;
    bool                m_list_requested{false};
    bool                m_list_open{false};
};

} // namespace GUI
} // namespace Slic3r
