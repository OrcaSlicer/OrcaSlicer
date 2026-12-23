#ifndef slic3r_CrealityPrint_hpp_
#define slic3r_CrealityPrint_hpp_

#include <chrono>
#include <map>
#include <string>
#include <vector>
#include <wx/string.h>
#include <boost/optional.hpp>
#include <boost/asio/ip/address.hpp>

#include "PrintHost.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r {

class DynamicPrintConfig;
class Http;

struct CrealityPrinterInfo
{
    bool        reachable{false};
    bool        multi_color{false};
    bool        no_cfs{false}; // The printer reports that no CFS is connected and lists no slots
    std::string model_name;
    std::string boxes_json; // Empty unless the printer lists its CFS slots
};

class CrealityPrint : public PrintHost
{
public:
    CrealityPrint(DynamicPrintConfig* config);
    ~CrealityPrint() override = default;

    const char* get_name() const override;
    virtual bool can_test() const override { return true; };
    std::string  get_host() const override;
    bool has_auto_discovery() const override { return true; }

    wxString                           get_test_ok_msg() const override;
    wxString                           get_test_failed_msg(wxString& msg) const override;
    virtual bool                       test(wxString& curl_msg) const override;
    PrintHostPostUploadActions         get_post_upload_actions() const override;
    bool upload(PrintHostUpload upload_data, ProgressFn prorgess_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool supports_multi_color_print() const;
    bool is_k1_family_board() const;

    // Single source of truth for the CFS-capable model table, shared with
    // LAN discovery (CrealityHostDiscovery). Model is the /info "model"
    // value: an F-code on the K2 platform, a literal name on K1-family.
    static bool model_supports_multi_color(const std::string& model);
    static std::string model_display_name(const std::string& model);
    // The firmware model code for a model named the way a preset or saved printer stores it:
    // an /info code ("F012"), the preset model name ("Creality K2 Pro"), or the model id a
    // saved printer stores ("creality-creality-k2-pro"). Empty when unknown.
    static std::string model_code_for(const std::string& model);
    // Whether a firmware model code belongs to the K2 family, whose stock firmware serves
    // Moonraker behind nginx on port 4408.
    static bool is_k2_family_model_code(const std::string& code);
    // Sets *no_cfs when the printer reports that no CFS is connected and then lists no slots.
    std::string query_boxes_info(bool* no_cfs = nullptr) const;
    // Reads the model and, for a CFS-capable model, the CFS slots, without translating any text, so it is safe off the UI thread.
    CrealityPrinterInfo read_printer_info() const;
    std::string model_name() const;
    // The WebSocket commands that start gcode_path, built from the send dialog's
    // extended_info (enableSelfTest and the colorMatch_<n> slot mapping).
    static std::vector<std::string> start_print_commands(bool                                      multi_color,
                                                         const std::string&                        gcode_path,
                                                         const std::map<std::string, std::string>& extended_info);
    // Starts a file the caller already uploaded, without going through PrintHost.
    bool start_print_file(const std::string&                        remote_path,
                          wxString&                                 msg,
                          const std::map<std::string, std::string>& extended_info = {}) const
    {
        return start_print(msg, safe_filename(remote_path), extended_info);
    }

protected:
    virtual void set_auth(Http& http) const;

    struct WsSettings
    {
        std::string               port{"9999"};
        std::chrono::milliseconds connect{std::chrono::seconds(5)};      // Per resolved address tried, then again for the opening handshake
        std::chrono::milliseconds reply{std::chrono::seconds(10)};       // Commands and the replies read after them
        std::chrono::milliseconds slots_reply{std::chrono::seconds(5)};  // The CFS slot query, extended to reply once a status reports a CFS connected
        std::chrono::milliseconds no_cfs_reply{std::chrono::seconds(2)}; // The CFS slot query once a status reports no CFS connected
        std::chrono::milliseconds files_reply{std::chrono::seconds(3)};  // The G-code file list query before a start, asked again within it
        std::chrono::milliseconds files_retry{std::chrono::milliseconds(500)}; // The pause before asking again for a list without the upload
        std::chrono::milliseconds close{std::chrono::seconds(3)};        // Closing handshake
    } ws_settings;

private:
    std::string m_host;
    std::string m_port;
    std::string m_apikey;
    std::string m_cafile;
    std::string m_web_ui;
    bool        m_ssl_revoke_best_effort;
    mutable std::string m_model;

    std::string make_url(const std::string& path) const;
    // remote_path is where the upload went under printer_data/gcodes.
    bool start_print(wxString& msg, const std::string& remote_path, const std::map<std::string, std::string>& extended_info) const;
    // The full path the printer lists remote_path at, or nothing when it does not list it. Throws when the printer cannot be reached.
    std::string query_listed_gcode(const std::string& remote_path) const;
    std::string safe_filename(const std::string& filename) const;
    void query_model() const;
    // Reads /info and caches the model. When msg is not null, it gets a translated error, or on Windows the resolved address.
    bool probe_info(wxString* msg) const;
};
} // namespace Slic3r

#endif