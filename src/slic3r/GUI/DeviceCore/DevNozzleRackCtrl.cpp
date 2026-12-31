#include "DevNozzleRack.h"
#include "DevExtruderSystem.h"

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <string>
#include <wx/string.h>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <wx/thread.h>
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/Utils/OPCPCommands.hpp"

namespace Slic3r
{

namespace {
const char* rack_position_name(DevNozzleRack::RackPos position)
{
    switch (position) {
    case DevNozzleRack::RACK_POS_CENTRE: return "center";
    case DevNozzleRack::RACK_POS_A_TOP: return "a_top";
    case DevNozzleRack::RACK_POS_B_TOP: return "b_top";
    default: return nullptr;
    }
}
} // namespace

bool DevNozzleRack::CanControl() const
{
    MachineObject* owner = m_nozzle_system ? m_nozzle_system->GetOwner() : nullptr;
    return m_is_supported && owner != nullptr && owner->is_support_nozzle_rack_control && !PrimaryRackId().empty();
}

std::string DevNozzleRack::PrimaryRackId() const
{
    if (!m_primary_opcp_rack_id.empty())
        return m_primary_opcp_rack_id;
    return m_topology_racks.empty() ? std::string() : m_topology_racks.begin()->first;
}

void DevNozzleRack::CtrlRackPosMove(RackPos new_pos) const
{
    if (!CanControl())
        return;
    const char* position = rack_position_name(new_pos);
    if (position == nullptr)
        return;
    if (!CheckRackMoveWarningDlg())
        return;
    const std::string rack_id = PrimaryRackId();
    MachineObject* owner = m_nozzle_system->GetOwner();
    owner->publish_json(OPCP::print::nozzle_rack_move(MachineObject::m_sequence_id++, rack_id, position));
}

void DevNozzleRack::CtrlRackPosGoHome() const
{
    CtrlRackPosMove(RACK_POS_CENTRE);
}

bool DevNozzleRack::CheckRackMoveWarningDlg() const
{
    if (wxThread::IsMain())
    {
        static bool s_show_move_warning = true;
        if (s_show_move_warning)
        {
            Slic3r::GUI::MessageDialog dlg(nullptr, _L("The toolhead and hotend rack may move. Please keep your hands away from the chamber."),
                _L("Warning"), wxICON_WARNING | wxOK);
            dlg.show_dsa_button();
            if (dlg.ShowModal() != wxID_OK)
            {
                s_show_move_warning = !dlg.get_checkbox_state();
                return false;
            }

            s_show_move_warning = !dlg.get_checkbox_state();
        }
    }

    return true;
}

void DevNozzleRack::CtrlRackConfirmNozzle(int rack_nozzle_id) const
{
    if (!CanControl())
        return;
    const std::string rack_id = PrimaryRackId();
    m_nozzle_system->GetOwner()->publish_json(
        OPCP::print::nozzle_rack_confirm(MachineObject::m_sequence_id++, rack_id, rack_nozzle_id));
}

void DevNozzleRack::CtrlRackConfirmAll() const
{
    if (!CanControl())
        return;
    const std::string rack_id = PrimaryRackId();
    m_nozzle_system->GetOwner()->publish_json(
        OPCP::print::nozzle_rack_confirm(MachineObject::m_sequence_id++, rack_id));
}

void DevNozzleRack::CrtlRackReadNozzle(int rack_nozzle_id) const
{
    if (!CanControl())
        return;
    const std::string rack_id = PrimaryRackId();
    m_nozzle_system->GetOwner()->publish_json(
        OPCP::print::nozzle_rack_read(MachineObject::m_sequence_id++, rack_id, rack_nozzle_id));
}


bool DevNozzleRack::CtrlCanReadAll() const
{
    if (!CanControl())
        return false;

    //is in print
    if (m_nozzle_system->GetOwner()->is_in_printing())
    {
        return false;
    }

    if (m_nozzle_system->GetOwner()->is_in_upgrading()) {
        return false;
    }

    //if have nozzle
    bool has_nozzle_on_rack = false;
    for (const auto &nozzle_pair : m_rack_nozzles)
    {
        if (!nozzle_pair.second.IsEmpty())
        {
            has_nozzle_on_rack = true;
            break;
        }
    }

    bool has_nozzle_on_ext = false;
    if (m_nozzle_system->ContainsExtNozzle(MAIN_EXTRUDER_ID)) {
        has_nozzle_on_ext = true;
    }

    if (!has_nozzle_on_rack && !has_nozzle_on_ext) {
        return false;
    }

    //if is in loading
    if (m_nozzle_system->GetOwner()->ams_status_main == AMS_STATUS_MAIN_FILAMENT_CHANGE)
    {
        return false;
    }

    auto ext = m_nozzle_system->GetOwner()->GetExtderSystem();
    if (ext && ext->IsBusyLoading()) return false;

    if (GetReadingCount() > 0)
    {
        return false;
    }

    return m_status == RACK_STATUS_IDLE;
}

void DevNozzleRack::CtrlRackReadAll(bool gui_check) const
{
    if (!CanControl())
        return;
    if (gui_check && wxThread::IsMain())
    {
#if 0
        if (!HasUnknownNozzles()) {
            Slic3r::GUI::MessageDialog dlg(nullptr, _L("Hotend information may be inaccurate. "
                "Would you like to re-read the hotend? (Hotend information may change during power-off)."),
                _L("Warning"), wxICON_WARNING | wxOK | wxYES);
            dlg.SetButtonLabel(wxID_OK, _L("I confirm all"));
            dlg.SetButtonLabel(wxID_YES, _L("Re-read all"));

            int rtn = dlg.ShowModal();
            if (rtn == wxID_OK) {
                CtrlRackConfirmAll();
            } else if (rtn == wxID_YES) {
                if (CheckRackMoveWarningDlg()) {
                    CtrlRackReadAll(false);
                }
            }

            return;
        }
#endif

        if (CheckRackMoveWarningDlg()) {
            CtrlRackReadAll(false);
        }

        return;
    }

    const std::string rack_id = PrimaryRackId();
    m_nozzle_system->GetOwner()->publish_json(
        OPCP::print::nozzle_rack_read(MachineObject::m_sequence_id++, rack_id));
}

};