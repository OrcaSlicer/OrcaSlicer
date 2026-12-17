#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Menu.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/Types.hpp"
#include "CanvasUi/Zone.hpp"
#include "PreviewTimelineParts.hpp"
#include "Shortcuts.hpp"
#include "TimelineMarks.hpp"
#include "TimelineModel.hpp"

namespace Slic3r {
namespace GUI {

struct TimelineFilament
{
    enum class Nozzle : unsigned char { None, Left, Right };

    uint8_t         id{0};
    CanvasUi::Color color;
    std::string     type;
    Nozzle          nozzle{Nozzle::None};
};

// The bar along the bottom of the preview, in place of both sliders when it is chosen: the transport row, the overview of
// the whole print and the ribbon around the playhead, on the print-time axis. It holds the marks of the layers and hands
// the viewer the layers and the move to show.
class PreviewTimeline
{
public:
    void set_moves(TimelineMoves moves);
    TimelineMarks&       marks() { return m_marks; }
    const TimelineMarks& marks() const { return m_marks; }
    // A role past the end is not drawn.
    void set_role_colors(std::vector<CanvasUi::Color> colors) { m_role_colors = std::move(colors); }
    void set_role_names(std::vector<std::string> names) { m_role_names = std::move(names); }
    // How the keys of the actions read in the tooltips, as the user bound them.
    void set_key_label(std::function<std::string(Shortcut)> label) { m_key_label = std::move(label); }
    // Shown only when the print uses more than one.
    void set_filaments(std::vector<TimelineFilament> filaments) { m_filaments = std::move(filaments); }

    bool   empty() const { return m_model.empty(); }
    size_t layers_count() const { return m_model.layers_count(); }
    size_t in_layer() const { return m_position.in_layer(); }
    size_t playhead_layer() const { return m_model.empty() ? 0 : m_position.playhead_layer(m_model); }
    double layer_z(size_t layer) const;
    void   set_range(size_t in, size_t playhead_layer);
    void   restore(const TimelineAnchor& anchor);
    TimelineAnchor anchor() const { return m_position.anchor(m_model); }
    // Where the result before the last set_moves() was shown, and the height of its top layer; nothing for a first result.
    // Once restore() has put it back, the layers set again for the same result keep where the cursor stands.
    std::optional<TimelineAnchor> previous_anchor() const;
    float                         previous_top_z() const;
    // Whether the plate or the file the result comes from differs from the last one's.
    bool set_source(std::string source)
    {
        const bool changed = source != m_source;
        m_source           = std::move(source);
        return changed;
    }

    // The viewer reset what it shows, as after a line type was hidden: the next frame gives it the layers and the move again.
    void     invalidate_view() { m_layers_changed = m_move_changed = true; }
    bool     shows_all() const { return !m_model.empty() && m_position.in_layer() == 0 && m_position.playhead() + 1 == m_model.moves_count(); }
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
    // The move of the playhead's layer, from its first.
    void jump_to_move_in_layer(size_t move);
    void show_whole_print();
    // What the popover of the range applies: the layers between the two, or the last one alone.
    void apply_range(size_t first, size_t last, bool one_layer);
    void toggle_single_layer();
    bool single_layer() const { return m_position.single_layer(); }
    void set_in_here();
    void reset_in();
    void toggle_playback();
    bool playing() const { return m_playback.playing(); }
    void stop_playback() { m_playback.stop(); }
    void open_jump_to_layer() { m_requested.jump = true; m_jump_to_move = false; m_jump_anchor_x = m_layer_value_x; }
    void open_jump_to_move() { m_requested.jump = true; m_jump_to_move = true; }
    // The keys of the preview on the timeline; faster for the steps taken five at a time. Whether it took the key.
    bool handle_shortcut(Shortcut shortcut, bool faster);

    bool collapsed() const { return m_collapsed; }
    void set_collapsed(bool collapsed) { m_collapsed = collapsed; }
    bool snap() const { return m_snap; }
    void set_snap(bool snap) { m_snap = snap; }
    // The settings the user changed in this frame, for the app config.
    bool take_settings_change();

    bool dragging() const { return m_drag != Drag::None; }
    // A drag the button-up of which will not come, as when the mouse was taken away: nothing it would do is done.
    void cancel_drag()
    {
        m_drag       = Drag::None;
        m_drag_moved = false;
    }

    float height(float scale) const;
    void  render(const CanvasUi::Rect& rect);

private:
    // Range is swept from where neither the playhead nor the bracket is.
    enum class Drag : unsigned char { None, OverviewPlayhead, Range, Ribbon, Bracket, RibbonBracket };
    // The items of the menu of a layer, which the button that adds a mark shows without the jump and the edits.
    enum LayerMenuItem : int { AddPause, AddCustom, AddTemplate, JumpTo, EditCustom, DeleteMark, FilamentBase = 100 };

    static constexpr double ZOOM_STEP       = 1.5;
    static constexpr double WHEEL_ZOOM_STEP = 1.25;

    struct Areas
    {
        CanvasUi::Rect bar;
        CanvasUi::Rect row;
        CanvasUi::Rect overview;
        CanvasUi::Rect bars;
        // Empty with one filament.
        CanvasUi::Rect tracks;
        CanvasUi::Rect ribbon;
    };

    void position_changed(size_t old_layer, size_t old_in);
    template<class Change> void change_position(Change&& change)
    {
        const size_t old_layer = playhead_layer();
        const size_t old_in    = m_position.in_layer();
        change();
        position_changed(old_layer, old_in);
    }
    void set_playhead(size_t move);
    // What the user does to the playhead stops playback first.
    void jump(size_t move);
    // The last move of its layer when the playhead snaps to layers.
    size_t snapped(size_t move) const { return m_snap ? m_model.layer_last_move(m_model.layer_of(move)) : move; }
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

    // The widths of what the row shows, each as wide as the widest value it takes in this print, and what of it fits.
    struct RowLayout
    {
        float time_full, time_short, layer, z, move, filament_full, filament_short, add, range, speed;
        bool  show_speed, show_steps, show_time_full, show_filament_full, show_snap, show_zoom, show_zoom_slider;
        // The caption and the value line keep one baseline across the row.
        float caption_y, value_y;
    };
    // A layer's clip on the ribbon, and what stands over the ribbon at its left edge.
    struct RibbonEdge
    {
        float                              x;
        TimelineMarks::Iterator mark;
    };

    Areas areas(const CanvasUi::Rect& rect) const;
    float tracks_height(const timeline_parts::TimelineSizes& s) const;
    const TimelineFilament* filament(uint8_t id) const;
    std::string key(Shortcut shortcut) const { return m_key_label ? m_key_label(shortcut) : std::string(); }
    bool  shows_filaments() const { return m_model.filaments().size() > 1; }
    bool  groups_by_nozzle() const;
    // The material and, on a printer of two nozzles, the nozzle of a filament, as " · PLA · Left nozzle".
    std::string filament_rest(uint8_t id) const;
    void  draw_mark(const CanvasUi::Point& center, CustomGCode::Type type, const CanvasUi::Color& color, float radius,
                    const std::optional<CanvasUi::Color>& background = std::nullopt) const;

    // The row.
    RowLayout row_layout(const Areas& a) const;
    void  draw_transport(const Areas& a);
    float draw_view_zone(const Areas& a, const RowLayout& l);
    float draw_actions_zone(const Areas& a, const RowLayout& l);
    void  draw_readings_zone(const Areas& a, const RowLayout& l, float left, float right);
    void  draw_layer_reading(const Areas& a, const RowLayout& l, float x);
    void  draw_add_mark_button(const RowLayout& l, float x, float top);

    // The overview.
    // Over the ribbon the wheel steps moves or zooms the ribbon, over the overview and the row it steps layers.
    void  take_wheel(const Areas& a);
    void  draw_overview(const Areas& a);
    void  refresh_columns(const CanvasUi::Rect& bars);
    void  draw_bars(const CanvasUi::Rect& bars, size_t band_from, size_t band_to, float band_right);
    void  draw_ruler(const CanvasUi::Rect& bars);
    // The playhead's handle is declared first, so that what stands near it does not take it; the bracket's reaches halfway to it.
    struct OverviewHandles
    {
        CanvasUi::ZoneState playhead, bracket;
    };
    OverviewHandles overview_handles(const Areas& a, float bracket_x, float play_x);
    void  draw_overview_marks(const Areas& a, float play_x);
    void  draw_overview_input(const Areas& a, const OverviewHandles& handles);
    float draw_tracks(const Areas& a);

    // The ribbon.
    void  draw_ribbon(const Areas& a);
    void  draw_clip(const Areas& a, size_t l, float& last_label_right, std::vector<RibbonEdge>& marks, std::optional<float>& in_x);
    void  draw_ribbon_overlay(const Areas& a, const std::vector<RibbonEdge>& marks, const std::optional<float>& in_x);
    void  ribbon_input(const Areas& a, const std::optional<float>& in_x);
    void  ribbon_tooltip(size_t layer);

    // The menus and the popovers.
    void  draw_speed_menu(const CanvasUi::Rect& anchor);
    void  draw_add_mark_menu();
    void  draw_range_popover();
    void  draw_jump_popover();
    void  draw_marks_list();
    void  draw_mark_popover();
    void  draw_layer_menu();
    void  draw_overflow_menu();
    std::vector<CanvasUi::MenuItem> layer_menu_items(size_t layer, bool additions_only) const;
    void  apply_layer_menu(int picked, size_t layer, const CanvasUi::Point& anchor);
    void  open_mark(size_t layer, const CanvasUi::Point& at);

    TimelineModel                m_model;
    std::optional<TimelineAnchor> m_previous_anchor;
    float                         m_previous_top_z{0.f};
    bool                          m_restored{false};
    std::string                   m_source;
    RibbonScale                  m_scale;
    TimelinePosition               m_position;
    TimelinePlayback             m_playback;
    std::vector<CanvasUi::Color> m_role_colors;
    std::vector<std::string>     m_role_names;
    std::vector<TimelineFilament> m_filaments;
    TimelineMarks                m_marks;
    std::function<std::string(Shortcut)> m_key_label;
    float                        m_z_max{0.f};
    size_t                       m_moves_max{0};
    // One per pixel, kept until the moves or the size of the bars change.
    std::vector<TimelineOverviewColumn> m_columns;
    double                             m_columns_longest{0.0};
    CanvasUi::Size             m_columns_size;

    bool m_layers_changed{true};
    bool m_move_changed{true};
    bool m_settings_changed{false};
    bool m_collapsed{false};
    bool m_snap{false};

    double m_zoom{0.0};
    float  m_scale_factor{1.f};
    timeline_parts::TimelineSizes m_sizes{CanvasUi::Metrics(1.f)};
    float  m_ribbon_width{0.f};
    bool   m_scale_dirty{true};

    Drag   m_drag{Drag::None};
    double m_drag_start_offset{0.0};
    float  m_drag_start_x{0.f};
    bool   m_drag_moved{false};
    double m_last_frame_time{0.0};
    bool   m_playback_clock{false};

    Areas  m_areas;
    // The menus and popovers asked for while the bar drew, opened after it, out of its window.
    struct Requests
    {
        bool mark{false}, jump{false}, range{false}, add_mark{false}, overflow{false}, layer_menu{false}, marks_list{false};
    } m_requested;
    size_t m_mark_layer{0};
    CanvasUi::Point m_mark_anchor;
    std::string     m_mark_draft;
    std::string     m_jump_text;
    // The same popover asks for a move of the playhead's layer.
    bool            m_jump_to_move{false};
    // Where the popover that goes to a layer or a move opens: over the value clicked, or the layer value.
    float           m_jump_anchor_x{0.f};
    float           m_layer_value_x{0.f};
    std::string     m_range_from;
    std::string     m_range_to;
    // What the switch of the popover holds until Apply.
    bool            m_range_single{false};
    CanvasUi::Rect  m_range_anchor;
    // Whether the menu and the popover were open in the last frame: they open after the bar, out of its window.
    bool            m_add_mark_open{false};
    bool            m_range_open{false};
    bool            m_jump_open{false};
    bool            m_mark_open{false};
    bool            m_ribbon_hovered{false};
    CanvasUi::Rect  m_add_mark_anchor;
    size_t          m_range_drag_start{0};
    size_t          m_menu_layer{0};
    CanvasUi::Point m_menu_anchor;
    CanvasUi::Point m_overflow_anchor;
    // The groups of the transport row that went into the overflow menu in the last frame.
    struct Overflowed
    {
        bool speed{false};
        bool steps{false};
        bool snap{false};
        bool zoom{false};
    } m_overflowed;
    bool            m_overflow_open{false};
    std::vector<size_t> m_list_layers;
    CanvasUi::Rect      m_list_anchor;
    bool                m_list_open{false};
};

} // namespace GUI
} // namespace Slic3r
