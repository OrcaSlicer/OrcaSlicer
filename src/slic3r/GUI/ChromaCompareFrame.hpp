#ifndef slic3r_ChromaCompareFrame_hpp_
#define slic3r_ChromaCompareFrame_hpp_

// A ChromaStack picture beside the print it is predicted to make, in a window of its own.
//
// The layer card shows the same comparison, but at the width of the panel, which is too small to
// tell whether a face is still the face or a line of text still reads - and a portrait, narrowed to
// keep its shape, is smaller still. This is the same split view at any size: an ordinary top-level
// window that can be resized, maximised, or moved to a second screen and left there while the
// stack is edited in the main window. The gizmo pushes new images into it as the picture and the
// solve change.
//
// Plain 2D painting rather than a wxGLCanvas, for the reason TextureProjectorFrame gives: a second GL
// canvas would have to share the application's one context.

#include <wx/bitmap.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/image.h>
#include <wx/string.h>

#include <utility>
#include <vector>

#include "GUI_Utils.hpp"

class wxWindow;

namespace Slic3r {
struct DecodedHeightTexture;

namespace GUI {

class ChromaCompareFrame : public DPIFrame
{
public:
    explicit ChromaCompareFrame(wxWindow *parent);
    ~ChromaCompareFrame() override;

    // What the right side of the split can show, chosen by the tabs along the top: the colours the
    // solve predicts, the same lit as a print is (relief, sheen and top lines), or how far each part of
    // the picture is from what the stack can print.
    enum View
    {
        ViewPrints = 0,
        ViewLit,
        ViewWrong,
        ViewCount
    };

    // The picture on the left of the split, and the three views of the print for the right. Any may be
    // colour or grey; an empty DecodedHeightTexture is a view there is nothing for yet, and its tab is
    // left out.
    void set_images(const DecodedHeightTexture &picture, const DecodedHeightTexture &print, const DecodedHeightTexture &lit,
                    const DecodedHeightTexture &wrong);
    void set_view(View view);

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    wxImage  m_picture;
    wxImage  m_views[ViewCount];
    View     m_view     = ViewPrints;
    float    m_split    = 0.5f; // where the picture ends, as a fraction of the image's width
    bool     m_dragging = false;

    // The picture and the shown view scaled to the rectangle they were last drawn into, so a repaint
    // that is not a resize does not rescale them.
    wxBitmap m_picture_bmp;
    wxBitmap m_print_bmp;
    wxSize   m_scaled_for;

    // The view the tabs show, falling back to the first one there is an image for.
    View   shown_view() const;
    wxString view_caption(View view) const;
    // The tabs' rectangles, one per view with an image, in the strip along the top.
    std::vector<std::pair<View, wxRect>> tab_rects() const;
    int    tabs_height() const;
    wxRect image_rect() const;
    void   set_split_from(int x);
    void   end_drag();

    void on_paint(wxPaintEvent &);
    void on_left_down(wxMouseEvent &);
    void on_left_up(wxMouseEvent &);
    void on_motion(wxMouseEvent &);
    void on_capture_lost(wxMouseCaptureLostEvent &);
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_ChromaCompareFrame_hpp_
