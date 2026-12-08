#pragma once

// Measuring a ChromaStack filament from a photo of its printed step wedge.
//
// The card's Measure block prints a wedge (Plater::calib_transmission_distance()) and then asks for the
// step at which the base stopped showing through, read by eye. This dialog is the other way to read the
// same print: the user loads a photo of it, clicks its four corners, and chroma_calibrate_from_photo()
// fits the filament's TD and colour to all of the steps at once. The dialog only gathers the marks and
// shows the fit; everything it reports is computed in libslic3r (ChromaCalibration.hpp), and applying
// the result to the stack or the preset is the caller's.
//
// Plain 2D painting for the photo, for the reason ChromaCompareFrame gives: a second GL canvas would
// have to share the application's one context.

#include <libslic3r/Color.hpp>
#include <optional>
#include <vector>

#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/image.h>
#include <wx/string.h>

#include "GUI_Utils.hpp"
#include "libslic3r/ChromaCalibration.hpp"
#include "libslic3r/ChromaStack.hpp"

class Button;
class Label;
class LabeledCheckBox;
class RadioGroup;
class wxBoxSizer;
class wxWindow;

namespace Slic3r { namespace GUI {

class DialogButtons;

class ChromaCalibrationDialog : public DPIDialog
{
public:
    // `wedge` is the wedge as it was generated (steps, layer height, base layers); `filament` the band's
    // filament as it stands, whose colour and TD the result is shown against; `base` the filament the
    // wedge was printed over.
    ChromaCalibrationDialog(wxWindow *parent, const ChromaWedge &wedge, const ChromaFilament &filament, const ChromaFilament &base);
    ~ChromaCalibrationDialog() override;

    // The fit "Use it" was pressed on. Only meaningful after ShowModal() returned wxID_OK, and then
    // always ok().
    const ChromaCalibration &result() const { return m_result; }

    class PhotoPanel;
    class StepsPanel;
    class Swatch;
    class PairPanel;

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    ChromaCalibrationSetup m_setup;
    ChromaCalibration      m_result;
    wxImage                m_photo;

    PhotoPanel      *m_photo_panel = nullptr;
    StepsPanel      *m_steps       = nullptr;
    Swatch          *m_was         = nullptr;
    Swatch          *m_measured    = nullptr;
    Label           *m_hint        = nullptr;
    Label           *m_td          = nullptr;
    Label           *m_quality     = nullptr;
    Label           *m_notes       = nullptr;
    Label           *m_steps_caption = nullptr;
    LabeledCheckBox *m_white       = nullptr;
    DialogButtons   *m_buttons     = nullptr;

    // Fitted, or read by eye: two neighbouring steps side by side, walked along the wedge until they
    // stop looking alike. Both read the same four corners.
    RadioGroup *m_mode       = nullptr;
    wxBoxSizer *m_fit_pane   = nullptr;
    wxBoxSizer *m_eye_pane   = nullptr;
    PairPanel  *m_pair       = nullptr;
    Button     *m_thinner    = nullptr;
    Button     *m_thicker    = nullptr;
    Label      *m_pair_diff  = nullptr;
    Label      *m_pair_td    = nullptr;
    bool        m_by_eye     = false;
    // The photographed steps, step 1 first whichever end was marked first, and the thinner step of the
    // pair on show (1-based; the pair is it and the next).
    std::vector<ColorRGB> m_samples;
    int                   m_pair_first = 0;

    void load_photo();
    void analyse();
    void set_by_eye(bool by_eye);
    void move_pair(int delta);
    void update_pair();
    bool can_use() const;
    void update_hint();
    void set_text(Label *label, const wxString &text);
    int  side_width() const;
};

// Runs the dialog and returns the fit the user chose to use, or nothing when they cancelled.
//
// What to do with it is the caller's: the measured TD goes into the band (and, as the card's own Measure
// block already advises, into the filament preset's Transmission distance); the measured colour is only
// a measurement when ChromaCalibration::reference is not Preset, and then belongs to the filament preset's
// colour rather than to the band alone, since a band's colour is checked against its preset.
std::optional<ChromaCalibration> calibrate_filament_from_photo(wxWindow *parent, const ChromaWedge &wedge,
                                                               const ChromaFilament &filament, const ChromaFilament &base);

}} // namespace Slic3r::GUI
