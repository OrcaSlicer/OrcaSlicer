#include "DesignWallPattern.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <utility>

#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/arrstr.h>
#include <wx/string.h>

#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/WallPattern.hpp"
#include "slic3r/GUI/I18N.hpp"

namespace Slic3r {
namespace GUI {

DesignWallPatternCard::DesignWallPatternCard(wxWindow           *parent,
                                             wxSizer           *into,
                                             const SpinFactory &spin,
                                             std::function<void()> changed)
    : m_parent(parent)
{
    // What the pattern comes to, and what of it is untested: above the rows, where it is seen without scrolling.
    m_summary = new wxStaticText(m_parent, wxID_ANY, _L("Click a long face of the wall."));
    m_warnings = new wxStaticText(m_parent, wxID_ANY, wxString());
    m_warnings->SetForegroundColour(wxColour(230, 140, 20));
    into->Add(m_summary, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    into->Add(m_warnings, 0, wxLEFT | wxRIGHT | wxTOP, 12);

    auto *form = new wxFlexGridSizer(2, 6, 8);
    form->AddGrowableCol(1, 1);
    into->Add(form, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);

    // One row: the caption on the left, the control (or the control with its "auto" tick) taking the rest.
    auto add_row = [&](const wxString &caption, wxWindow *control) {
        Row row;
        row.text = caption;
        row.caption = new wxStaticText(m_parent, wxID_ANY, caption);
        row.control = control;
        form->Add(row.caption, 0, wxALIGN_CENTER_VERTICAL);
        form->Add(control, 1, wxEXPAND);
        return row;
    };
    auto add_spin = [&](const wxString &caption, double value, double min, double max, double step,
                        const char *field, wxCheckBox **auto_slot) {
        Row row;
        row.text = caption;
        row.caption = new wxStaticText(m_parent, wxID_ANY, caption);
        row.spin = spin(m_parent, value, min, max, step);
        row.field = field;
        // The factory returns the framed spin box; its frame is what goes into the cell, next to the tick.
        auto *cell = new wxBoxSizer(wxHORIZONTAL);
        cell->Add(row.spin->GetParent(), 1, wxEXPAND);
        if (auto_slot != nullptr) {
            row.autobox = new wxCheckBox(m_parent, wxID_ANY, _L("auto"));
            row.autobox->SetValue(true);
            *auto_slot = row.autobox;
            cell->Add(row.autobox, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 6);
        }
        form->Add(row.caption, 0, wxALIGN_CENTER_VERTICAL);
        form->Add(cell, 1, wxEXPAND);
        return row;
    };

    const wxString look_names[] = {_L("Sine"), _L("Sine with flat bands"), _L("Omega"), _L("Omega with flat bands")};
    m_look_choice = new wxChoice(m_parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, 4, look_names);
    m_look_choice->SetSelection(3);
    add_row(_L("Style"), m_look_choice);

    const wxString soft_names[] = {_L("Standard (L3)"), _L("Softer (R1)")};
    m_softness = new wxChoice(m_parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, 2, soft_names);
    m_softness->SetSelection(0);
    m_softness_row = add_row(_L("Softness"), m_softness);

    wxCheckBox *auto_box = nullptr;
    m_base_h     = add_spin(_L("Base band"), 3, 0, 6, 0.5, "wp_base_h", nullptr);
    m_top_h      = add_spin(_L("Top band"), 3, 0, 6, 0.5, "wp_top_h", nullptr);
    m_amplitude  = add_spin(_L("Amplitude"), 0, 0, 50, 0.1, "wp_amplitude", &auto_box);
    m_wavelength = add_spin(_L("Wavelength"), 0, 0, 200, 1, "wp_wavelength", &auto_box);

    m_corner_start = new wxCheckBox(m_parent, wxID_ANY, wxString());
    add_row(_L("Corner at start"), m_corner_start);
    m_corner_end = new wxCheckBox(m_parent, wxID_ANY, wxString());
    add_row(_L("Corner at end"), m_corner_end);
    m_post = add_spin(_L("From corners"), 10, 0, 100, 1, "wp_post", nullptr);
    m_post.spin->SetToolTip(_L("Straight length from each inner corner before the pattern starts, in mm"));
    m_advanced = new wxCheckBox(m_parent, wxID_ANY, wxString());
    m_advanced->SetValue(false);
    add_row(_L("Advanced"), m_advanced);

    m_ramp = add_spin(_L("Band ramp"), 3, 0.5, 50, 0.5, "wp_ramp", nullptr);

    const wxString side_names[] = {_L("Picked face (outer at corners)"), _L("Opposite face")};
    m_first_side = new wxChoice(m_parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, 2, side_names);
    m_first_side->SetSelection(0);
    m_first_side_row = add_row(_L("First void opens"), m_first_side);

    m_rx    = add_spin(_L("Void radius X"), 0, 0, 50, 0.1, "wp_rx", &auto_box);
    m_ry    = add_spin(_L("Void radius Y"), 0, 0, 50, 0.1, "wp_ry", &auto_box);
    m_mouth = add_spin(_L("Mouth width"), 0, 0, 20, 0.1, "wp_mouth", &auto_box);
    m_depth = add_spin(_L("Void depth"), 0, 0, 200, 0.1, "wp_depth", &auto_box);
    m_pitch = add_spin(_L("Void pitch"), 0, 0, 200, 0.1, "wp_pitch", &auto_box);
    m_taper = add_spin(_L("Corner taper"), 10, 0, 100, 1, "wp_taper", nullptr);
    m_ear_r = add_spin(_L("Mouse ear radius"), 8, 0, 50, 1, "wp_ear_r", nullptr);
    m_ear_h = add_spin(_L("Mouse ear height"), 0.2, 0, 5, 0.1, "wp_ear_h", nullptr);

    const auto on_command = [this, changed](wxCommandEvent &) {
        refresh_rows();
        if (changed)
            changed();
    };
    const auto on_spin    = [this, changed](wxSpinDoubleEvent &) {
        refresh_rows();
        if (changed)
            changed();
    };
    const auto on_advanced = [this](wxCommandEvent &) { refresh_rows(); };

    m_look_choice->Bind(wxEVT_CHOICE, on_command);
    m_softness->Bind(wxEVT_CHOICE, on_command);
    m_first_side->Bind(wxEVT_CHOICE, on_command);
    m_corner_start->Bind(wxEVT_CHECKBOX, on_command);
    m_corner_end->Bind(wxEVT_CHECKBOX, on_command);
    m_advanced->Bind(wxEVT_CHECKBOX, on_advanced);
    for (wxCheckBox *box : {m_amplitude.autobox, m_wavelength.autobox,
                            m_rx.autobox, m_ry.autobox, m_mouth.autobox, m_depth.autobox, m_pitch.autobox})
        box->Bind(wxEVT_CHECKBOX, on_command);
    for (const Row *row : {&m_base_h, &m_top_h, &m_amplitude, &m_wavelength, &m_ramp,
                           &m_rx, &m_ry, &m_mouth, &m_depth, &m_pitch,
                           &m_post, &m_taper, &m_ear_r, &m_ear_h})
        row->spin->Bind(wxEVT_SPINCTRLDOUBLE, on_spin);

    refresh_rows();
}

void DesignWallPatternCard::load(const CadFeature &f)
{
    const WallLook look = wall_look(f);
    m_look_choice->SetSelection((int)look);
    m_softness->SetSelection(f.wp_style == 2 ? 1 : 0);
    m_first_side->SetSelection(f.wp_first_side == 0 ? 0 : 1);
    m_corner_start->SetValue(f.wp_corner_start);
    m_corner_end->SetValue(f.wp_corner_end);
    m_corner_start->Enable(true);
    m_corner_end->Enable(true);
    m_found_start = m_found_end = false;
    m_advanced->SetValue(false);

    // A plain look keeps the bands at their defaults, so switching to a banded one starts from a sane shape.
    const bool banded = (int)look % 2 == 1;
    const double base = banded ? f.wp_base_h : 3;
    const double top  = banded ? f.wp_top_h : 3;

    const auto apply = [&](Row &row, double value) {
        row.bound = f.expr.count(row.field) != 0;
        row.caption->SetLabel(row.bound ? row.text + " (fx)" : row.text);
        if (row.autobox != nullptr)
            row.autobox->SetValue(value == 0 && !row.bound);
        row.spin->SetValue(value);
    };

    m_base_h.spin->SetRange(0, std::max(6.0, base));
    m_top_h.spin->SetRange(0, std::max(6.0, top));
    apply(m_base_h, base);
    apply(m_top_h, top);

    apply(m_amplitude, f.wp_amplitude);
    apply(m_wavelength, f.wp_wavelength);
    apply(m_ramp, f.wp_ramp);
    apply(m_rx, f.wp_rx);
    apply(m_ry, f.wp_ry);
    apply(m_mouth, f.wp_mouth);
    apply(m_depth, f.wp_depth);
    apply(m_pitch, f.wp_pitch);
    apply(m_post, f.wp_post);
    apply(m_taper, f.wp_taper);
    apply(m_ear_r, f.wp_ear_r);
    apply(m_ear_h, f.wp_ear_h);

    refresh_rows();
}

void DesignWallPatternCard::store(CadFeature &f) const
{
    f.wp_first_side   = m_first_side->GetSelection();
    f.wp_corner_start = m_found_start ? m_asked_start : m_corner_start->GetValue();
    f.wp_corner_end   = m_found_end ? m_asked_end : m_corner_end->GetValue();
    f.wp_base_h       = m_base_h.spin->GetValue();
    f.wp_top_h        = m_top_h.spin->GetValue();
    const auto auto_value = [](const Row &row) { return row.autobox->GetValue() ? 0.0 : row.spin->GetValue(); };
    f.wp_amplitude    = auto_value(m_amplitude);
    f.wp_wavelength   = auto_value(m_wavelength);
    f.wp_rx           = auto_value(m_rx);
    f.wp_ry           = auto_value(m_ry);
    f.wp_mouth        = auto_value(m_mouth);
    f.wp_depth        = auto_value(m_depth);
    f.wp_pitch        = auto_value(m_pitch);
    f.wp_ramp         = m_ramp.spin->GetValue();
    f.wp_post         = m_post.spin->GetValue();
    f.wp_taper        = m_taper.spin->GetValue();
    f.wp_ear_r        = m_ear_r.spin->GetValue();
    f.wp_ear_h        = m_ear_h.spin->GetValue();
    // Last: it sets wp_style and clears the bands of a plain look, keeping what the spins say for a banded one.
    set_wall_look(f, static_cast<WallLook>(look()), m_softness->GetSelection() == 1);
    // Bands the user spun down to 0 stay 0 (the feature then reads as the plain look).
    if (look() % 2 == 1) {
        f.wp_base_h = m_base_h.spin->GetValue();
        f.wp_top_h  = m_top_h.spin->GetValue();
    }
}

void DesignWallPatternCard::refresh_bindings(const CadFeature &f)
{
    const std::pair<Row *, double> rows[] = {
        {&m_base_h, f.wp_base_h}, {&m_top_h, f.wp_top_h}, {&m_amplitude, f.wp_amplitude}, {&m_wavelength, f.wp_wavelength},
        {&m_ramp, f.wp_ramp},     {&m_rx, f.wp_rx},       {&m_ry, f.wp_ry},               {&m_mouth, f.wp_mouth},
        {&m_depth, f.wp_depth},   {&m_pitch, f.wp_pitch}, {&m_post, f.wp_post},           {&m_taper, f.wp_taper},
        {&m_ear_r, f.wp_ear_r},   {&m_ear_h, f.wp_ear_h}};
    for (const auto &[row, value] : rows) {
        const bool bound = f.expr.count(row->field) != 0;
        if (!bound && !row->bound)
            continue; // untouched by expressions: keeps what the user has in it
        row->bound = bound;
        row->caption->SetLabel(bound ? row->text + " (fx)" : row->text);
        if (row->autobox != nullptr)
            row->autobox->SetValue(!bound && value == 0);
        row->spin->SetValue(value);
    }
    refresh_rows();
}

void DesignWallPatternCard::refresh_rows()
{
    const bool sine    = look() < 2;
    const bool banded  = look() % 2 == 1;
    const bool corners = m_corner_start->GetValue() || m_corner_end->GetValue();
    const bool adv     = m_advanced->GetValue();

    show_row(m_softness_row, !sine);
    show_row(m_base_h, banded);
    show_row(m_top_h, banded);
    show_row(m_amplitude, sine);
    show_row(m_wavelength, sine);
    show_row(m_ramp, adv && sine && banded);
    show_row(m_first_side_row, adv && !sine);
    show_row(m_rx, adv && !sine);
    show_row(m_ry, adv && !sine);
    show_row(m_mouth, adv && !sine);
    show_row(m_depth, adv && !sine);
    show_row(m_pitch, adv && !sine);
    show_row(m_post, corners);
    show_row(m_taper, adv && corners);
    show_row(m_ear_r, adv && corners);
    show_row(m_ear_h, adv && corners);

    for (const Row *row : {&m_base_h, &m_top_h, &m_amplitude, &m_wavelength, &m_ramp,
                           &m_rx, &m_ry, &m_mouth, &m_depth, &m_pitch,
                           &m_post, &m_taper, &m_ear_r, &m_ear_h})
        enable_row(*row);

    m_parent->Layout();
    // The cards sit in a scrolled panel: its range follows the rows that show.
    if (wxWindow *scroller = m_parent->GetParent()) {
        scroller->Layout();
        scroller->FitInside();
    }
}

int DesignWallPatternCard::look() const
{
    return m_look_choice->GetSelection();
}

void DesignWallPatternCard::set_found(bool start, bool end)
{
    const auto one = [](wxCheckBox *box, bool found, bool &was_found, bool &asked) {
        if (found == was_found)
            return;
        if (found)
            asked = box->GetValue();
        box->SetValue(found || asked);
        box->Enable(!found);
        was_found = found;
    };
    one(m_corner_start, start, m_found_start, m_asked_start);
    one(m_corner_end, end, m_found_end, m_asked_end);
    refresh_rows();
}

void DesignWallPatternCard::set_computed(const WallPattern::Values &v)
{
    struct Field
    {
        Row                        *row;
        double WallPattern::Values::* value;
    };
    const Field fields[] = {
        {&m_amplitude,  &WallPattern::Values::amplitude},
        {&m_wavelength, &WallPattern::Values::wavelength},
        {&m_rx,         &WallPattern::Values::rx},
        {&m_ry,         &WallPattern::Values::ry},
        {&m_mouth,      &WallPattern::Values::mouth},
        {&m_depth,      &WallPattern::Values::depth},
        {&m_pitch,      &WallPattern::Values::pitch},
    };
    for (const Field &field : fields) {
        Row &row = *field.row;
        if (row.autobox != nullptr && row.autobox->GetValue() && !row.bound)
            row.spin->SetValue(v.*(field.value));
    }
}

void DesignWallPatternCard::set_info(const wxString &summary, const wxString &warnings)
{
    // Broken by hand: wxStaticText::Wrap() does not take effect here, and one long line widens the whole panel.
    const auto wrapped = [](const wxString &text) {
        wxString out;
        size_t   line = 0;
        for (const wxString &word : wxSplit(text, ' ', '\0')) {
            const size_t first = word.find('\n');
            const size_t head  = first == wxString::npos ? word.length() : first;
            if (line > 0 && line + 1 + head > 52) {
                out += "\n";
                line = 0;
            } else if (!out.empty()) {
                out += " ";
                ++line;
            }
            out += word;
            line = first == wxString::npos ? line + word.length() : word.length() - word.rfind('\n') - 1;
        }
        return out;
    };
    m_summary->SetLabel(wrapped(summary));
    m_warnings->SetLabel(wrapped(warnings));
    m_warnings->Show(!warnings.empty());
    m_parent->Layout();
}

void DesignWallPatternCard::show_row(const Row &row, bool shown) const
{
    row.caption->Show(shown);
    if (row.spin != nullptr)
        row.spin->GetParent()->Show(shown);
    else
        row.control->Show(shown);
    if (row.autobox != nullptr)
        row.autobox->Show(shown);
}

void DesignWallPatternCard::enable_row(const Row &row) const
{
    row.spin->Enable(!row.bound && !(row.autobox != nullptr && row.autobox->GetValue()));
    if (row.autobox != nullptr)
        row.autobox->Enable(!row.bound);
}

} // namespace GUI
} // namespace Slic3r
