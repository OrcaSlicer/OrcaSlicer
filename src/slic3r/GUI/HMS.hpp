#ifndef slic3r_HMS_hpp_
#define slic3r_HMS_hpp_

#include "GUI.hpp"
#include "I18N.hpp"
#include "OPCPErrorCatalog.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/StepCtrl.hpp"
#include "BitmapCache.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "libslic3r/Thread.hpp"
#include "nlohmann/json.hpp"
#include <cstdint>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <wx/string.h>
#include <wx/image.h>

namespace Slic3r {

class AppConfig;
class MachineObject;

namespace GUI {

// One device's error-lookup context. The resolver uses printer_agent_id for the
// owning agent, has_advertised_model plus model_id for the vendor folder, and the
// locale for both paths. It never substitutes the currently selected agent.
struct ErrorLookupContext
{
    std::string dev_id;
    std::string model_id;
    std::string printer_agent_id;
    std::string locale;
    bool        has_advertised_model = false;
    bool        allow_network         = false;
};

// Case-insensitive HTTP(S) URL detection. A local path such as
// "/home/httpuser/image.png" is not an HTTP URL.
bool is_http_url(const std::string& value);

// True for a remote or network image location: any URI scheme, a UNC path such as
// //server/share or \\server\share, or a Windows device namespace path. Plain local
// paths, including Windows drive paths, return false. Callers must use this before
// touching the filesystem when networking is disallowed.
bool is_remote_or_network_path(const std::string& value);

class HMSQuery {

protected:
    // Vendor and Orca OPCP catalogues, keyed by folder|locale.
    std::map<std::string, std::shared_ptr<const OPCP::ErrorCatalog>> m_error_catalogues;
    mutable std::mutex                                                m_error_catalogue_mutex;

public:
    HMSQuery() { }
    ~HMSQuery() { clear_hms_info(); };

public:
    // clear hms
    void      clear_hms_info();

    // Resolve one HMS or dialog error through the owning agent, then the advertised
    // vendor folder, then the Orca folder. A present-but-empty message is a
    // deliberate suppression and does not fall back. A missing message means the
    // caller shows its unknown-code text.
    PrinterErrorInfo lookup_error(const ErrorLookupContext& context, PrinterErrorKind kind,
                                  const std::string& code, const std::string& raw_code);

    static ErrorLookupContext context_for(const MachineObject* obj);
    static ErrorLookupContext context_for(const std::string& dev_id, const std::string& printer_agent_id);

    // Network policy for one device's diagnostic sources. Stealth mode always wins;
    // an owning agent may narrow the policy but not widen it. With no owning agent the
    // result is false, since no agent can vouch for remote sources. Local catalogue and
    // bundled image data remain available when this returns false.
    static bool diagnostic_network_allowed(AppConfig& config, const IPrinterAgent* owning_agent,
                                           const std::string& dev_id);

    // Vendor id to a safe flat folder name. ASCII letters are lowercased; digits,
    // spaces, '_', '-', and non-ASCII UTF-8 bytes survive. Separators, control
    // characters, Windows-invalid characters, "." / "..", leading/trailing spaces,
    // trailing dots, and Windows device names are rejected, so a vendor id cannot
    // escape resources/hms. The mapping is case-insensitive and deterministic:
    // "BBL" -> "bbl", "FELIX Printers" -> "felix printers".
    static std::string vendor_folder_name(const std::string& vendor_id);

    // query
    wxString  query_hms_msg(const MachineObject* obj, const std::string& normalized_code, const std::string& raw_code);
    wxString  query_hms_msg(const ErrorLookupContext& context, const std::string& normalized_code, const std::string& raw_code);

    bool      is_internal_error(const MachineObject *obj, uint32_t print_error);
    wxString  query_print_error_msg(const MachineObject* obj, uint32_t print_error);
    // Binding runs before a MachineObject may exist; the caller knows the origin agent.
    wxString  query_print_error_msg(const std::string& dev_id, const std::string& printer_agent_id, int print_error);
    wxString  query_print_image_action(const MachineObject* obj, uint32_t print_error, std::vector<int>& button_action);

    // Resolve a local image path for one device without decoding it. image_name is
    // UTF-8. This is the vendor-scoped path rule used by query_image_from_local() and
    // is exposed so isolation between vendors can be tested without wx image handlers.
    std::optional<std::string> resolve_local_image_path(const ErrorLookupContext& context, const std::string& image_name);

    // Query a local image for one device. An agent-returned absolute path is loaded
    // directly. A bare filename is resolved only in the designated vendor folder and
    // the Orca fallback. Remote and network locations are rejected before any
    // filesystem access.
    wxImage   query_image_from_local(const ErrorLookupContext& context, const wxString& image_name);

public:
    static std::string hms_language_code();
    static std::string build_query_params(std::string& lang);

private:
    std::shared_ptr<const OPCP::ErrorCatalog> load_error_catalogue(const std::string& folder, const std::string& locale);
    std::shared_ptr<const OPCP::ErrorCatalog> load_error_catalogue_file(const std::string& folder, const std::string& locale);
};

std::string get_hms_wiki_url(const MachineObject* obj, std::string code);

}
}


#endif
