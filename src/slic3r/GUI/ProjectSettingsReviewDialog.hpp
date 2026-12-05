#pragma once

#include "MsgDialog.hpp"

#include <wx/gdicmn.h>
#include <wx/window.h>

#include <string>

class Button;
class Label;
class wxTextCtrl;

namespace Slic3r {
class DynamicPrintConfig;
struct ProjectSettingsReview;

namespace GUI {
class Plater;

// Opening a project and importing its plates both warn here, before the
// settings read from file_name are used: printer and filament presets that no
// installed one backs, G-code changed from the installed presets (unless the
// person asked not to be warned again), both only when check_gcode is set, and
// invalid values. With can_cancel the G-code warning offers Cancel, and false
// means it was chosen; nothing is reported after that.
bool warn_about_project_settings(Plater& plater, const std::string& file_name, const DynamicPrintConfig& settings,
                                 bool check_gcode, bool can_cancel);

// Asks how to import plates whose saved print settings can't all be restored.
// ShowModal() returns wxID_YES to use the available settings, wxID_NO to import
// only the models, or wxID_CANCEL.
class ProjectSettingsReviewDialog : public MsgDialog
{
public:
    ProjectSettingsReviewDialog(wxWindow* parent, const ProjectSettingsReview& review);

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    void apply_sizes();

    Label*      m_summary{nullptr};
    Button*     m_toggle{nullptr};
    wxTextCtrl* m_details{nullptr};
};

} // namespace GUI
} // namespace Slic3r
