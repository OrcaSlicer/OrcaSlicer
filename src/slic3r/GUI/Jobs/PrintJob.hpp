#ifndef PrintJOB_HPP
#define PrintJOB_HPP

#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <wx/string.h>
#include <exception>
#include "libslic3r/PrintConfig.hpp"
#include "Job.hpp"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include "slic3r/GUI/DeviceManager.hpp"

namespace Slic3r {
class DeviceManager;
class IPrinterAgent;
class MachineObject;
struct PrintParams;
struct PrinterTransportContext;

namespace GUI {

class Plater;

// Text for a refused Orca Cloud print job: what the Cloud's code word `name` means to the user, the
// catalogue message with the full eight-digit OPCP code, or the HTTP status when neither is known. A
// payload with neither a code nor a status is not a refusal and gets the generic send text.
wxString cloud_print_error_text(const MachineObject* obj, uint32_t code, unsigned http_status, const std::string& name = {});

// Message from the separate legacy Cloud-only catalogue for a numeric Cloud code, or
// nullopt when the code is not a legacy Cloud code in that catalogue. This catalogue
// is kept apart from the current OPCP device-condition catalogue.
std::optional<std::string> legacy_cloud_error_message(uint32_t code);

#define PRINT_JOB_SENDING_TIMEOUT   25

class PrintPrepareData
{
public:
    bool            is_from_plater = true;
    int             plate_idx;
    boost::filesystem::path _3mf_path;
    boost::filesystem::path _3mf_config_path;
    boost::filesystem::path _temp_path;
    PrintPrepareData() {
        plate_idx = 0;
    }
};

class PlateListData
{
public:
    bool is_valid = false;
    int plate_count = 0;
    int cur_plate_index = 0;
    BedType bed_type = BedType::btDefault;
};

class PrintJob : public Job
{
    std::function<void()> m_success_fun{nullptr};
    std::string         m_dev_id;
    bool                m_job_finished{ false };
    bool                m_lifecycle_started{ false };
    bool                m_lifecycle_finished{ false };
    bool                m_lifecycle_success{ false };
    int                 m_print_job_completed_id = 0;
    wxString            m_completed_evt_data;
    int                 m_calibration_job_target_id = 0;
    std::function<void()> m_enter_ip_address_fun_fail{ nullptr };
    std::function<void()> m_enter_ip_address_fun_success{ nullptr };
    Plater *m_plater;
    std::optional<PrintTargetSnapshot> m_print_target;
    bool                m_print_target_valid{ false };
    bool                m_target_changed{ false };
    std::function<void()> m_target_changed_fun;

public:
    PrintPrepareData job_data;
    PlateListData    plate_data;

    void prepare();
    PrintJob(std::string dev_id = "");
    // Captures the GUI-thread print target and derives internal_print_enabled from it.
    void set_print_target(PrintTargetSnapshot target);
    void on_target_changed(std::function<void()> callback) { m_target_changed_fun = std::move(callback); }
    const std::optional<PrintTargetSnapshot>& print_target() const { return m_print_target; }

    std::string m_project_name;
    std::string m_dev_ip;
    std::string m_ftp_folder;
    std::string m_access_code;
    std::string task_bed_type;
    std::string task_nozzle_mapping;
    std::string task_ams_mapping;
    std::string task_ams_mapping2;
    std::string task_ams_mapping_info;
    std::string task_nozzles_info;
    std::string connection_type;
    std::string m_print_type;
    std::string m_dst_path;

    bool m_is_calibration_task = false;

    int         m_print_from_sdc_plate_idx = 0;

    bool        m_local_use_ssl { true };
    bool        m_local_use_ssl_for_ftp { true };
    bool        task_bed_leveling;
    bool        task_flow_cali;
    bool        task_vibration_cali;
    bool        task_record_timelapse;
    bool        task_timelapse_use_internal { false };
    bool        task_layer_inspect;
    bool        cloud_print_only { false };
    bool        has_sdcard { false };
    bool        internal_print_enabled { false };
    // The internal-storage upload probe, prepared on the GUI thread; the worker invokes it once.
    std::function<bool()> m_internal_upload_probe;
    bool        task_use_ams { true };

    DevStorage::SdcardState sdcard_state = DevStorage::SdcardState::NO_SDCARD;        
    bool        task_ext_change_assist { false };

    int         auto_bed_leveling{0};
    int         auto_flow_cali{0};
    int         auto_offset_cali{0};
    int         extruder_cali_manual_mode{-1};

    void set_print_config(std::string bed_type, bool bed_leveling, bool flow_cali, bool vabration_cali, bool record_timelapse, bool layer_inspect, bool ext_change_assist,
        int auto_bed_levelingt,
        int auto_flow_calit,
        int auto_offset_calit,
        int extruder_cali_manual_modet = -1)
    {
        task_bed_type       = bed_type;
        task_bed_leveling   = bed_leveling;
        task_flow_cali      = flow_cali;
        task_vibration_cali = vabration_cali;
        task_record_timelapse = record_timelapse;
        task_layer_inspect    = layer_inspect;
        task_ext_change_assist = ext_change_assist;

        auto_bed_leveling = auto_bed_levelingt;
        auto_flow_cali = auto_flow_calit;
        auto_offset_cali = auto_offset_calit;
        extruder_cali_manual_mode = extruder_cali_manual_modet;

    }

    int  status_range() const
    {
        return 100;
    }

    bool is_finished() { return m_job_finished;  }
    void set_print_job_finished_event(int event_id, wxString evt_data = wxEmptyString) {
        m_print_job_completed_id = event_id;
        m_completed_evt_data = evt_data;
    }
    void on_success(std::function<void()> success);
    void process(Ctl &ctl) override;
    void finalize(bool canceled, std::exception_ptr &e) override;
    void set_project_name(std::string name);
    void set_dst_name(std::string path);
    void on_check_ip_address_fail(std::function<void()> func);
    void on_check_ip_address_success(std::function<void()> func);
    // void connect_to_local_mqtt();
    wxString get_http_error_msg(unsigned int status, std::string body);
    std::string truncate_string(const std::string& str, size_t maxLength);
    void set_calibration_task(bool is_calibration);
    void set_calibration_job_target_id(int job_target_id) { m_calibration_job_target_id = job_target_id; }

};

// GUI thread only: validate the selected device, live owning agent and connection generation.
bool print_job_target_is_current(const PrintTargetSnapshot& target, DeviceManager* devices);
bool print_job_target_matches(const PrintTargetSnapshot& target, const MachineObject* selected,
                              const std::shared_ptr<IPrinterAgent>& live_agent);

// Value-initializes print parameters and applies the owning agent's internal-storage setting:
// verification uploads pass false; the real job passes the captured decision.
PrintParams make_print_job_print_params(const IPrinterAgent& agent, bool internal_print_enabled) noexcept;

// Builds the immutable internal-storage upload probe snapshot on the GUI thread from a job's device
// and transport fields without network I/O. Only a normal LAN print with internal-storage printing
// enabled whose agent requires an upload check probes; calibration and dialog producers share it.
std::function<bool()> prepare_print_job_internal_upload_probe(
    const PrinterTransportContext& context, const std::string& dev_id, const std::string& dev_ip,
    const std::string& connection_type, const std::string& print_type, bool internal_print_enabled);

// Invokes the prepared probe at most once.
bool consume_internal_upload_probe(std::function<bool()>& probe);

// Returns whether the LAN upload pre-flight passed for the alternate-path probe result and FTP
// upload result, calling the optional failure callback only when both paths failed.
bool finish_lan_upload_preflight(bool alternate_ok, int ftp_result, const std::function<void()>& on_fail);

// What the print and send jobs tell the user when a file did not reach the printer for a cause they can
// act on (ORCA_NETWORK_ERR_UPLOAD_*, ORCA_NETWORK_ERR_CLOUD_FETCH_*); empty for any other result.
std::string upload_refusal_message(int result);

// What the print and send jobs show while a printer downloads the uploaded file from OrcaCloud, with the
// percentage it reported, or 0 without one.
std::string cloud_print_fetch_text(int percent);

}} // namespace Slic3r::GUI

#endif
