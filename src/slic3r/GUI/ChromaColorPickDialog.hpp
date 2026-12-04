#pragma once

// Reading a ChromaStack filament's colour off a photo of something printed in it.
//
// A filament's colour on the card is the project's colour for its slot, which somebody picked from a
// swatch and which is rarely what the plastic looks like once printed. Every colour the card predicts
// is computed from it, so a wrong one is wrong everywhere. This dialog takes the colour from the print
// itself: the user loads a photo, clicks on the plastic, and optionally on a sheet of white paper in
// the same light, which balances out the lamp and the camera (chroma_color_from_photo()). The caller
// decides what the colour is written to.

#include <optional>

#include <wx/image.h>

#include "GUI_Utils.hpp"
#include "libslic3r/ChromaStack.hpp"
#include "libslic3r/Color.hpp"

class Label;
class LabeledCheckBox;
class wxWindow;

namespace Slic3r { namespace GUI {

class DialogButtons;

class ChromaColorPickDialog : public DPIDialog
{
public:
    ChromaColorPickDialog(wxWindow *parent, const ChromaFilament &filament);
    ~ChromaColorPickDialog() override;

    // The colour "Use it" was pressed on. Only meaningful after ShowModal() returned wxID_OK.
    const ColorRGB &result() const { return m_result; }

    class PhotoPanel;
    class Swatch;

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    ColorRGB m_result;
    wxImage  m_photo;

    PhotoPanel      *m_photo_panel = nullptr;
    Swatch          *m_was         = nullptr;
    Swatch          *m_measured    = nullptr;
    Label           *m_hint        = nullptr;
    Label           *m_notes       = nullptr;
    LabeledCheckBox *m_white       = nullptr;
    DialogButtons   *m_buttons     = nullptr;

    void load_photo();
    void analyse();
    int  side_width() const;
};

// The colour of `filament` as a photo of a print shows it, or nothing when the dialog was cancelled.
std::optional<ColorRGB> pick_filament_color_from_photo(wxWindow *parent, const ChromaFilament &filament);

}} // namespace Slic3r::GUI
