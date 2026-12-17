#pragma once

#include <array>
#include <cstddef>

#include "CanvasUi/Types.hpp"
#include "PreviewPanelSlots.hpp"

namespace Slic3r {
namespace GUI {

struct PreviewOverlayInput
{
    float canvas_width{0.f};
    float canvas_height{0.f};
    float scale{1.f};
    float corner_right{0.f};
    float plates_right{0.f};
    float corner_height{0.f};
    float top_left_reserved{0.f};
    float timeline_height{0.f};
    // The classic sliders stand over the scene: the layer slider along the right edge, the move slider along the bottom.
    float right_reserved{0.f};
    float bottom_reserved{0.f};
};

// Where the overlays of the preview stand: the timeline docked along the bottom of the canvas, and everything else
// inside the scene over it.
struct PreviewOverlayLayout
{
    float scale{1.f};
    float gap{0.f};
    // The header of a panel of a column, which a panel above it leaves room for.
    float panel_header{0.f};

    CanvasUi::Rect scene;
    CanvasUi::Rect timeline;

    // The room of the position card: from the corner to the right edge, along the bottom of the scene.
    float band_left{0.f};
    float band_right{0.f};
    float band_bottom{0.f};

    float overlay_right{0.f};
    float column_top{0.f};
    float overlays_bottom{0.f};
    float left_column_left{0.f};
    float left_column_top{0.f};
    float left_column_bottom{0.f};

    float corner_offset(float canvas_height) const { return canvas_height - band_bottom; }
    float panel_width(float wanted) const;
    float panel_left(float width) const;
    // The bottom of a panel over left..right, kept a gap above the move panel when that comes within a gap of it.
    float bottom_clear_of(const CanvasUi::Rect &move_panel, float left, float right, float bottom) const;
    // The heights are those of the last frame; whether the G-code panel gives way to a panel under it
    // goes by that panel being shown, as a panel just shown has no height yet.
    std::array<PreviewPanelPlacement, PREVIEW_PANEL_COUNT> place_panels(const PreviewPanelSlots &slots, const PreviewPanelHeights &heights,
                                                                        const PreviewPanelShown &shown) const;
};

PreviewOverlayLayout compute_preview_overlay_layout(const PreviewOverlayInput &input);

} // namespace GUI
} // namespace Slic3r
