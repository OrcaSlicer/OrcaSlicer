#include "PrinterOps.hpp"

#include "Outcome.hpp"
#include "PlateOps.hpp"

#include "slic3r/GUI/DeviceCore/DevBed.h"
#include "slic3r/GUI/DeviceCore/DevConfig.h"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevFan.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceCore/DevHMS.h"
#include "slic3r/GUI/DeviceCore/DevLamp.h"
#include "slic3r/GUI/DeviceCore/DevPrintOptions.h"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevSyncCompat.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/Event.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/PrintHost.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <libslic3r/CommonDefs.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <wx/app.h>
#include <wx/busycursor.h>
#include <wx/string.h>
#include <wx/thread.h>

namespace Slic3r { namespace GUI { namespace Ops {

namespace {

Refusal no_print_host()
{
    return {RefusalKind::Precondition, "no_print_host",
            L("This printer has no print host. Set one in the printer's connection settings.")};
}

Refusal not_sliced(bool all)
{
    if (all)
        return {RefusalKind::Precondition, "not_sliced",
                L("Not every plate is sliced and ready to print. Slice all plates first.")};
    return {RefusalKind::Precondition, "not_sliced", L("The plate is not sliced and ready to print. Slice it first.")};
}

// The edited printer preset's print_host address, which the print host routes and the host test need.
std::string print_host_address(const DynamicPrintConfig& config)
{
    const auto* host = config.option<ConfigOptionString>("print_host");
    return host != nullptr ? host->value : std::string();
}

} // namespace

Outcome<PrintRoute> print_route(bool send, bool all, const std::vector<MainFrame::PrintSelectType>& offered, bool has_print_host)
{
    const auto has = [&](MainFrame::PrintSelectType action) { return std::find(offered.begin(), offered.end(), action) != offered.end(); };
    // A printer on the Bambu network or with printer agents is offered Send; one through a print host is not.
    const bool network = has(MainFrame::eSendToPrinter);
    PrintRoute route;
    if (send) {
        if (all) {
            if (!has(MainFrame::eSendToPrinterAll))
                return Refusal{RefusalKind::Precondition, "all_plates_not_offered",
                               L("For this printer the Print button offers no action on all plates. Name one plate.")};
            route = {PrintDialog::Storage, MainFrame::eSendToPrinterAll};
        } else if (network)
            route = {PrintDialog::Storage, MainFrame::eSendToPrinter};
        else
            route = {PrintDialog::HostUpload, std::nullopt};
    } else if (all) {
        if (!has(MainFrame::ePrintAll))
            return Refusal{RefusalKind::Precondition, "all_plates_not_offered",
                           L("For this printer the Print button offers no action on all plates. Name one plate.")};
        route = {network ? PrintDialog::Print : PrintDialog::HostUpload, MainFrame::ePrintAll};
    } else if (has(MainFrame::ePrintPlate))
        route = {network ? PrintDialog::Print : PrintDialog::HostUpload, MainFrame::ePrintPlate};
    else
        // Another vendor's printer: the button's Print is the host's upload.
        route = {PrintDialog::HostUpload, MainFrame::eSendGcode};
    if (route.dialog == PrintDialog::HostUpload && !has_print_host)
        return no_print_host();
    return route;
}

Outcome<Done> open_print_dialog(const OpenPrintDialogArgs& args)
{
    assert(wxThread::IsMain());
    MainFrame&                  frame  = *wxGetApp().mainframe;
    Plater&                     plater = *wxGetApp().plater();
    const std::string           host   = print_host_address(wxGetApp().preset_bundle->printers.get_edited_preset().config);
    const Outcome<PrintRoute>   route  = print_route(args.send, args.all, frame.available_print_actions(), !host.empty());
    if (!route)
        return route.refusal();
    // With printer agents, the Print and Send dialogs block a printer whose model does not match the printer preset
    // behind a modal; a call is refused instead.
    if (route.value().dialog != PrintDialog::HostUpload)
        if (MachineObject* printer = connected_printer(); printer != nullptr && plater.print_to_blocked(*printer)) {
            if (plater.print_gate_for(*printer) == PrintGate::Waiting)
                // TRN Shown in the Print and Send dialogs while the connected printer has not reported its model yet. %1% is the printer's name.
                return Refusal{RefusalKind::Precondition, "printer_model_pending", L("Waiting for %1% to report its model."),
                               {printer->get_dev_name()}};
            return Refusal{RefusalKind::Precondition, "printer_model_mismatch",
                           // TRN Shown in the Print and Send dialogs. %1% is the printer's name.
                           L("%1% does not report a model that matches the current printer preset, so it cannot be printed to."),
                           {printer->get_dev_name()}};
        }

    const int previous = plater.get_partplate_list().get_curr_plate_index();
    if (args.plate)
        if (const Outcome<Done> selected = select_plate({*args.plate}); !selected)
            return selected.refusal();
    const std::optional<MainFrame::PrintSelectType> action = route.value().action;
    if (action) {
        // What the button's click does before it opens anything: the slicing result applied, then its rule asked.
        plater.apply_background_progress();
        if (!frame.print_action_enabled(*action)) {
            if (args.plate && *args.plate != previous)
                plater.select_plate(previous);
            return not_sliced(args.all);
        }
    }

    // The button's own call. Print plate and Print all go through the plater's handler of the button's event, which
    // opens the Print dialog or the host's upload as the printer has it.
    if (action == MainFrame::ePrintPlate || action == MainFrame::ePrintAll) {
        SimpleEvent event(action == MainFrame::ePrintAll ? EVT_GLTOOLBAR_PRINT_ALL : EVT_GLTOOLBAR_PRINT_PLATE);
        plater.GetEventHandler()->ProcessEvent(event);
    } else if (route.value().dialog == PrintDialog::Storage)
        plater.send_to_printer(args.all);
    else
        plater.send_gcode_legacy();
    return Done{};
}

std::optional<Refusal> host_test_refusal(const PrintHost* host, const std::string& address)
{
    // The connection dialog fills in a cloud host's own address, so an empty one is no print host for any kind.
    if (host == nullptr || address.empty())
        return no_print_host();
    if (!host->can_test())
        return Refusal{RefusalKind::Precondition, "host_cannot_be_tested",
                       L("This printer's kind of print host has no connection test.")};
    return std::nullopt;
}

Outcome<HostTested> test_print_host()
{
    assert(wxThread::IsMain());
    // A copy, as the connection dialog tests its own: nothing the host reads or keeps reaches the preset.
    DynamicPrintConfig               config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const std::unique_ptr<PrintHost> host(PrintHost::get_print_host(&config));
    if (std::optional<Refusal> refusal = host_test_refusal(host.get(), print_host_address(config)))
        return *refusal;
    wxString message;
    bool     ok = false;
    {
        // The test blocks the UI, as the Test button's does.
        wxBusyCursor wait;
        ok = host->test(message);
    }
    return HostTested{ok, into_u8(ok ? host->get_test_ok_msg() : host->get_test_failed_msg(message))};
}

MachineObject* connected_printer()
{
    assert(wxThread::IsMain());
    DeviceManager* devices = wxGetApp().getDeviceManager();
    return devices != nullptr ? devices->get_selected_machine() : nullptr;
}

std::optional<Refusal> job_command_refusal(MachineObject* printer, JobCommand command)
{
    if (printer == nullptr)
        return Refusal{RefusalKind::Precondition, "no_printer_connected",
                       L("No printer is connected. Connect one on the Device tab.")};
    // The state the Device tab's buttons are enabled in, each with its own sentence.
    switch (command) {
    case JobCommand::Pause:
        if (!printer->can_pause())
            return Refusal{RefusalKind::Precondition, "printer_state", L("The printer's state is %1%, in which its print cannot be paused."),
                           {printer->print_status}};
        break;
    case JobCommand::Resume:
        if (!printer->can_resume())
            return Refusal{RefusalKind::Precondition, "printer_state", L("The printer's state is %1%, in which no print is paused to resume."),
                           {printer->print_status}};
        if (printer->resume_only_at_printer())
            return Refusal{RefusalKind::Precondition, "resume_at_printer",
                           L("To ensure your safety, certain processing tasks (such as laser) can only be resumed on printer.")};
        break;
    case JobCommand::Stop:
        if (!printer->can_abort())
            return Refusal{RefusalKind::Precondition, "printer_state", L("The printer's state is %1%, in which no print runs to stop."),
                           {printer->print_status}};
        break;
    }
    return std::nullopt;
}

Refusal job_command_failure(int published)
{
    if (published == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED || published == ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE)
        return Refusal{RefusalKind::Failed, "command_not_supported", L("The printer does not support this command.")};
    return Refusal{RefusalKind::Failed, "not_sent", L("The command was not sent to the printer (error %1%)."), {std::to_string(published)}};
}

Outcome<JobCommandSent> send_job_command(MachineObject* printer, JobCommand command)
{
    if (std::optional<Refusal> refusal = job_command_refusal(printer, command))
        return *refusal;
    JobCommandSent sent{printer->get_dev_name(), printer->print_status};
    const int published = command == JobCommand::Pause  ? printer->command_task_pause() :
                          command == JobCommand::Resume ? printer->command_task_resume() :
                                                          printer->command_task_abort();
    if (published != 0)
        return job_command_failure(published);
    return sent;
}

std::string printer_model_name(const MachineObject& printer, const PresetBundle* bundle)
{
    // As MachineObject::get_printer_type_display_str() names it, without its translated "Unknown". An empty
    // printer_type is unknown, not a match for a vendor model whose model_id is also empty.
    std::string name = DevPrinterConfigUtil::get_printer_display_name(printer.printer_type);
    if (name.empty() && bundle != nullptr && !printer.printer_type.empty())
        for (const auto& [vendor_id, vendor] : bundle->vendors)
            for (const auto& model : vendor.models)
                if (model.model_id == printer.printer_type)
                    name = model.name;
    if (name.empty() && printer.printer_type == "orcasonar")
        name = "OrcaSonar Printer";
    return name;
}

namespace {

std::optional<int> int_id(const std::string& id)
{
    try {
        return std::stoi(id);
    } catch (...) {
        return std::nullopt;
    }
}

SlotStatus slot_status(int ams_id, int slot_id, const DevAmsTray& tray)
{
    return {ams_id, slot_id, tray.is_empty, tray.m_fila_type, tray.color, tray.rfid_state};
}

// A fan's speed as the fan panel shows it: in tenths of full speed, as a percentage.
int fan_percent(int speed) { return int(std::round(speed / 25.5f)) * 10; }

} // namespace

std::optional<PrinterStatus> printer_status(MachineObject* printer)
{
    if (printer == nullptr)
        return std::nullopt;
    PrinterStatus status;
    status.name = printer->get_dev_name();
    // The app's preset bundle, which a unit test, with no app of OrcaSlicer's, has none of.
    const GUI_App* app       = dynamic_cast<const GUI_App*>(wxTheApp);
    status.model             = printer_model_name(*printer, app != nullptr ? app->preset_bundle : nullptr);
    status.printer_type      = printer->printer_type;
    status.online            = printer->is_online();
    status.state             = printer->print_status;
    status.stage_code        = printer->stage_list_info.empty() ? 255 : printer->stage_curr;
    status.stage             = status.stage_code;
    status.percent           = printer->mc_print_percent;
    if (printer->mc_left_time >= 0)
        status.remaining_seconds = printer->mc_left_time;
    status.layer             = printer->curr_layer;
    status.total_layers      = printer->total_layers;
    status.file              = printer->subtask_name;
    status.error_code        = printer->print_error;
    // The Device tab's temperature fields: a nozzle per extruder, the bed, and the chamber's current temperature where
    // the tab shows it (shows_chamber_temp) and its target where the printer lets it be set, blank otherwise.
    if (const DevExtderSystem* extruders = printer->GetExtderSystem())
        for (int id = 0; id < extruders->GetTotalExtderCount(); ++id)
            status.nozzles.push_back({float(extruders->GetNozzleTempCurrent(id)), float(extruders->GetNozzleTempTarget(id))});
    if (DevBed* bed = printer->GetBed())
        status.bed = {bed->GetBedTemp(), bed->GetBedTempTarget()};
    if (printer->shows_chamber_temp())
        status.chamber.current = printer->chamber_temp;
    if (const DevConfig* config = printer->GetConfig(); config != nullptr && config->SupportChamberEdit())
        status.chamber.target = printer->chamber_temp_target;

    status.print_type = printer->print_type;
    if (const DevExtderSystem* extruders = printer->GetExtderSystem()) {
        status.current_tool = extruders->GetCurrentExtderId();
        for (const DevExtder& tool : extruders->GetExtruders()) {
            ToolStatus t;
            t.id          = tool.GetExtId();
            t.temperature = {float(extruders->GetNozzleTempCurrent(t.id)), float(extruders->GetNozzleTempTarget(t.id))};
            if (tool.GetNozzleDiameter() > 0.f)
                t.nozzle_diameter = tool.GetNozzleDiameter();
            if (const auto type = NozzleTypeEumnToStr.find(tool.GetNozzleType());
                tool.GetNozzleType() != NozzleType::ntUndefine && type != NozzleTypeEumnToStr.end())
                t.nozzle_type = type->second;
            t.filament = tool.HasFilamentInExt();
            // A slot of 0xFF is none, whatever unit its high byte names.
            const DevAmsSlotInfo& now = tool.GetSlotNow();
            const auto ams = int_id(now.ams_id), slot = int_id(now.slot_id);
            if (ams && slot && *slot != 0xFF)
                t.slot = std::make_pair(*ams, *slot);
            status.tools.push_back(std::move(t));
        }
    }
    if (const auto fila = printer->GetFilaSystem()) {
        for (const auto& [id, unit] : fila->GetAmsList()) {
            const auto unit_id = int_id(id);
            if (!unit_id || unit == nullptr)
                continue;
            UnitStatus u;
            u.id    = *unit_id;
            u.tools.assign(unit->GetBindedExtruderSet().begin(), unit->GetBindedExtruderSet().end());
            std::map<int, const DevAmsTray*> trays;
            for (const auto& [tray_id, tray] : unit->GetTrays())
                if (const auto slot = int_id(tray_id); slot && tray != nullptr)
                    trays[*slot] = tray;
            for (const auto& [slot, tray] : trays)
                u.slots.push_back(slot_status(u.id, slot, *tray));
            if (unit->GetHumidityPercent() >= 0)
                u.humidity_percent = unit->GetHumidityPercent();
            if (unit->GetCurrentTemperature() != INVALID_AMS_TEMPERATURE)
                u.temperature = unit->GetCurrentTemperature();
            if (const auto dry = unit->GetDryStatus())
                u.dry_status = int(*dry);
            u.dry_minutes_left = unit->GetLeftDryTime();
            status.units.push_back(std::move(u));
        }
    }
    for (const DevAmsTray& holder : printer->vt_slot)
        if (const auto id = int_id(holder.id))
            status.spool_holders.push_back(slot_status(*id, 0, holder));
    if (DevFan* fan = printer->GetFan()) {
        status.part_fan    = fan_percent(fan->GetCoolingFanSpeed());
        status.aux_fan     = fan_percent(fan->GetBigFan1Speed());
        status.chamber_fan = fan_percent(fan->GetBigFan2Speed());
    }
    if (const DevLamp* lamp = printer->GetLamp())
        status.light = lamp->IsChamberLightOn();
    status.speed_level   = int(printer->GetPrintingSpeedLevel());
    status.speed_percent = printer->printing_speed_mag;
    status.homed_axes    = printer->m_homed_axes;
    status.home_state    = printer->m_home_state;
    if (const DevHMS* hms = printer->GetHMS())
        for (const DevHMSItem& item : hms->GetHMSItems())
            status.hms.push_back(item.get_long_error_code());
    for (const auto& [name, module] : printer->module_vers)
        status.firmware.emplace_back(name, module.sw_ver);
    if (const DevStorage* storage = printer->GetStorage())
        status.storage = storage->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL;
    status.timelapse = printer->camera_timelapse;
    return status;
}

}}} // namespace Slic3r::GUI::Ops
