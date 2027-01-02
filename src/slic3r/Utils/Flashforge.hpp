#ifndef slic3r_FlashForge_hpp_
#define slic3r_FlashForge_hpp_

#include <string>
#include <vector>
#include <wx/string.h>

#include "PrintHost.hpp"
#include "SerialMessage.hpp"
#include "SerialMessageType.hpp"

namespace Slic3r {

class DynamicPrintConfig;
class Http;

struct FlashforgeMaterialSlot
{
    int         slot_id{0}; // API is 1-based.
    bool        has_filament{false};
    std::string material_name;
    std::string material_color;
};

struct FlashforgeDiscoveredPrinter
{
    std::string name;
    std::string serial_number;
    std::string ip_address;
};

class Flashforge : public PrintHost
{
public:
    explicit Flashforge(DynamicPrintConfig *config);
    ~Flashforge() override = default;

    // Device tab URL for printers without a stock web UI (see issue #6106).
    static std::string get_print_host_webui(DynamicPrintConfig *config);

    const char *get_name() const override;

    bool                       test(wxString &curl_msg) const override;
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString &msg) const override;
    bool                       upload(PrintHostUpload upload_data, ProgressFn prorgess_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool                       has_auto_discovery() const override { return true; }
    bool                       can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return m_host; }
    bool                       fetch_material_slots(std::vector<FlashforgeMaterialSlot> &slots, bool *supports_material_station, wxString &msg) const;
    // Parses a local API "detail" reply. Returns false when the body is not valid JSON.
    static bool                parse_material_slots(const std::string &body, std::vector<FlashforgeMaterialSlot> &slots, bool *supports_material_station);
    static bool                discover_printers(std::vector<FlashforgeDiscoveredPrinter> &printers, wxString &msg, int timeout_ms = 10000, int idle_timeout_ms = 1500, int max_retries = 3);

    // Port 8898 local API (needs serial number + check code in the printer settings).
    bool has_local_api() const { return uses_local_api(); }
    // POST /printGcode: start a file already on the printer, optionally levelling the bed first.
    bool start_stored_file(const std::string &file_name, bool leveling_before_print, wxString &msg) const;
    // POST /control {payload:{cmd, args}}; args_json is a JSON object. The printer answers code 0
    // once the command is accepted, not when it has taken effect.
    bool local_control(const std::string &cmd, const std::string &args_json, wxString &msg) const;
    // POST /detail with short timeouts, for polling. body is the raw reply (status, errorCode, ...).
    bool fetch_detail(std::string &body, wxString &msg) const;

private:
    bool        upload_local_api(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn) const;
    bool        test_local_api(wxString &msg) const;
    bool        request_local_api_json(const std::string &path, const std::string &body, std::string &response_body, wxString &error_msg) const;
    std::string make_http_url(const std::string &path) const;
    std::string extract_host_name() const;
    bool        uses_local_api() const { return !m_serial_number.empty() && !m_check_code.empty(); }
    bool        wants_gx_wrap() const;

    std::string m_host;
    std::string m_serial_number;
    std::string m_check_code;
    std::string m_printer_model;
    std::string m_console_port{"8899"};

    // Legacy TCP console control (Adventurer / Finder family on port 8899).
    Slic3r::Utils::SerialMessage m_control_cmd{"~M601 S1", Slic3r::Utils::Command};
};

} // namespace Slic3r

#endif
