#pragma once

#include <functional>
#include <optional>
#include <vector>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/font.h>
#include <wx/panel.h>
#include <wx/recguard.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/window.h>
#include "libslic3r/CurveModel.hpp"

class wxReadOnlyDC;

namespace Slic3r::GUI {

using CurveEditorView = CurveView;

struct CurveEditorAppearance {
    wxString x_label;
    wxString y_label;
    std::optional<double> reference_y;
    wxString reference_label;
    double fill_min = 0.0;
    double fill_max = 1.0;
    // An x range hatched behind the curve, such as readings the model treats apart; none while empty.
    double shaded_min_x = 0.0;
    double shaded_max_x = 0.0;
};

// A numeric XY plot. It owns interaction and presentation, not model constraints or serialization.
class CurveEditorPanel : public wxPanel
{
public:
    using Interpolator = CurveModel::Interpolator;
    CurveEditorPanel(wxWindow* parent, const CurveEditorAppearance& appearance, const CurveViewLimits& view_limits);
    ~CurveEditorPanel() override;
    void set_data(const std::vector<double>& x, const std::vector<double>& y,
                  const std::vector<wxString>& tooltips, Interpolator interpolate);
    void set_view(const CurveEditorView& view);
    void set_view_limits(const CurveViewLimits& limits);
    // Labels, the reference line and the shaded range. The plot is laid out again for the new labels.
    void set_appearance(const CurveEditorAppearance& appearance);
    const CurveEditorView& view() const { return m_view; }
    // Whether the view shows every point, as it does when there are none.
    bool all_points_visible() const;
    void select_point(int row);
    void finish_drag();
    void set_touchpad_controls(bool enabled);
    bool has_automatic_touchpad_controls() const { return m_automatic_touchpad_controls; }

    std::function<void()> before_drag;
    // A point drag has ended: released, cancelled, or its capture was lost.
    std::function<void()> after_drag;
    std::function<void(int)> on_select;
    std::function<void(int, double, double)> on_move;
    // Apply both offsets in model units together, once per navigation frame.
    std::function<void(double, double)> on_pan;
    std::function<void(double, bool, double)> on_zoom;

private:
    struct AxisTick {
        double value;
        wxString label;
    };
    static std::vector<AxisTick> axis_ticks(double minimum, double maximum, int pixels, const wxReadOnlyDC& dc, bool horizontal, int gap);
    static int axis_label_width(double minimum, double maximum, double minimum_span, int pixels, const wxReadOnlyDC& dc, int gap);
    void on_activate(wxActivateEvent& event);
    // A paint handler passes its DC, with the panel's font set: it must not create another one.
    wxRect chart_rect(const wxReadOnlyDC* paint_dc = nullptr) const;
    wxPoint chart_point(double x, double y, const wxRect& plot) const;
    bool point_visible(double x, double y) const;
    int hit_test(const wxPoint& position) const;
    void drag_point(const wxPoint& position);
    void set_cursor(wxStockCursor cursor);
    void zoom_view(double steps, bool vertical, const wxPoint& position);
    void pinch_zoom(double factor, const wxPoint& position);
    struct NativeScroll {
        bool touchpad;
        std::optional<double> pixels;
    };
    NativeScroll scroll_input(bool horizontal) const;
#ifdef __WXOSX__
    std::optional<NativeScroll> mac_scroll_input(bool horizontal) const;
#endif
    void queue_pan(double pixels_x, double pixels_y);
    void flush_pan();
    void cancel_pan();
    void paint_chart();

    CurveEditorAppearance m_appearance;
    wxWindow* m_top_level = nullptr;
    CurveViewLimits m_view_limits;
    CurveEditorView m_view;
    std::vector<double> m_x;
    std::vector<double> m_y;
    std::vector<wxString> m_tooltips;
    Interpolator m_interpolate;
    int m_selected_point = -1;
    int m_dragged_point = -1;
    int m_hovered_point = -1;
    wxStockCursor m_cursor = wxCURSOR_ARROW;
    wxPoint m_drag_start;
    wxPoint m_drag_previous;
    double m_drag_x = 0.0;
    double m_drag_y = 0.0;
    wxRecursionGuardFlag m_zoom_depth = 0;
    wxRecursionGuardFlag m_pan_depth = 0;
    bool m_middle_panning = false;
    bool m_touchpad_controls = false;
    bool m_automatic_touchpad_controls = false;
    bool m_pan_gesture_active = false;
    bool m_zoom_gesture_active = false;
    wxTimer m_pan_timer;
    double m_pending_pan_x = 0.0;
    double m_pending_pan_y = 0.0;
    double m_gesture_zoom_factor = 1.0;
    mutable std::optional<wxRect> m_plot_rect;
    mutable wxSize m_plot_size;
    mutable wxSize m_plot_dpi;
    mutable wxFont m_plot_font;
};

} // namespace Slic3r::GUI
