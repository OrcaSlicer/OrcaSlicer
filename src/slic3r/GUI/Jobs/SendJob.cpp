#include "SendJob.hpp"
#include "slic3r/Utils/PrintRequest.hpp"
#include <nlohmann/json.hpp>
#include "bambu_networking.hpp"
#include "libslic3r/LifecycleEvents.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "libslic3r/MTUtils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/Utils/AgentResult.hpp"
#include "JobErrorText.hpp"
#include "slic3r/GUI/format.hpp"
#include <slic3r/GUI/Jobs/PrintJob.hpp>
#include <string>
#include "libslic3r/Utils.hpp"
#include <boost/log/trivial.hpp>
#include <cstdio>
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include <wx/event.h>
#include <functional>
#include <exception>
#include <boost/filesystem.hpp>

namespace fs = boost::filesystem;
using json = nlohmann::json;

namespace Slic3r {
namespace GUI {

static auto check_gcode_failed_str = _u8L("Abnormal print file data: please slice again.");
static auto printjob_cancel_str         = _u8L("Task canceled.");


static auto sending_over_lan_str   = _u8L("Sending print job over LAN");
static auto sending_over_cloud_str = _u8L("Sending print job through cloud service");

SendJob::SendJob(std::string dev_id)
: m_plater{wxGetApp().plater()},
    m_dev_id(dev_id)
{
    m_print_job_completed_id = m_plater->get_send_finished_event();
}

void SendJob::prepare()
{
    m_plater->get_print_job_data(&job_data);
    std::string temp_file = Slic3r::resources_dir() + "/check_access_code.txt";
    auto check_access_code_path = temp_file.c_str();
    BOOST_LOG_TRIVIAL(trace) << "sned_job: check_access_code_path = " << check_access_code_path;
    job_data._temp_path = fs::path(check_access_code_path);
}

wxString SendJob::get_http_error_msg(unsigned int status, std::string body)
{
    int code = 0;
    std::string error;
    std::string message;
    wxString result;
    if (status >= 400 && status < 500)
        try {
        json j = json::parse(body);
        if (j.contains("code")) {
            if (!j["code"].is_null())
                code = j["code"].get<int>();
        }
        if (j.contains("error")) {
            if (!j["error"].is_null())
                error = j["error"].get<std::string>();
        }
        if (j.contains("message")) {
            if (!j["message"].is_null())
                message = j["message"].get<std::string>();
        }
    }
    catch (...) {
        ;
    }
    else if (status == 503) {
        return _L("Service Unavailable");
    }
    else {
        wxString unkown_text = _L("Unknown Error.");
        unkown_text += wxString::Format("status=%u, body=%s", status, body);
        return unkown_text;
    }

    BOOST_LOG_TRIVIAL(error) << "http_error: status=" << status << ", code=" << code << ", error=" << error;

    result = wxString::Format("code=%u, error=%s", code, from_u8(error));
    return result;
}

inline std::string get_transform_string(int bytes)
{
	float ms = (float)bytes / 1024.0f / 1024.0f;
	float ks = (float)bytes / 1024.0f;
	char buffer[32];
	if (ms > 0)
		::sprintf(buffer, "%.1fM", ms);
	else if (ks > 0)
		::sprintf(buffer, "%.1fK", ks);
	else
		::sprintf(buffer, "%.1fK", ks);
	return buffer;
}

void SendJob::process(Ctl &ctl)
{
    PrintRequest request;
    std::string msg;
    int curr_percent = 10;
    NetworkAgent* agent = wxGetApp().getAgent();
    AppConfig* config = wxGetApp().app_config;
    AgentResult result = agent_result_from_code(-1);
    std::string http_body;

    if (this->connection_type == "lan") {
        msg = _u8L("Sending print job over LAN");
    }
    else {
        msg = _u8L("Sending print job through cloud service");
    }

    ctl.call_on_main_thread([this] { prepare(); }).wait();
    ctl.update_status(0, msg);

    // In check mode (InputIpAddressDialog / lan-mode send) verify the connection with a dummy
    // "verify_job" upload and fire the caller's success/fail callback; when not continuing, stop
    // here. Cloud sends skip this. Agents that upload over HTTP validate the credentials on the
    // real transfer, so the probe would only leave a stray file on the printer.
    if (m_is_check_mode && m_check_and_continue && !agent->requires_upload_check()) {
        // A real upload follows and this agent validates the access code on that transfer,
        // so skip the dummy probe and fall through to the real send. A check-only run
        // (InputIpAddressDialog) must still verify, so it goes through the probe below.
    } else if (m_is_check_mode) {
        PrintRequest check;
        check.action              = JobAction::ConnectionCheck;
        check.access.ip           = m_dev_ip;
        check.access.user         = agent->default_lan_username();
        check.access.password     = m_access_code;
        check.access.tls_files    = m_local_use_ssl_for_ftp;
        check.access.tls_messages = m_local_use_ssl;
        check.dev_id              = m_dev_id;
        check.job_name            = "verify_job";
        check.local_file          = job_data._temp_path.string();
        check.connection          = printer_connection(this->connection_type);

        const AgentResult verify_result = agent->start_send_gcode_to_sdcard(check, nullptr, nullptr, nullptr);
        if (!verify_result.ok()) {
            BOOST_LOG_TRIVIAL(error) << "send_job: access code / ip verification failed, result = " << verify_result.native_code;
            if (m_enter_ip_address_fun_fail) m_enter_ip_address_fun_fail(verify_result.native_code);
            m_job_finished = true;
            return;
        } else if (!m_check_and_continue) {
            if (m_enter_ip_address_fun_success) m_enter_ip_address_fun_success();
            m_job_finished = true;
            return;
        }
    }

    LifecycleEventContext start_ctx;
    start_ctx.name = m_project_name;
    start_ctx.device_id = m_dev_id;
    start_ctx.source = "send_job";
    fire_lifecycle_event(LifecycleEvent::SendJobStarted, start_ctx);
    m_lifecycle_started = true;

    int total_plate_num = m_plater->get_partplate_list().get_plate_count();

    PartPlate* plate = m_plater->get_partplate_list().get_plate(job_data.plate_idx);
    if (plate == nullptr) {
        if (job_data.plate_idx == PLATE_ALL_IDX) {
            //all plate
            for (int index = 0; index < total_plate_num; index++)
            {
                PartPlate* plate_n = m_plater->get_partplate_list().get_plate(index);
                if (plate_n && plate_n->is_valid_gcode_file())
                {
                    plate = plate_n;
                    break;
                }
            }
        }
        else {
            plate = m_plater->get_partplate_list().get_curr_plate();
        }
        if (plate == nullptr) {
            BOOST_LOG_TRIVIAL(error) << "can not find plate with valid gcode file when sending to print, plate_index="<< job_data.plate_idx;
            ctl.update_status(curr_percent, check_gcode_failed_str);
            return;
        }
    }

    /* check gcode is valid */
    if (!plate->is_valid_gcode_file()) {
        ctl.update_status(curr_percent, check_gcode_failed_str);
        return;
    }

    if (ctl.was_canceled()) {
        ctl.update_status(curr_percent, printjob_cancel_str);
        return;
    }

    std::string project_name = wxGetApp().plater()->get_project_name().ToUTF8().data();
    int curr_plate_idx = 0;
    if (job_data.plate_idx >= 0)
        curr_plate_idx = job_data.plate_idx + 1;
    else if (job_data.plate_idx == PLATE_CURRENT_IDX)
        curr_plate_idx = m_plater->get_partplate_list().get_curr_plate_index() + 1;

    request.dev_id            = m_dev_id;
    request.job_name          = m_project_name + ".gcode.3mf";
    request.target_folder     = m_ftp_folder;
    request.bambu.preset_name = wxGetApp().preset_bundle->prints.get_selected_preset_name();

    if (wxGetApp().plater()->using_exported_file())
        request.local_file = wxGetApp().plater()->get_3mf_filename();
    else
        request.local_file = job_data._3mf_path.string();


    request.config_file      = job_data._3mf_config_path.string();

    request.plate         = curr_plate_idx;
    request.action        = JobAction::Store;
    request.connection    = printer_connection(this->connection_type);
    request.bambu.use_ams = this->task_use_ams;

    // local print access
    request.access.ip           = m_dev_ip;
    request.access.user         = agent->default_lan_username();
    request.access.password     = m_access_code;
    request.access.tls_files    = m_local_use_ssl_for_ftp;
    request.access.tls_messages = m_local_use_ssl;
    std::string msg_text;

    const int StagePercentPoint[static_cast<int>(JobStage::Finished) + 1] = {
        20,  // PrintingStageCreate
        30,  // PrintingStageUpload
        99,  // PrintingStageWaiting
        99,  // PrintingStageRecord
        99,  // PrintingStageSending
        100, // PrintingStageFinished
        100  // PrintingStageFinished
    };

    // An Orca printer selected through the Cloud gets the file as a print job does: by way of OrcaCloud.
    DeviceManager* devices            = wxGetApp().getDeviceManager();
    MachineObject* printer            = devices ? devices->get_my_machine(m_dev_id) : nullptr;
    const bool     through_orca_cloud = printer && printer->effective_printer_agent_id() == ORCA_PRINTER_AGENT_ID && request.connection != PrinterConnection::Lan;

    auto update_fn = [this, &ctl, through_orca_cloud,
        &msg, &curr_percent, StagePercentPoint](const JobProgress& progress) {
                        const JobStage     stage = progress.stage;
                        const int          code  = progress.percent;
                        const std::string& info  = progress.message;
                        if (through_orca_cloud && stage != JobStage::Finished) {
                            if (stage == JobStage::Waiting)
                                msg = cloud_print_fetch_text(code);
                            else if (stage == JobStage::Upload && code > 0 && code <= 100)
                                // TRN: %1% is a percentage, from 1 to 100.
                                msg = format(_u8L("Sending the file through OrcaCloud: %1%%%"), code);
                            else
                                msg = _u8L("Sending the file through OrcaCloud");
                        }
                        else if (stage == JobStage::Create) {
                            if (this->connection_type == "lan") {
                                msg = _u8L("Sending G-code file over LAN");
                            } else {
                                msg = _u8L("Sending G-code file to SD card");
                            }
                        }
                        else if (stage == JobStage::Upload) {
                            if (code >= 0 && code <= 100 && !info.empty()) {
							    if (this->connection_type == "lan") {
                                    msg = _u8L("Sending G-code file over LAN");
							    }
							    else {
                                    msg = _u8L("Sending G-code file to SD card");
							    }
                                if (!info.empty()) {
                                    msg += format("(%s)", info);
                                }
                            }
                        }
						else if (stage == JobStage::Finished) {
                            msg = format(_u8L("Successfully sent. Close current page in %s s"), info);
						}
						else {
							if (this->connection_type == "lan") {
                                msg = _u8L("Sending G-code file over LAN");
							}
							else {
                                msg = _u8L("Sending G-code file over LAN");
							}
						}

                        // update current percnet
                        const int stage_index = static_cast<int>(stage);
                        if (stage_index >= 0 && stage_index <= static_cast<int>(JobStage::Finished)) {
                            curr_percent = StagePercentPoint[stage_index];
                            if ((stage == JobStage::Upload) &&
                                (code > 0 && code <= 100)) {
                                curr_percent = (StagePercentPoint[stage_index + 1] - StagePercentPoint[stage_index]) * code / 100 + StagePercentPoint[stage_index];
                            }
                        }

                        ctl.update_status(curr_percent, msg);
                    };

    auto cancel_fn = [&ctl]() {
            return ctl.was_canceled();
        };


    if (through_orca_cloud) {
        ctl.update_status(curr_percent, _u8L("Sending the file through OrcaCloud"));
        result = agent->start_send_gcode_to_sdcard(request, update_fn, cancel_fn, nullptr);
    } else if (request.connection != PrinterConnection::Lan) {
        if (request.access.ip.empty())
            request.bambu.comments = "no_ip";
        else if (this->cloud_print_only)
            request.bambu.comments = "low_version";
        else if (!this->has_sdcard)
            request.bambu.comments = "no_sdcard";
        else if (request.access.password.empty())
            request.bambu.comments = "no_password";

        if (!request.access.password.empty()
            && !request.access.ip.empty()
            && this->has_sdcard) {
            // try to send local with record
            BOOST_LOG_TRIVIAL(info) << "send_job: try to send gcode to printer";
            ctl.update_status(curr_percent, _u8L("Sending G-code file over LAN"));
            result = agent->start_send_gcode_to_sdcard(request, update_fn, cancel_fn, nullptr);
            if (result.native_code == BAMBU_NETWORK_ERR_FTP_UPLOAD_FAILED) {
                request.bambu.comments = "upload_failed";
            } else {
                request.bambu.comments = (boost::format("failed(%1%)") % result.native_code).str();
            }
            if (!result.ok()) {
                // try to send with cloud
                BOOST_LOG_TRIVIAL(info) << "send_job: try to send gcode file to printer";
                ctl.update_status(curr_percent, _u8L("Sending G-code file over LAN"));
            }
        } else {
            BOOST_LOG_TRIVIAL(info) << "send_job: try to send gcode file to printer";
            ctl.update_status(curr_percent, _u8L("Sending G-code file over LAN"));
        }
    } else {
          switch(this->sdcard_state) {
                case DevStorage::SdcardState::NO_SDCARD:
                    ctl.update_status(curr_percent, _u8L("Insert storage or free up space before sending to the printer."));
                    return;
                case DevStorage::SdcardState::HAS_SDCARD_ABNORMAL:
                    if(this->has_sdcard) {
                        // means the sdcard is abnormal but can be used option is enabled
                         ctl.update_status(curr_percent, _u8L("Sending G-code file over LAN, but the Storage in the printer is abnormal and print-issues may be caused by this."));
                         result = agent->start_send_gcode_to_sdcard(request, update_fn, cancel_fn, nullptr);
                        break;
                    }
                    ctl.update_status(curr_percent, _u8L("The Storage in the printer is abnormal. Please replace it with a normal Storage before sending to printer."));
                    return;
                case DevStorage::SdcardState::HAS_SDCARD_READONLY:
                    ctl.update_status(curr_percent, _u8L("The Storage in the printer is read-only. Please replace it with a normal Storage before sending to printer."));
                    return;
                case DevStorage::SdcardState::HAS_SDCARD_NORMAL:
                    ctl.update_status(curr_percent, _u8L("Sending G-code file over LAN"));
                    result = agent->start_send_gcode_to_sdcard(request, update_fn, cancel_fn, nullptr);       
                    break;
                default:
                    ctl.update_status(curr_percent, _u8L("Encountered an unknown error with the Storage status. Please try again."));
                    return;
            }
    }

    if (ctl.was_canceled()) {
        ctl.update_status(curr_percent, printjob_cancel_str);
        return;
    }

    if (!result.ok()) {
        curr_percent = -1;

        msg_text = job_error_text(result, JobTextKind::Send, through_orca_cloud);

        // Same as PrintJob: the panel reads only what update_print_error_info() stores, on the main thread.
        ctl.call_on_main_thread([this, &result, &msg_text] {
            if (result.cloud) {
                DeviceManager* devices = wxGetApp().getDeviceManager();
                msg_text = cloud_print_error_text(devices ? devices->get_my_machine(m_dev_id) : nullptr, *result.cloud).utf8_string();
                m_plater->update_print_error_info(0, msg_text, "");
            } else if (result.reported) {
                m_plater->update_print_error_info(result.reported->code, reported_error_text(*result.reported), result.reported->message);
            } else if (result.error != AgentError::Cancelled) {
                m_plater->update_print_error_info(result.native_code, msg_text, "");
            }
        }).wait();
        if (result.error != AgentError::Cancelled)
            ctl.show_error_info(msg_text, result.native_code, msg_text, "");
        BOOST_LOG_TRIVIAL(error) << "send_job: failed, result = " << result.native_code;

    }
    else {
        BOOST_LOG_TRIVIAL(error) << "send_job: send ok.";
        // The notice names the file as the printer stores it.
        wxCommandEvent* evt = new wxCommandEvent(m_print_job_completed_id);
        evt->SetString(from_u8(agent->stored_file_name(request)));
        wxQueueEvent(m_plater, evt);
        m_job_finished = true;
    }
}

void SendJob::on_success(std::function<void()> success)
{
	m_success_fun = success;
}

void SendJob::on_check_ip_address_fail(std::function<void(int)> func)
{
    m_enter_ip_address_fun_fail = func;
}

void SendJob::on_check_ip_address_success(std::function<void()> func)
{
    m_enter_ip_address_fun_success = func;
}


void SendJob::finalize(bool canceled, std::exception_ptr &eptr)
{
    try {
        if (eptr)
            std::rethrow_exception(eptr);
        eptr = nullptr;
    } catch (...) {
        eptr = std::current_exception();
    }

    if (m_lifecycle_started && !m_lifecycle_finished) {
        LifecycleEventContext finish_ctx;
        finish_ctx.name = m_project_name;
        finish_ctx.device_id = m_dev_id;
        finish_ctx.source = "send_job";
        finish_ctx.code = canceled ? LifecycleEvtCode::Warn :
            (eptr ? LifecycleEvtCode::Error : (m_job_finished ? LifecycleEvtCode::Ok : LifecycleEvtCode::Error));
        finish_ctx.msg = canceled ? "cancelled" : (eptr ? "exception" :
            (m_job_finished ? "" : "failed"));
        fire_lifecycle_event(LifecycleEvent::SendJobFinished, finish_ctx);
        m_lifecycle_finished = true;
    }

    if (canceled || eptr)
        return;
}

void SendJob::set_project_name(std::string name)
{
    m_project_name = name;
}

}} // namespace Slic3r::GUI
