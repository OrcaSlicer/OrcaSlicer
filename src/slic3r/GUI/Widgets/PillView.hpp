#pragma once

#include <wx/colour.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/window.h>

namespace Slic3r::GUI {

/**
 * \brief A small rounded text chip, filled and/or outlined. Sizes to its text in the window font
 * (Body_11 unless SetFont() changes it).
 *
 * Pass the colour of the surface it sits on: the parent's background colour is not reliable when the
 * parent paints its own fill (e.g. RoundedRectangle).
 */
class PillView : public wxWindow
{
public:
    /**
     * \param parent   the parent window
     * \param surface  colour behind the pill, shown at its rounded corners
     */
    PillView(wxWindow *parent, const wxColour &surface);

    void set_text(const wxString &text);
    /**
     * \brief Text, fill and border colours; pass wxTransparentColour for no fill or no border.
     */
    void set_colors(const wxColour &fg, const wxColour &fill, const wxColour &border);

    enum class Shape { Rounded, Capsule }; ///< Capsule: fully round ends at any height
    void set_shape(Shape shape);

    /**
     * \brief Show a trailing chevron in the text colour, to tell that a click opens a menu.
     *
     * \note The pill only draws the chevron; the owner handles the click.
     */
    void set_dropdown(bool dropdown);

    /**
     * \brief Distance in pixels from the pill's left edge to its text, so other content can line up
     *        with the text instead of the pill.
     *
     * \note Valid while the pill keeps its best width; a stretched pill centres its text further in.
     */
    int text_inset() const;

protected:
    wxSize DoGetBestSize() const override;

private:
    void on_paint(wxPaintEvent &);

    wxString m_text;
    wxColour m_fg, m_fill, m_border;
    Shape    m_shape{Shape::Rounded};
    bool     m_dropdown{false};
};

} // namespace Slic3r::GUI
