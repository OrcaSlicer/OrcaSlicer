#include "PrusaConnectLocal.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/regex.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <wx/secretstore.h>
#include <wx/string.h>

#include "Http.hpp"
#include "PrintHost.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"

using nlohmann::json;

namespace Slic3r {

static const std::string API      = "/api/v1/modules/com.github.aux.prusa3d.prusaslicer3-connector";
static const std::string PAIRINGS = "/api/v1/auth/app-pairings";

// ---- the sign-ins, by the address of their server ----

namespace {
struct StoredCredential
{
    PrusaConnectLocal::Credential credential; // empty = the secret store has none
    bool                          stored{false};
};
std::mutex                              s_credentials_mutex; // uploads read and forget them on their own thread
std::map<std::string, StoredCredential> s_credentials;
} // namespace

static wxString secret_service(const std::string& address) { return GUI::from_u8("OrcaSlicer/Prusa Connect Local/" + address); }

PrusaConnectLocal::Credential PrusaConnectLocal::credential() const
{
    if (m_address.empty())
        return {};
    std::lock_guard<std::mutex> lock(s_credentials_mutex);
    const auto [it, unknown] = s_credentials.try_emplace(m_address);
    if (unknown) {
        wxSecretStore store = wxSecretStore::GetDefault();
        wxString      id;
        wxSecretValue secret;
        if (store.IsOk() && store.Load(secret_service(m_address), id, secret) && secret.IsOk())
            it->second = {{GUI::into_u8(id), std::string(static_cast<const char*>(secret.GetData()), secret.GetSize())}, true};
    }
    return it->second.credential;
}

bool PrusaConnectLocal::sign_in(const Credential& credential, bool store) const
{
    std::lock_guard<std::mutex> lock(s_credentials_mutex);
    StoredCredential&           entry = s_credentials[m_address];
    entry                             = {credential, false};
    if (store) {
        wxSecretStore secrets = wxSecretStore::GetDefault();
        entry.stored = secrets.IsOk() && secrets.Save(secret_service(m_address), GUI::from_u8(credential.id),
                                                      wxSecretValue(credential.token.size(), credential.token.data()));
    }
    return entry.stored;
}

void PrusaConnectLocal::forget(const std::string& token) const
{
    std::lock_guard<std::mutex> lock(s_credentials_mutex);
    const auto it = s_credentials.find(m_address);
    if (it == s_credentials.end() || it->second.credential.token != token)
        return; // somebody signed in again since
    if (it->second.stored && !wxSecretStore::GetDefault().Delete(secret_service(m_address)))
        BOOST_LOG_TRIVIAL(warning) << "Prusa Connect Local: the secret store didn't delete the sign-in";
    it->second = {};
}

// ---- requests ----

static json parse_json(const std::string& body) { return json::parse(body, nullptr, false); }

static std::string text(const json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

PrusaConnectLocal::PrusaConnectLocal(DynamicPrintConfig* config)
    : m_address(normalize_address(config->opt_string("print_host")))
    , m_cafile(config->opt_string("printhost_cafile"))
{}

std::string PrusaConnectLocal::normalize_address(const std::string& typed)
{
    static const boost::regex form(R"((?:(https?)://)?((?:\[[0-9a-f:.]+\]|[a-z0-9._-]+))(?::([0-9]{1,5}))?(?:[/?#].*)?)", boost::regex::icase);
    boost::smatch             m;
    const std::string         url = boost::trim_copy(typed);
    if (!boost::regex_match(url, m, form))
        return {};
    const std::string scheme = m[1].matched ? boost::to_lower_copy(m[1].str()) : "http";
    const bool default_port = !m[3].matched || m[3] == (scheme == "https" ? "443" : "80");
    return scheme + "://" + boost::to_lower_copy(m[2].str()) + (default_port ? "" : ":" + m[3].str());
}

unsigned PrusaConnectLocal::request(Http http, const std::string& token, std::string& body, ProgressFn progress_fn) const
{
    unsigned result = 0;
    http.tls_verify(true).header("Accept", "application/json");
    if (!token.empty())
        http.header("Authorization", "Bearer " + token);
    if (!m_cafile.empty())
        http.ca_file(m_cafile);
    if (progress_fn)
        http.on_progress(std::move(progress_fn));
    http.on_complete([&](std::string answer, unsigned status) {
            body   = std::move(answer);
            result = status;
        })
        .on_error([&](std::string answer, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << "Prusa Connect Local: HTTP " << status << ", " << error;
            body   = status == 0 ? std::move(error) : std::move(answer);
            result = status;
        })
        .perform_sync();
    if (result == 401 && !token.empty())
        forget(token);
    return result;
}

unsigned PrusaConnectLocal::post(const std::string& path, const json& data, const std::string& token, std::string& body) const
{
    Http http = Http::post(m_address + path);
    http.header("Content-Type", "application/json")
        .set_post_body(data.dump(-1, ' ', false, json::error_handler_t::replace))
        .timeout_connect(5)
        .timeout_max(15);
    return request(std::move(http), token, body);
}

wxString PrusaConnectLocal::error_text(const std::string& body, unsigned status) const
{
    if (status == 0)
        return GUI::format_wxstr(_L("There is no connection to %1%. Check the address and your network.\n%2%"), m_address, GUI::from_u8(body));
    if (status == 401)
        return _L("Your sign-in to Prusa Connect Local has expired. Sign in again in the connection settings of the printer.");
    const json j = parse_json(body);
    if (j.is_object())
        for (const char* key : {"reason", "message", "detail", "title"})
            if (const std::string said = text(j, key); !said.empty() && said != text(j, "code"))
                return GUI::from_u8(said);
    return format_error(body, "", status);
}

// ---- signing in and out ----

std::optional<PrusaConnectLocal::Credential> PrusaConnectLocal::pair(std::function<void(const Pairing&)> show_code,
                                                                     std::function<bool()>               canceled,
                                                                     wxString&                           error) const
{
    std::string body;
    unsigned    status = post(PAIRINGS, json{{"app_name", "OrcaSlicer"}, {"scopes", json::array({"operate"})}}, {}, body);
    json        j      = parse_json(body);
    Pairing     pairing;
    if (j.is_object()) {
        pairing.device_code = text(j, "device_code");
        pairing.user_code   = text(j, "user_code");
        pairing.url         = text(j, "verification_uri_complete");
        if (const auto it = j.find("interval"); it != j.end() && it->is_number_integer())
            pairing.interval = std::clamp(it->get<int>(), 1, 60);
        if (const auto it = j.find("expires_in"); it != j.end() && it->is_number_integer())
            pairing.expires_in = std::clamp(it->get<int>(), 1, 3600);
    }
    // The address goes to the system's browser, so it has to be a web page.
    const bool complete = !pairing.device_code.empty() && !pairing.user_code.empty() &&
                          (boost::istarts_with(pairing.url, "http://") || boost::istarts_with(pairing.url, "https://"));
    if (status < 200 || status >= 300 || !complete) {
        error = status == 0 || (status >= 400 && status != 404 && status != 405) ?
                    error_text(body, status) :
                    GUI::format_wxstr(_L("%1% isn't a Prusa Connect Local server that OrcaSlicer can sign in to. Check the address, and whether it needs https://."), m_address);
        return {};
    }
    // A redirect to https works for a pairing, but later requests lose their sign-in on the way.
    if (const std::string secure = "https" + m_address.substr(4); boost::starts_with(m_address, "http://") && normalize_address(pairing.url) == secure) {
        error = GUI::format_wxstr(_L("This server uses https. Change its address to %1%."), secure);
        return {};
    }
    show_code(pairing);

    using Clock       = std::chrono::steady_clock;
    const auto end    = Clock::now() + std::chrono::seconds(pairing.expires_in);
    int        wait_s = pairing.interval;
    while (Clock::now() < end) {
        for (const auto next = Clock::now() + std::chrono::seconds(wait_s); Clock::now() < next;) {
            if (canceled())
                return {};
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        status = post(PAIRINGS + "/token", json{{"device_code", pairing.device_code}}, {}, body);
        j      = parse_json(body);
        if (status >= 200 && status < 300) {
            const Credential credential = j.is_object() ? Credential{text(j, "id"), text(j, "access_token")} : Credential{};
            if (credential.token.empty()) {
                error = _L("The server's answer has no sign-in in it.");
                return {};
            }
            if (canceled()) { // approved at the last moment, and nobody would use it
                revoke(credential);
                return {};
            }
            return credential;
        }
        const std::string code = j.is_object() ? text(j, "code") : std::string();
        if (boost::ends_with(code, "APP_PAIRING_SLOW_DOWN") || status == 429)
            wait_s += 5;
        else if (boost::ends_with(code, "APP_PAIRING_DENIED")) {
            error = _L("The sign-in was declined on the server's page.");
            return {};
        } else if (boost::ends_with(code, "APP_PAIRING_EXPIRED") || boost::ends_with(code, "APP_PAIRING_UNKNOWN"))
            break;
        else if (status != 0 && status < 500 && !boost::ends_with(code, "APP_PAIRING_PENDING")) {
            error = error_text(body, status);
            return {};
        }
    }
    error = _L("The code expired before anybody approved it. Sign in again to get a new one.");
    return {};
}

bool PrusaConnectLocal::is_logged_in() const { return !credential().token.empty(); }

bool PrusaConnectLocal::revoke(const Credential& credential) const
{
    std::string body;
    Http        http = Http::del(m_address + "/api/v1/auth/credentials/" + Http::url_encode(credential.id));
    http.timeout_connect(5).timeout_max(10);
    const unsigned status = request(std::move(http), credential.token, body);
    return (status >= 200 && status < 300) || status == 401 || status == 404;
}

bool PrusaConnectLocal::sign_out() const
{
    const Credential signed_in = credential();
    if (signed_in.token.empty())
        return true;
    const bool revoked = revoke(signed_in);
    forget(signed_in.token);
    return revoked;
}

void PrusaConnectLocal::log_out() const
{
    if (!sign_out())
        GUI::show_error(nullptr, _L("You are signed out on this computer, but the server didn't confirm it. Remove OrcaSlicer from the "
                                    "API credentials in the server's settings, so that the old sign-in stops working."));
}

bool PrusaConnectLocal::test(wxString& msg) const
{
    std::vector<Printer> printers;
    return list_printers({}, printers, msg);
}

wxString PrusaConnectLocal::get_test_ok_msg() const { return _L("You are signed in to Prusa Connect Local."); }

wxString PrusaConnectLocal::get_test_failed_msg(wxString& msg) const
{
    return _L("Could not connect to Prusa Connect Local") + (msg.empty() ? wxString(".") : ": " + msg);
}

// ---- printing ----

std::string PrusaConnectLocal::printer_model(const DynamicPrintConfig& config)
{
    // Prusa's start G-code checks the model under the name that the server uses too.
    static const boost::regex check(R"re(^\s*M862\.3\s+P\s*"([A-Za-z0-9._]+)")re");
    boost::smatch             m;
    const std::string         start = config.opt_string("machine_start_gcode");
    return boost::regex_search(start, m, check) ? m[1].str() : std::string();
}

bool PrusaConnectLocal::list_printers(const std::string& model, std::vector<Printer>& printers, wxString& error) const
{
    if (m_address.empty()) {
        error = _L("This isn't the address of a server. It looks like http://192.168.1.20:8080.");
        return false;
    }
    const std::string token = credential().token;
    if (token.empty()) {
        error = _L("You are not signed in.");
        return false;
    }
    std::string body;
    Http        http = Http::get(m_address + API + "/connect/slicer/v2/printers");
    http.timeout_connect(5).timeout_max(15);
    const unsigned status = request(std::move(http), token, body);
    const json     j      = parse_json(body);
    if (status == 404)
        error = _L("The server's PrusaSlicer 3 Connector isn't installed or turned on. OrcaSlicer needs it to print. You find it in the server's settings, under Extensions.");
    else if (status < 200 || status >= 300 || !j.is_object() || !j.contains("printers") || !j["printers"].is_array())
        error = error_text(body, status);
    else {
        for (const json& printer : j["printers"]) {
            if (!printer.is_object() || text(printer, "uuid").empty() ||
                (!model.empty() && !boost::iequals(text(printer, "legacy_printer_model"), model) && !boost::iequals(text(printer, "model"), model)))
                continue;
            // The states the connector takes a print in.
            const std::string state = text(printer, "connect_state");
            printers.push_back({text(printer, "uuid"), text(printer, "name"),
                                state == "READY" || state == "IDLE" || state == "FINISHED" || state == "STOPPED"});
        }
        std::stable_partition(printers.begin(), printers.end(), [](const Printer& printer) { return printer.ready; });
        return true;
    }
    return false;
}

bool PrusaConnectLocal::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn) const
{
    boost::system::error_code ec;
    const auto                size = boost::filesystem::file_size(upload_data.source_path, ec);
    if (ec) {
        error_fn(_L("The sliced file could not be read. Slice the plate again."));
        return false;
    }
    // The team and the last two values are always these on a server of your own: the print starts at once.
    static const std::string TEAM = API + "/connect/app/teams/1", USER_TEAM = API + "/connect/app/users/teams/1";
    const json print{{"filename", upload_data.upload_path.filename().string()},
                     {"size", size},
                     {"printer_uuid", upload_data.extended("printer_uuid")},
                     {"set_ready", true},
                     {"position", 0}};

    const std::string token = credential().token;
    std::string       body;
    unsigned          status = token.empty() ? 401 : post(USER_TEAM + "/uploads", print, token, body);
    const json        j      = parse_json(body);
    if (status < 200 || status >= 300 || !j.is_object() || !j.contains("id") || !j["id"].is_number_integer()) {
        error_fn(error_text(body, status));
        return false;
    }

    // The server answers when it has the file and starts passing it on, before the printer has it. If that last step fails,
    // only the server knows.
    using Clock      = std::chrono::steady_clock;
    size_t sent      = 0;
    bool   all_sent  = false;
    bool   canceled  = false;
    bool   stalled   = false;
    auto   last_move = Clock::now();
    Http   http      = Http::put(m_address + TEAM + "/files/raw?upload_id=" + std::to_string(j["id"].get<int64_t>()));
    http.header("Content-Type", "text/x.gcode").set_put_body(upload_data.source_path).timeout_connect(5);
    status = request(std::move(http), token, body, [&](Http::Progress progress, bool& cancel) {
        if (stalled)
            return; // Http reports the end of the request this way, and the upload window would show it as canceled
        if (progress.ulnow != sent) {
            sent      = progress.ulnow;
            last_move = Clock::now();
        }
        all_sent = all_sent || (progress.ultotal > 0 && progress.ulnow >= progress.ultotal);
        progress_fn(progress, cancel);
        canceled = canceled || cancel;
        if (!cancel && Clock::now() - last_move > std::chrono::seconds(90)) // a pulled cable doesn't end a transfer by itself
            stalled = cancel = true;
    });
    if (status >= 200 && status < 300)
        return true;
    if (status == 0 && all_sent)
        error_fn(_L("The whole file was sent, but the server's answer didn't arrive. The print may have started. Check the printer before you send it again."));
    else if (!canceled)
        error_fn(error_text(body, status));
    return false;
}

} // namespace Slic3r
