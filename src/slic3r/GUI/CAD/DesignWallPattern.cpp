#include "DesignWallPattern.hpp"

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <iterator>

#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/string.h>

#include "libslic3r/CAD/CadDocument.hpp"
#include "slic3r/GUI/I18N.hpp"

namespace Slic3r {
namespace GUI {

namespace {

// Only some of the rows belong to the pattern that is picked now: the sinusoidal ones, the omega ones,
// and the corner ones (which only exist when at least one corner is used).
void enable_rows(bool sine, bool corners,
                 std::initializer_list<wxWindow *> sine_rows,
                 std::initializer_list<wxWindow *> omega_rows,
                 std::initializer_list<wxWindow *> corner_rows)
{
    for (wxWindow *row : sine_rows)
        row->Enable(sine);
    for (wxWindow *row : omega_rows)
        row->Enable(!sine);
    for (wxWindow *row : corner_rows)
        row->Enable(corners);
}

} // namespace

DesignWallPatternCard::DesignWallPatternCard(wxWindow           *parent,
                                             wxSizer           *into,
                                             const SpinFactory &spin,
                                             std::function<void()> changed)
    : m_parent(parent)
{
    // What the pattern comes to, and what of it is untested: above the rows, where it is seen without scrolling.
    m_values   = new wxStaticText(parent, wxID_ANY, wxString());
    m_warnings = new wxStaticText(parent, wxID_ANY, wxString());
    m_warnings->SetForegroundColour(wxColour(230, 140, 20));
    into->Add(m_values, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    into->Add(m_warnings, 0, wxLEFT | wxRIGHT | wxTOP, 12);

    auto *form = new wxFlexGridSizer(2, 8, 8);
    form->AddGrowableCol(1, 1);

    // One row: the caption on the left, the control taking the whole rest of the width.
    auto add_row = [form, parent](const wxString &label, wxWindow *control) {
        auto *caption = new wxStaticText(parent, wxID_ANY, label);
        form->Add(caption, 0, wxALIGN_CENTER_VERTICAL);
        form->Add(control, 1, wxEXPAND);
    };
    auto add_spin = [&](const wxString &label, wxSpinCtrlDouble **slot, double value, double min, double max, double step) {
        *slot = spin(parent, value, min, max, step);
        // The factory returns the framed spin box; its frame is what goes into the sizer.
        add_row(label, (*slot)->GetParent());
    };

    m_face = new wxStaticText(parent, wxID_ANY, _L("(pick a long face)"));
    add_row(_L("Face"), m_face);

    const wxString style_names[] = {_L("Sinusoidal"), _L("Recessed omega (L3)"), _L("Recessed omega, softer (R1)")};
    m_style = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, (int)std::size(style_names), style_names);
    m_style->SetSelection(1);
    add_row(_L("Pattern"), m_style);

    add_spin(_L("Base band"), &m_base_h, 3, 0, 100, 0.5);
    add_spin(_L("Top band"), &m_top_h, 3, 0, 100, 0.5);
    add_spin(_L("Amplitude (0 = auto)"), &m_amplitude, 0, 0, 50, 0.1);
    add_spin(_L("Wavelength (0 = auto)"), &m_wavelength, 0, 0, 200, 1);
    add_spin(_L("Band ramp"), &m_ramp, 3, 0.5, 50, 0.5);

    const wxString side_names[] = {_L("On the picked face"), _L("On the opposite face")};
    m_first_side = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, (int)std::size(side_names), side_names);
    m_first_side->SetSelection(0);
    add_row(_L("First void opens"), m_first_side);

    add_spin(_L("Void radius X (0 = auto)"), &m_rx, 0, 0, 50, 0.1);
    add_spin(_L("Void radius Y (0 = auto)"), &m_ry, 0, 0, 50, 0.1);
    add_spin(_L("Mouth width (0 = auto)"), &m_mouth, 0, 0, 20, 0.1);
    add_spin(_L("Void depth (0 = auto)"), &m_depth, 0, 0, 200, 0.1);
    add_spin(_L("Void pitch (0 = auto)"), &m_pitch, 0, 0, 200, 0.1);

    m_corner_start = new wxCheckBox(parent, wxID_ANY, wxString());
    add_row(_L("Corner at start"), m_corner_start);
    m_corner_end = new wxCheckBox(parent, wxID_ANY, wxString());
    add_row(_L("Corner at end"), m_corner_end);

    add_spin(_L("Corner post"), &m_post, 10, 0, 100, 1);
    add_spin(_L("Corner taper"), &m_taper, 10, 0, 100, 1);
    add_spin(_L("Mouse ear radius"), &m_ear_r, 8, 0, 50, 1);
    add_spin(_L("Mouse ear height"), &m_ear_h, 0.2, 0, 5, 0.1);

    into->Add(form, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);

    auto sync = [this]() {
        enable_rows(m_style->GetSelection() == 0,
                    m_corner_start->GetValue() || m_corner_end->GetValue(),
                    {m_amplitude, m_wavelength, m_ramp},
                    {m_first_side, m_rx, m_ry, m_mouth, m_depth, m_pitch},
                    {m_post, m_taper, m_ear_r, m_ear_h});
    };
    auto notify = [this, changed, sync]() {
        sync();
        if (changed)
            changed();
    };
    const auto on_command = [notify](wxCommandEvent &) { notify(); };
    const auto on_spin    = [notify](wxSpinDoubleEvent &) { notify(); };

    m_style->Bind(wxEVT_CHOICE, on_command);
    m_first_side->Bind(wxEVT_CHOICE, on_command);
    m_corner_start->Bind(wxEVT_CHECKBOX, on_command);
    m_corner_end->Bind(wxEVT_CHECKBOX, on_command);
    for (wxSpinCtrlDouble *box : {m_base_h, m_top_h, m_amplitude, m_wavelength, m_ramp,
                                  m_rx, m_ry, m_mouth, m_depth, m_pitch,
                                  m_post, m_taper, m_ear_r, m_ear_h})
        box->Bind(wxEVT_SPINCTRLDOUBLE, on_spin);

    sync();
}

void DesignWallPatternCard::load(const CadFeature &f)
{
    const int style = std::clamp(f.wp_style, 0, 2);
    m_style->SetSelection(style);
    m_first_side->SetSelection(f.wp_first_side == 0 ? 0 : 1);
    m_corner_start->SetValue(f.wp_corner_start);
    m_corner_end->SetValue(f.wp_corner_end);
    m_base_h->SetValue(f.wp_base_h);
    m_top_h->SetValue(f.wp_top_h);
    m_amplitude->SetValue(f.wp_amplitude);
    m_wavelength->SetValue(f.wp_wavelength);
    m_ramp->SetValue(f.wp_ramp);
    m_rx->SetValue(f.wp_rx);
    m_ry->SetValue(f.wp_ry);
    m_mouth->SetValue(f.wp_mouth);
    m_depth->SetValue(f.wp_depth);
    m_pitch->SetValue(f.wp_pitch);
    m_post->SetValue(f.wp_post);
    m_taper->SetValue(f.wp_taper);
    m_ear_r->SetValue(f.wp_ear_r);
    m_ear_h->SetValue(f.wp_ear_h);

    enable_rows(style == 0, f.wp_corner_start || f.wp_corner_end,
                {m_amplitude, m_wavelength, m_ramp},
                {m_first_side, m_rx, m_ry, m_mouth, m_depth, m_pitch},
                {m_post, m_taper, m_ear_r, m_ear_h});
}

void DesignWallPatternCard::store(CadFeature &f) const
{
    f.wp_style        = m_style->GetSelection();
    f.wp_first_side   = m_first_side->GetSelection();
    f.wp_corner_start = m_corner_start->GetValue();
    f.wp_corner_end   = m_corner_end->GetValue();
    f.wp_base_h       = m_base_h->GetValue();
    f.wp_top_h       = m_top_h->GetValue();
    f.wp_amplitude    = m_amplitude->GetValue();
    f.wp_wavelength   = m_wavelength->GetValue();
    f.wp_ramp         = m_ramp->GetValue();
    f.wp_rx           = m_rx->GetValue();
    f.wp_ry           = m_ry->GetValue();
    f.wp_mouth        = m_mouth->GetValue();
    f.wp_depth        = m_depth->GetValue();
    f.wp_pitch        = m_pitch->GetValue();
    f.wp_post         = m_post->GetValue();
    f.wp_taper        = m_taper->GetValue();
    f.wp_ear_r        = m_ear_r->GetValue();
    f.wp_ear_h        = m_ear_h->GetValue();
}

void DesignWallPatternCard::set_face(int face)
{
    if (face >= 0)
        m_face->SetLabel(wxString::Format(_L("Face %d"), face));
    else
        m_face->SetLabel(_L("(pick a long face)"));
}

void DesignWallPatternCard::set_info(const wxString &values, const wxString &warnings)
{
    m_values->SetLabel(values);
    m_values->Wrap(260);
    m_warnings->SetLabel(warnings);
    m_warnings->Wrap(260);
    m_parent->Layout();
}

} // namespace GUI
} // namespace Slic3r
