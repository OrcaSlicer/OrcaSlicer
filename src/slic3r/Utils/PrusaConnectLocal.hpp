#ifndef slic3r_PrusaConnectLocal_hpp_
#define slic3r_PrusaConnectLocal_hpp_

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>
#include <wx/string.h>

#include "Http.hpp"
#include "PrintHost.hpp"

namespace Slic3r {

class DynamicPrintConfig;

// Prusa Connect Local is the Prusa Connect server that people run themselves. OrcaSlicer signs in with a pairing code
// and prints through the server's PrusaSlicer 3 Connector. Both are described in https://github.com/prusa3d/prusa-connect,
// in docs/src/content/docs/scoped-credentials-and-app-pairing.md and extensions/prusaslicer3-connector/README.md.
class PrusaConnectLocal : public PrintHost
{
public:
    struct Credential
    {
        std::string id;
        std::string token; // secret, never log it
    };

    struct Pairing
    {
        std::string device_code;
        std::string user_code;
        std::string url; // where a person approves the code
        int         interval{5};
        int         expires_in{600};
    };

    struct Printer
    {
        std::string uuid;
        std::string name;
        bool        ready{false}; // it can start a print now
    };

    explicit PrusaConnectLocal(DynamicPrintConfig* config);

    const char*                get_name() const override { return "Prusa Connect Local"; }
    bool                       can_test() const override { return true; }
    bool                       has_auto_discovery() const override { return false; }
    bool                       is_cloud() const override { return true; } // it has a sign-in
    bool                       is_logged_in() const override;
    void                       log_out() const override;
    std::string                get_host() const override { return m_address; }
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString& msg) const override;
    bool                       test(wxString& msg) const override;
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    // Starts the print on the printer in extended_info["printer_uuid"].
    bool                       upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;

    // Blocks until somebody approves the code. Empty when that didn't happen, and `error` says why unless it was canceled.
    std::optional<Credential> pair(std::function<void(const Pairing&)> show_code, std::function<bool()> canceled, wxString& error) const;
    // Keeps the sign-in for every preset with this server. False when it only lasts until OrcaSlicer closes.
    bool sign_in(const Credential& credential, bool store = true) const;
    // False when the server didn't confirm that the sign-in no longer works.
    bool sign_out() const;

    // The printers that `model` fits, the ready ones first. An empty model fits all of them.
    bool list_printers(const std::string& model, std::vector<Printer>& printers, wxString& error) const;

    // "server.local:8080/" -> "http://server.local:8080". Empty when it isn't the address of a server.
    static std::string normalize_address(const std::string& typed);
    // The name a server knows the preset's printer model by, or empty when the preset doesn't say.
    static std::string printer_model(const DynamicPrintConfig& config);

private:
    std::string m_address;
    std::string m_cafile;

    Credential credential() const;
    void       forget(const std::string& token) const;
    // Returns the HTTP status, or 0 when there was no answer.
    unsigned   request(Http http, const std::string& token, std::string& body, ProgressFn progress_fn = nullptr) const;
    unsigned   post(const std::string& path, const nlohmann::json& data, const std::string& token, std::string& body) const;
    bool       revoke(const Credential& credential) const;
    wxString   error_text(const std::string& body, unsigned status) const;
};

} // namespace Slic3r

#endif
