#include "PrintJob.hpp"
#include "slic3r/Utils/PrintRequest.hpp"
#include "IPrinterAgent.hpp"
#include "JobErrorText.hpp"
#include "slic3r/Utils/AgentResult.hpp"
#include "libslic3r/LifecycleEvents.hpp"
#include "libslic3r/Model.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/format.hpp"
#include "bambu_networking.hpp"

#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevUtil.h"

#include "slic3r/Utils/FileTransferUtils.hpp"
#include "slic3r/Utils/BBLNetworkPlugin.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "NetworkAgent.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include <optional>
#include <string>
#include "libslic3r/Utils.hpp"
#include <boost/log/trivial.hpp>
#include <functional>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <wx/string.h>
#include "slic3r/GUI/PartPlate.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <memory>
#include <exception>
#include "libslic3r/Format/bbs_3mf.hpp"
#include <algorithm>
#include <regex>
#include <tuple>
#include <boost/chrono/duration.hpp>
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include <wx/event.h>
#include <wx/app.h>
#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Jobs/SendJob.hpp"
#include <boost/filesystem.hpp>

namespace fs = boost::filesystem;
using json = nlohmann::json;

namespace Slic3r {
namespace GUI {

static auto check_gcode_failed_str      = _u8L("Abnormal print file data: please slice again.");
static auto     printjob_cancel_str         = _u8L("Task canceled.");



static auto sending_over_lan_str        = _u8L("Sending print job over LAN");
static auto sending_over_cloud_str      = _u8L("Sending print job through cloud service");

static wxString wait_sending_finish         = _L("Print task sending times out.");
//static wxString desc_wait_sending_finish    = _L("The printer timed out while receiving a print job. Please check if the network is functioning properly and send the print again.");
//static wxString desc_wait_sending_finish    = _L("The printer timed out while receiving a print job. Please check if the network is functioning properly.");

PrintJob::PrintJob(std::string dev_id)
: m_plater{wxGetApp().plater()},
    m_dev_id(dev_id),
    m_is_calibration_task(false)
{
    m_print_job_completed_id = m_plater->get_print_finished_event();
}

void PrintJob::prepare()
{
    if (job_data.is_from_plater)
        m_plater->get_print_job_data(&job_data);
    std::string temp_file = Slic3r::resources_dir() + "/check_access_code.txt";
    auto check_access_code_path = temp_file.c_str();
    BOOST_LOG_TRIVIAL(trace) << "sned_job: check_access_code_path = " << check_access_code_path;
    job_data._temp_path = fs::path(check_access_code_path);
}

void PrintJob::on_success(std::function<void()> success)
{
    m_success_fun = success;
}

std::string PrintJob::truncate_string(const std::string& str, size_t maxLength)
{
    if (str.length() <= maxLength)
    {
        return str;
    }

    wxString local_str = wxString::FromUTF8(str);
    wxString truncatedStr;

    for (auto i = 1; i < local_str.Length(); i++) {
        wxString tagStr = local_str.Mid(0, i);
        if (tagStr.ToUTF8().length() >= maxLength) {
            truncatedStr = local_str.Mid(0, i - 1);
            break;
        }
    }
    return truncatedStr.utf8_string();
}


wxString PrintJob::get_http_error_msg(unsigned int status, std::string body)
{
    try {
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
            BOOST_LOG_TRIVIAL(error) << "http_error: status=" << status << ", code=" << code << ", error=" << error;
            return unkown_text;
        }

        BOOST_LOG_TRIVIAL(error) << "http_error: status=" << status << ", code=" << code << ", error=" << error;

        result = wxString::Format("code=%u, error=%s", code, from_u8(error));
        return result;
    } catch(...) {
        ;
    }
    return wxEmptyString;
}

void PrintJob::process(Ctl &ctl)
{
    /* display info */
    std::string msg;
    int curr_percent = 10;
    NetworkAgent* m_agent = wxGetApp().getAgent();
    AppConfig* config = wxGetApp().app_config;

    if (this->connection_type == "lan") {
        msg = _u8L("Sending print job over LAN");
    }
    else {
        msg = _u8L("Sending print job through cloud service");
    }

    ctl.update_status(0, msg);
    ctl.call_on_main_thread([this] { prepare(); }).wait();

    AgentResult result = agent_result_from_code(-1);
    std::string http_body;

    const auto mark_lifecycle_started = [this]() {
        if (m_lifecycle_started)
            return;

        LifecycleEventContext start_ctx;
        start_ctx.name = m_project_name;
        start_ctx.device_id = m_dev_id;
        start_ctx.source = "print_job";
        fire_lifecycle_event(LifecycleEvent::PrintJobStarted, start_ctx);
        m_lifecycle_started = true;
    };

    int total_plate_num = plate_data.plate_count;
    if (!plate_data.is_valid) {
        total_plate_num =  m_plater->get_partplate_list().get_plate_count();
        PartPlate *plate = m_plater->get_partplate_list().get_plate(job_data.plate_idx);
        if (plate == nullptr) {
            plate = m_plater->get_partplate_list().get_curr_plate();
            if (plate == nullptr) return;
        }

        /* check gcode is valid */
        if (!plate->is_valid_gcode_file() && m_print_type == "from_normal") {
            ctl.update_status(curr_percent, check_gcode_failed_str);
            return;
        }

        if (ctl.was_canceled()) {
            ctl.update_status(curr_percent, printjob_cancel_str);
            return;
        }
    }

    const std::string transport_project_name = truncate_string(m_project_name, 100);
    int curr_plate_idx = 0;

    if (m_print_type == "from_normal") {
        if (plate_data.is_valid)
            curr_plate_idx = plate_data.cur_plate_index;
        if (job_data.plate_idx >= 0)
            curr_plate_idx = job_data.plate_idx + 1;
        else if (job_data.plate_idx == PLATE_CURRENT_IDX)
            curr_plate_idx = m_plater->get_partplate_list().get_curr_plate_index() + 1;
        else if (job_data.plate_idx == PLATE_ALL_IDX)
            curr_plate_idx = m_plater->get_partplate_list().get_curr_plate_index() + 1;
        else
            curr_plate_idx = m_plater->get_partplate_list().get_curr_plate_index() + 1;
    }
    else if(m_print_type == "from_sdcard_view") {
        curr_plate_idx = m_print_from_sdc_plate_idx;
    }

    PartPlate* curr_plate = m_plater->get_partplate_list().get_curr_plate();
    if (curr_plate) {
        this->task_bed_type = bed_type_to_gcode_string(plate_data.is_valid ? plate_data.bed_type : curr_plate->get_bed_type(true));
    }

    PrintRequest request;

    // local print access
    request.access.ip           = m_dev_ip;
    request.access.tls_files    = m_local_use_ssl_for_ftp;
    request.access.tls_messages = m_local_use_ssl;
    request.access.user         = m_agent->default_lan_username();
    request.access.password     = m_access_code;

    // check access code and ip address. Agents that upload over HTTP validate the
    // credentials on the real transfer, so the dummy "verify_job" upload would only
    // leave a stray file on the printer.
    if (this->connection_type == "lan" && m_print_type == "from_normal" && m_agent->requires_upload_check()) {
        bool emmc_ok = false;
        bool ftp_ok = false;
        if (could_emmc_print) {
            std::string devIP = m_dev_ip;
            std::string accessCode = m_access_code;
            std::string url = "bambu:///local/" + devIP + "?port=6000&user=" + "bblp" + "&passwd=" + accessCode;
            try {
                std::unique_ptr<FileTransferTunnel> tunnel = std::make_unique<FileTransferTunnel>(module(), url);
                emmc_ok = tunnel->sync_start_connect();
            } catch (const std::exception &e) {
                BOOST_LOG_TRIVIAL(warning) << "eMMC tunnel unavailable, falling back to FTP: " << e.what();
                emmc_ok = false;
            }
        }
        {
            PrintRequest check = request;
            check.action       = JobAction::ConnectionCheck;
            check.dev_id       = m_dev_id;
            check.job_name     = "verify_job";
            check.local_file   = job_data._temp_path.string();
            check.connection   = printer_connection(this->connection_type);

            result = m_agent->start_send_gcode_to_sdcard(check, nullptr, nullptr, nullptr);

            ftp_ok = result.ok();
        }
        if (!emmc_ok && !ftp_ok) {
            bool legacy_mode = BBLNetworkPlugin::instance().use_legacy_network();
            BOOST_LOG_TRIVIAL(error) << "LAN connection verification failed:"
                << " emmc_ok=" << emmc_ok
                << ", ftp_ok=" << ftp_ok
                << ", ftp_result=" << result.native_code
                << ", dev_ip=" << m_dev_ip
                << ", dev_id=" << m_dev_id
                << ", password_length=" << m_access_code.size()
                << ", legacy_mode=" << (legacy_mode ? "true" : "false");
            m_enter_ip_address_fun_fail();
            m_job_finished = true;
            return;
        }
    }

    request.dev_id               = m_dev_id;
    request.target_folder           = m_ftp_folder;
    request.local_file             = job_data._3mf_path.string();
    request.config_file      = job_data._3mf_config_path.string();
    request.plate          = curr_plate_idx;
    request.origin               = m_print_type == "from_sdcard_view" ? JobOrigin::PrinterStorage :
                                   m_is_calibration_task              ? JobOrigin::Calibration :
                                                                        JobOrigin::SlicedPlate;
    request.connection = printer_connection(this->connection_type);
    request.filaments  = this->task_filaments;

    JobOptions& options               = request.options.emplace();
    options.timelapse                 = this->task_record_timelapse;
    options.timelapse_internal        = this->task_timelapse_use_internal;
    options.external_change_assist    = this->task_ext_change_assist;
    options.bed_leveling              = this->auto_bed_leveling;
    options.flow_calibration          = this->auto_flow_cali;
    options.nozzle_offset_calibration = this->auto_offset_cali;
    options.pressure_advance_mode     = this->extruder_cali_manual_mode;

    request.bambu.bed_leveling   = this->task_bed_leveling;
    request.bambu.flow_cali      = this->task_flow_cali;
    request.bambu.vibration_cali = this->task_vibration_cali;
    request.bambu.layer_inspect  = this->task_layer_inspect;
    request.bambu.nozzle_mapping = this->task_nozzle_mapping;
    request.bambu.nozzles_info   = this->task_nozzles_info;
    request.bambu.use_ams        = this->task_use_ams;
    request.bambu.bed_type       = this->task_bed_type;
    // Allow disabling the eMMC print path via AppConfig. Plugin 02.03.00.62's
    // eMMC tunnel code hangs indefinitely at the upload phase with some
    // printers (e.g., Bambu H2D), so we default to disabled. Users with
    // working eMMC support can opt-in by setting disable_emmc_print = 0.
    bool disable_emmc = true;
    if (wxGetApp().app_config) {
        auto v = wxGetApp().app_config->get("disable_emmc_print");
        if (v == "0" || v == "false")
            disable_emmc = false;
    }
    request.bambu.try_emmc         = this->could_emmc_print && !disable_emmc;

    if (m_print_type == "from_sdcard_view") {
        request.stored_file = m_dst_path;
    }

    if (wxGetApp().model().model_info && wxGetApp().model().model_info.get()) {
        ModelInfo* model_info = wxGetApp().model().model_info.get();
        auto origin_profile_id = model_info->metadata_items.find(BBL_DESIGNER_PROFILE_ID_TAG);
        if (origin_profile_id != model_info->metadata_items.end()) {
            try {
                request.bambu.origin_profile_id    = std::stoi(origin_profile_id->second.c_str());
            }
            catch(...) {}
        }
        auto origin_model_id = model_info->metadata_items.find(BBL_DESIGNER_MODEL_ID_TAG);
        if (origin_model_id != model_info->metadata_items.end()) {
            try {
                request.bambu.origin_model_id = origin_model_id->second;
            }
            catch(...) {}
        }

        auto profile_name = model_info->metadata_items.find(BBL_DESIGNER_PROFILE_TITLE_TAG);
        if (profile_name != model_info->metadata_items.end()) {
            try {
                request.bambu.preset_name = profile_name->second;
            }
            catch (...) {}
        }

         if (m_print_type != "from_sdcard_view") {
            auto model_name = model_info->metadata_items.find(BBL_DESIGNER_MODEL_TITLE_TAG);
            if (model_name != model_info->metadata_items.end()) {
                try {
                    std::string mall_model_name = model_name->second;
                    std::replace(mall_model_name.begin(), mall_model_name.end(), ' ', '_');
                    const char *unusable_symbols = "<>[]:/\\|?*\" ";
                    for (const char *symbol = unusable_symbols; *symbol != '\0'; ++symbol) { std::replace(mall_model_name.begin(), mall_model_name.end(), *symbol, '_'); }

                    std::regex pattern("_+");
                    request.job_name = std::regex_replace(mall_model_name, pattern, "_");
                    request.job_name = truncate_string(request.job_name, 100);
                } catch (...) {}
            }
        }
    }

    request.bambu.stl_design_id = 0;
    if (!wxGetApp().model().stl_design_id.empty()) {

        auto country_code = wxGetApp().app_config->get_country_code();
        bool match_code = false;

        if (wxGetApp().model().stl_design_country == "DEV" && (country_code == "ENV_CN_DEV" || country_code == "NEW_ENV_DEV_HOST")) {
            match_code = true;
        }

        if (wxGetApp().model().stl_design_country == "QA" && (country_code == "ENV_CN_QA" || country_code == "NEW_ENV_QAT_HOST")) {
            match_code = true;
        }

        if (wxGetApp().model().stl_design_country == "CN_PRE" && (country_code == "ENV_CN_PRE" || country_code == "NEW_ENV_PRE_HOST")) {
            match_code = true;
        }

        if (wxGetApp().model().stl_design_country == "US_PRE" && country_code == "ENV_US_PRE") {
            match_code = true;
        }

        if (country_code == wxGetApp().model().stl_design_country) {
            match_code = true;
        }

        if (match_code) {
            int stl_design_id = 0;
            try {
                stl_design_id = std::stoi(wxGetApp().model().stl_design_id);
            }
            catch (const std::exception&) {
                stl_design_id = 0;
            }
            request.bambu.stl_design_id = stl_design_id;
        }
    }

    if (request.bambu.preset_name.empty() && m_print_type == "from_normal") { request.bambu.preset_name = wxString::Format("%s_plate_%d", transport_project_name, curr_plate_idx).ToStdString(); }
    if (request.job_name.empty()) {request.job_name = transport_project_name;}

    if (m_is_calibration_task) {
        request.job_name              = transport_project_name;
        request.bambu.origin_model_id = "";
    }

    wxString error_text;
    std::string msg_text;


    const int StagePercentPoint[static_cast<int>(JobStage::Finished) + 1] = {
        20,     // PrintingStageCreate
        30,     // PrintingStageUpload
        70,     // PrintingStageWaiting
        75,     // PrintingStageRecord
        97,     // PrintingStageSending
        100,    // PrintingStageFinished
        100     // PrintingStageFinished
    };

    bool is_try_lan_mode = false;
    bool is_try_lan_mode_failed = false;

    DeviceManager* dev = wxGetApp().getDeviceManager();
    MachineObject* obj = dev->get_selected_machine();
    const bool     through_orca_cloud = obj != nullptr && obj->printer_agent_id == ORCA_PRINTER_AGENT_ID && this->connection_type != "lan";

    // Shows an error the agent described itself. A calibration job's goes to the wizard that started it
    // rather than to the current tab.
    auto report_error = [this, &ctl](int code, std::string error_msg, std::string extra) {
        Plater* const plater             = m_plater;
        const bool    is_calibration     = m_is_calibration_task;
        const int     job_target_id      = m_calibration_job_target_id;
        ctl.call_on_main_thread([plater, is_calibration, job_target_id, code, error_msg, extra]() {
            if (wxTheApp == nullptr || wxGetApp().is_closing())
                return;
            Plater* const current_plater = wxGetApp().plater();
            if (current_plater == nullptr || current_plater != plater)
                return;
            if (is_calibration)
                current_plater->update_calibration_print_error_info(job_target_id, code, error_msg, extra);
            else
                current_plater->update_print_error_info(code, error_msg, extra);
        }).wait();
    };

    auto update_fn = [this, &ctl,
        through_orca_cloud,
        &is_try_lan_mode,
        &is_try_lan_mode_failed,
        &msg,
        &curr_percent,
        StagePercentPoint
    ](const JobProgress& progress) {
                        const JobStage     stage = progress.stage;
                        const int          code  = progress.percent;
                        const std::string& info  = progress.message;

                        if (stage == JobStage::Create && !is_try_lan_mode_failed) {
                            if (this->connection_type == "lan") {
                                msg = _u8L("Sending print job over LAN");
                            } else {
                                msg = _u8L("Sending print job through cloud service");
                            }
                        }
                        else if (stage == JobStage::Upload && !is_try_lan_mode_failed) {
                            if (code >= 0 && code <= 100 && !info.empty()) {
                                if (this->connection_type == "lan") {
                                    msg = _u8L("Sending print job over LAN");
                                } else {
                                    msg = _u8L("Sending print job through cloud service");
                                }
                                msg += format("(%s)", info);
                            }
                        }
                        else if (stage == JobStage::Waiting) {
                            if (this->connection_type == "lan") {
                                msg = _u8L("Sending print job over LAN");
                            } else if (through_orca_cloud) {
                                // The file is uploaded, and the printer fetches it from the Cloud.
                                msg = cloud_print_fetch_text(code);
                            } else {
                                msg = _u8L("Sending print job through cloud service");
                            }
                        }
                        else  if (stage == JobStage::Record && !is_try_lan_mode) {
                            msg = _u8L("Sending print configuration");
                        }
                        else if (stage == JobStage::Sending && !is_try_lan_mode) {
                            if (this->connection_type == "lan") {
                                msg = _u8L("Sending print job over LAN");
                            } else {
                                msg = _u8L("Sending print job through cloud service");
                            }
                        }
                        else if (stage == JobStage::WaitPrinter) {
                            msg = _u8L("Waiting for the printer connection...");
                        }
                        else if (stage == JobStage::Finished) {
                            if (info.empty()) {
                                // The agent only says the command was sent or accepted.
                                msg = _u8L("Successfully sent.");
                            } else {
                                msg = format(_u8L("Successfully sent. Will automatically jump to the device page in %ss"), info);
                                if (m_is_calibration_task || m_print_job_completed_id == wxGetApp().plater()->get_send_calibration_finished_event()) {
                                    msg = format(_u8L("Successfully sent. Will automatically jump to the next page in %ss"), info);
                                }
                            }
                            ctl.clear_percent();
                        } else {
                            if (this->connection_type == "lan") {
                                msg = _u8L("Sending print job over LAN");
                            } else {
                                msg = _u8L("Sending print job through cloud service");
                            }
                        }

                        // update current percnet
                        // The wait for the printer keeps the percent it had.
                        const int stage_index = static_cast<int>(stage);
                        if (stage_index >= 0 && stage_index <= static_cast<int>(JobStage::Finished) && stage != JobStage::WaitPrinter) {
                            curr_percent = StagePercentPoint[stage_index];
                            if ((stage == JobStage::Upload
                                || stage == JobStage::Record)
                                && (code > 0 && code <= 100)) {
                                curr_percent = (StagePercentPoint[stage_index + 1] - StagePercentPoint[stage_index]) * code / 100 + StagePercentPoint[stage_index];
                            }
                        }

                        ctl.update_status(curr_percent, msg);
                    };

    auto cancel_fn = [&ctl]() {
            return ctl.was_canceled();
        };


    auto wait_fn = [&ctl, &obj](int state, std::string job_info) {
            BOOST_LOG_TRIVIAL(info) << "print_job: get_job_info = " << job_info;

            if (!obj->is_support_wait_sending_finish) {
                return true;
            }

            std::string curr_job_id;
            json job_info_j;
            try {
                std::ignore = job_info_j.parse(job_info);
                if (job_info_j.contains("job_id")) {
                    curr_job_id = DevJsonValParser::get_longlong_val(job_info_j["job_id"]);
                }
                BOOST_LOG_TRIVIAL(trace) << "print_job: curr_obj_id=" << curr_job_id;

            } catch(...) {
                ;
            }

            if (obj) {
                int time_out = 0;
                while (time_out < PRINT_JOB_SENDING_TIMEOUT) {
                    BOOST_LOG_TRIVIAL(trace) << "print_job: obj job_id = " << obj->job_id_;
                    if (!obj->job_id_.empty() && obj->job_id_.compare(curr_job_id) == 0) {
                        BOOST_LOG_TRIVIAL(info) << "print_job: got job_id = " << obj->job_id_ << ", time_out=" << time_out;
                        return true;
                    }
                    if (obj->is_in_printing_status(obj->print_status)) {
                        BOOST_LOG_TRIVIAL(info) << "print_job: printer has enter printing status, s = " << obj->print_status;
                        return true;
                    }
                    // Break the wait-for-print-start loop on user cancel.
                    if (ctl.was_canceled()) {
                        BOOST_LOG_TRIVIAL(info) << "print_job: user cancel the job " << obj->job_id_;
                        return true;
                    }
                    time_out++;
                    boost::this_thread::sleep_for(boost::chrono::milliseconds(1000));
                }
                //this->update_status(curr_percent, _L("Print task sending times out."));
                //m_plater->update_print_error_info(BAMBU_NETWORK_ERR_TIMEOUT, wait_sending_finish.ToStdString(), desc_wait_sending_finish.ToStdString());
                BOOST_LOG_TRIVIAL(info) << "print_job: timeout, cancel the job" << obj->job_id_;
                /* handle tiemout */
                //obj->command_task_cancel(curr_job_id);
                //return false;
                return true;
            }
            BOOST_LOG_TRIVIAL(info) << "print_job: obj is null";
            return true;
    };

    if (m_print_type == "from_sdcard_view") {
        BOOST_LOG_TRIVIAL(info) << "print_job: try to send with cloud, model is sdcard view";
        ctl.update_status(curr_percent, _u8L("Sending print job through cloud service"));
        mark_lifecycle_started();
        result = m_agent->start_sdcard_print(request, update_fn, cancel_fn);
    } else if (request.connection != PrinterConnection::Lan) {
        if (request.access.ip.empty())
            request.bambu.comments = "no_ip";
        else if (this->cloud_print_only)
            request.bambu.comments = "low_version";
        else if (!this->has_sdcard)
            request.bambu.comments = "no_sdcard";
        else if (request.access.password.empty())
            request.bambu.comments = "no_password";


        //use ftp only
        if (!wxGetApp().app_config->get("lan_mode_only").empty() && wxGetApp().app_config->get("lan_mode_only") == "1") {

            if (request.access.password.empty() || request.access.ip.empty()) {
                error_text = wxString::Format(_L("Access code:%s IP address:%s"), request.access.password, request.access.ip);
                result = agent_result_from_code(BAMBU_NETWORK_ERR_FTP_UPLOAD_FAILED);
            }
            else {
                BOOST_LOG_TRIVIAL(info) << "print_job: use ftp send print only";
                ctl.update_status(curr_percent, _u8L("Sending print job over LAN"));
                is_try_lan_mode = true;
                mark_lifecycle_started();
                result = m_agent->start_local_print_with_record(request, update_fn, cancel_fn, wait_fn);
                if (!result.ok()) {
                    error_text = wxString::Format(_L("Access code:%s IP address:%s"), request.access.password, request.access.ip);
                    // try to send with cloud
                    BOOST_LOG_TRIVIAL(warning) << "print_job: use ftp send print failed";
                }
            }
        }
        else {
            if (!this->cloud_print_only
                && !request.access.password.empty()
                && !request.access.ip.empty()
                && this->has_sdcard) {
                // try to send local with record
                BOOST_LOG_TRIVIAL(info) << "print_job: try to start local print with record";
                ctl.update_status(curr_percent, _u8L("Sending print job over LAN"));
                mark_lifecycle_started();
                result = m_agent->start_local_print_with_record(request, update_fn, cancel_fn, wait_fn);
                if (result.ok()) {
                    request.bambu.comments = "";
                }
                else if (result.native_code == BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED) {
                    request.bambu.comments = "upload_failed";
                }
                else {
                    request.bambu.comments = (boost::format("failed(%1%)") % result.native_code).str();
                }
                if (!result.ok()) {
                    is_try_lan_mode_failed = true;
                    // try to send with cloud
                    BOOST_LOG_TRIVIAL(warning) << "print_job: try to send with cloud";
                    ctl.update_status(curr_percent, _u8L("Sending print job through cloud service"));
                    // Started was already emitted before the local attempt.
                    result = m_agent->start_print(request, update_fn, cancel_fn, wait_fn);
                }
            }
            else {
                BOOST_LOG_TRIVIAL(info) << "print_job: send with cloud";
                ctl.update_status(curr_percent, _u8L("Sending print job through cloud service"));
                mark_lifecycle_started();
                result = m_agent->start_print(request, update_fn, cancel_fn, wait_fn);
            }
        }
    } else {
        if (this->could_emmc_print) {
            ctl.update_status(curr_percent, _u8L("Sending print job over LAN"));
            mark_lifecycle_started();
            result = m_agent->start_local_print(request, update_fn, cancel_fn);
        } else {
            switch(this->sdcard_state) {
                case DevStorage::SdcardState::NO_SDCARD:
                    ctl.update_status(curr_percent, _u8L("A Storage needs to be inserted before printing via LAN."));
                    return;
                case DevStorage::SdcardState::HAS_SDCARD_ABNORMAL:
                    if(this->has_sdcard) {
                        // means the storage is abnormal but can be used option is enabled
                        ctl.update_status(curr_percent, _u8L("Sending print job over LAN, but the Storage in the printer is abnormal and print-issues may be caused by this."));
                        mark_lifecycle_started();
                        result = m_agent->start_local_print(request, update_fn, cancel_fn);
                        break;
                    }
                    ctl.update_status(curr_percent, _u8L("The Storage in the printer is abnormal. Please replace it with a normal Storage before sending print job to printer."));
                    return;
                case DevStorage::SdcardState::HAS_SDCARD_READONLY:
                    ctl.update_status(curr_percent, _u8L("The Storage in the printer is read-only. Please replace it with a normal Storage before sending print job to printer."));
                    return;
                case DevStorage::SdcardState::HAS_SDCARD_NORMAL:
                    ctl.update_status(curr_percent, _u8L("Sending print job over LAN"));
                    mark_lifecycle_started();
                    result = m_agent->start_local_print(request, update_fn, cancel_fn);
                    break;
                default:
                    ctl.update_status(curr_percent, _u8L("Encountered an unknown error with the Storage status. Please try again."));
                    return;
            }
        }
    }

    if (!result.ok()) {
        curr_percent = -1;

        const JobTextKind kind = m_print_type == "from_sdcard_view" ? JobTextKind::PrintStored : JobTextKind::Print;
        msg_text = job_error_text(result, kind, through_orca_cloud);
        if (result.error == AgentError::Cancelled)
            ctl.update_status(0, msg_text);

        // The panel shows its own fields, which only update_print_error_info() fills, and it walks its
        // pages, so they are filled on the main thread.
        if (result.cloud) {
            // The catalogue texts are GUI state, too. The panel formats its code field as a signed int,
            // so the full unsigned code lives in the text.
            ctl.call_on_main_thread([this, obj, &msg_text, &refusal = *result.cloud] {
                msg_text = cloud_print_error_text(obj, refusal).utf8_string();
                m_plater->update_print_error_info(0, msg_text, "");
            }).wait();
        } else if (result.reported) {
            report_error(result.reported->code, reported_error_text(*result.reported), result.reported->message);
        } else if (result.error != AgentError::Cancelled) {
            ctl.call_on_main_thread([this, code = result.native_code, msg_text] { m_plater->update_print_error_info(code, msg_text, ""); }).wait();
        }
        if (result.error != AgentError::Cancelled)
            ctl.show_error_info(msg_text, result.native_code, msg_text, "");

        BOOST_LOG_TRIVIAL(error) << "print_job: failed, result = " << result.native_code;
    } else {
        // wait for printer mqtt ready the same job id

        BOOST_LOG_TRIVIAL(error) << "print_job: send ok.";
        wxCommandEvent* evt = new wxCommandEvent(m_print_job_completed_id);
        if (!m_completed_evt_data.empty())
            evt->SetString(m_completed_evt_data);
        else
            evt->SetString(m_dev_id);
        if (m_is_calibration_task)
            evt->SetInt(m_calibration_job_target_id);
        wxQueueEvent(m_plater, evt);
        m_job_finished = true;
        m_lifecycle_success = true;
    }
}

void PrintJob::finalize(bool canceled, std::exception_ptr &eptr) {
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
        finish_ctx.source = "print_job";
        finish_ctx.code = canceled ? LifecycleEvtCode::Warn :
            (eptr || !m_lifecycle_success ? LifecycleEvtCode::Error : LifecycleEvtCode::Ok);
        finish_ctx.msg = canceled ? "cancelled" : (eptr ? "exception" :
            (m_lifecycle_success ? "" : "failed"));
        fire_lifecycle_event(LifecycleEvent::PrintJobFinished, finish_ctx);
        m_lifecycle_finished = true;
    }

    if (canceled || eptr)
        return;
}

void PrintJob::set_project_name(std::string name)
{
    m_project_name = name;
}

void PrintJob::set_dst_name(std::string path)
{
    m_dst_path = path;
}


void PrintJob::on_check_ip_address_fail(std::function<void()> func)
{
    m_enter_ip_address_fun_fail = func;
}

void PrintJob::on_check_ip_address_success(std::function<void()> func)
{
    m_enter_ip_address_fun_success = func;
}

// void PrintJob::connect_to_local_mqtt()
// {
//     this->update_status(0, wxEmptyString);
// }

void PrintJob::set_calibration_task(bool is_calibration)
{
    m_is_calibration_task = is_calibration;
}

}} // namespace Slic3r::GUI
