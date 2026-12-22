#include "CalibrationBuiltins.hpp"

#include "CalibrationInterface.hpp"
#include "CalibrationRegistry.hpp"
#include "GUI_App.hpp"

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/calib.hpp"

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <wx/dialog.h>
#include <wx/weakref.h>

namespace Slic3r { namespace GUI {

BuiltinCalibration::BuiltinCalibration(std::string id, std::initializer_list<CalibMode> modes, bool requires_plater)
    : m_id(std::move(id)), m_modes(modes), m_requires_plater(requires_plater)
{}

std::string_view BuiltinCalibration::provider() const { return kBuiltinCalibrationProvider; }

bool BuiltinCalibration::supports_mode(CalibMode mode) const
{
    return std::find(m_modes.begin(), m_modes.end(), mode) != m_modes.end();
}

Calib_Params BuiltinCalibration::default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden) const
{
    return calib_default_params(mode, printer, bowden);
}

CalibParamsError BuiltinCalibration::check(const Calib_Params& params, const DynamicPrintConfig& printer) const
{
    return check_calib_params(params, printer);
}

bool BuiltinCalibration::open_ui(wxWindow* parent, Plater* plater, const CalibrationEntryHandle& entry,
                                 wxWeakRef<wxDialog>* cached_dialog) const
{
    if (entry == nullptr || (m_requires_plater && plater == nullptr))
        return false;

    const bool cache_dialog = entry->lifetime == CalibrationSessionLifetime::Cached && cached_dialog != nullptr;
    wxDialog*  dialog       = cache_dialog ? cached_dialog->get() : nullptr;
    if (dialog && (dialog->IsBeingDeleted() || wxGetApp().IsScheduledForDestruction(dialog))) {
        *cached_dialog = nullptr;
        dialog = nullptr;
    }
    if (dialog && dialog->IsModal())
        return false;
    if (dialog == nullptr) {
        dialog = create_dialog(parent, plater, entry);
        if (dialog == nullptr)
            return false;
        if (cache_dialog)
            *cached_dialog = dialog;
    }

    wxWeakRef<wxDialog> alive(dialog);
    dialog->ShowModal();
    if (!cache_dialog)
        if (wxDialog* remaining = alive.get(); remaining && !remaining->IsBeingDeleted() &&
                                               !wxGetApp().IsScheduledForDestruction(remaining))
            remaining->Destroy();
    return true;
}

}} // namespace Slic3r::GUI
