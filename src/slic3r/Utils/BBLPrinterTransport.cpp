#include "BBLPrinterTransport.hpp"

#include "BBLNetworkPlugin.hpp"
#include "BBLPrinterAgent.hpp"
#include "ICloudServiceAgent.hpp"
#include "NetworkAgent.hpp"
#include "PrinterCommLogger.hpp"
#include "PrinterTransport.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r_version.h"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/log/trivial.hpp>

#include <wx/app.h>
#include <wx/string.h>
#include <wx/thread.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Slic3r {

namespace GUI {

// Kept in this translation unit so the function address embedded in the tunnel URLs stays valid
// for the lifetime of the process. Consumers pass it as refresh_url to the networking plug-in.
void refresh_agora_url(char const* device, char const* dev_ver, char const* channel, void* context,
                       void (*callback)(void* context, char const* url))
{
    std::string device2 = device ? device : "";
    device2 += "|";
    device2 += dev_ver ? dev_ver : "";
    device2 += "|\"agora\"|";
    device2 += channel ? channel : "";
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("video", "agora_refresh", {{"request", device2}}));
    if (!wxTheApp) {
        if (callback)
            callback(context, "");
        return;
    }
    NetworkAgent* agent = wxGetApp().getAgent();
    if (!agent) {
        if (callback)
            callback(context, "");
        return;
    }
    agent->get_camera_url(device2,
                          [context, callback](std::string url) {
                              if (callback)
                                  callback(context, url.c_str());
                          },
                          wxGetApp().get_printer_cloud_provider());
}

} // namespace GUI

namespace {

char lower_char(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
}

std::string lower_ascii(std::string_view text)
{
    std::string out(text);
    for (char& c : out)
        c = lower_char(static_cast<unsigned char>(c));
    return out;
}

std::optional<std::string> json_string(const nlohmann::json& object, const char* key)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string())
        return std::nullopt;
    return it->get<std::string>();
}

std::optional<bool> json_bool(const nlohmann::json& object, const char* key)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_boolean())
        return std::nullopt;
    return it->get<bool>();
}

std::optional<bool> json_hex_bit(const nlohmann::json& object, const char* key, int bit)
{
    if (!object.is_object() || bit < 0)
        return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string())
        return std::nullopt;
    const std::string text = it->get<std::string>();
    std::size_t       pos  = 0;
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        pos = 2;
    if (pos == text.size())
        return std::nullopt;
    for (std::size_t i = pos; i < text.size(); ++i)
        if (!std::isxdigit(static_cast<unsigned char>(text[i])))
            return std::nullopt;
    const std::size_t nibble    = static_cast<std::size_t>(bit / 4);
    const std::size_t available = text.size() - pos;
    if (nibble >= available)
        return false;
    const char     c     = static_cast<char>(std::tolower(static_cast<unsigned char>(text[text.size() - 1 - nibble])));
    const unsigned digit = c >= '0' && c <= '9' ? static_cast<unsigned>(c - '0') : static_cast<unsigned>(c - 'a' + 10);
    return ((digit >> (bit % 4)) & 1u) != 0;
}

const nlohmann::json* print_ipcam(const nlohmann::json* print)
{
    if (!print || !print->is_object())
        return nullptr;
    const auto it = print->find("ipcam");
    return it != print->end() && it->is_object() ? &*it : nullptr;
}

std::optional<std::string> ipcam_string(const nlohmann::json* raw_ipcam, const nlohmann::json* profile_ipcam,
                                        const char* parent, const char* key)
{
    for (const nlohmann::json* ipcam : {raw_ipcam, profile_ipcam}) {
        if (!ipcam || !ipcam->is_object())
            continue;
        const auto parent_it = ipcam->find(parent);
        if (parent_it == ipcam->end() || !parent_it->is_object())
            continue;
        if (const auto value = json_string(*parent_it, key))
            return value;
    }
    return std::nullopt;
}

std::optional<std::string> ipcam_model_download(const nlohmann::json* raw_ipcam, const nlohmann::json* profile_ipcam)
{
    for (const nlohmann::json* ipcam : {raw_ipcam, profile_ipcam}) {
        if (!ipcam || !ipcam->is_object())
            continue;
        const auto file_it = ipcam->find("file");
        if (file_it == ipcam->end() || !file_it->is_object())
            continue;
        if (const auto value = json_string(*file_it, "model_download"))
            return value;
        if (const auto value = json_bool(*file_it, "model_download"))
            return *value ? std::optional<std::string>("enabled") : std::optional<std::string>("disabled");
    }
    return std::nullopt;
}

BblLiveviewLocal parse_liveview_local(const std::string& value)
{
    if (value == "disabled")
        return BblLiveviewLocal::Disable;
    if (value == "local")
        return BblLiveviewLocal::Local;
    if (value == "rtsps")
        return BblLiveviewLocal::Rtsps;
    if (value == "rtsp")
        return BblLiveviewLocal::Rtsp;
    return BblLiveviewLocal::None;
}

BblTransportRemote parse_remote(const std::string& value)
{
    const std::string lower = lower_ascii(value);
    if (lower == "tutk")
        return BblTransportRemote::Tutk;
    if (lower == "agora")
        return BblTransportRemote::Agora;
    if (lower == "tutk_agora" || lower == "tutk_agaro")
        return BblTransportRemote::TutkAgora;
    return BblTransportRemote::None;
}

BblTransportRemote promote_remote(BblTransportRemote remote, bool support_agora)
{
    if (!support_agora)
        return remote;
    if (remote == BblTransportRemote::None)
        return BblTransportRemote::Agora;
    if (remote == BblTransportRemote::Tutk)
        return BblTransportRemote::TutkAgora;
    return remote;
}

const nlohmann::json* raw_print_from_state(const std::optional<nlohmann::json>& raw_state)
{
    if (!raw_state || !raw_state->is_object())
        return nullptr;
    const auto it = raw_state->find("print");
    return it != raw_state->end() && it->is_object() ? &*it : nullptr;
}

struct PrintStateView
{
    std::optional<nlohmann::json> raw_root;
    std::optional<nlohmann::json> profile;

    // Derive pointers from the returned owner every time: the optionals may move when the view is returned.
    const nlohmann::json* raw_print() const { return raw_print_from_state(raw_root); }
    const nlohmann::json* profile_print() const
    {
        return profile && profile->is_object() ? &*profile : nullptr;
    }
};

PrintStateView load_print_state(const std::shared_ptr<BambuToOpcpAdapter>& adapter, const std::string& dev_id)
{
    PrintStateView view;
    if (!adapter)
        return view;
    view.raw_root = adapter->merged_raw_state(dev_id);
    view.profile  = adapter->device_profile_print(dev_id);
    return view;
}

bool state_has_camera(const PrintStateView& state)
{
    const nlohmann::json* ipcam = print_ipcam(state.raw_print());
    if (!ipcam)
        ipcam = print_ipcam(state.profile_print());
    if (!ipcam)
        return true;
    if (const auto dev = json_string(*ipcam, "ipcam_dev"))
        return *dev == "1";
    return true;
}

std::string redact_url_for_log(std::string url)
{
    const std::size_t scheme = url.find("://");
    const std::size_t at     = url.find('@');
    if (at != std::string::npos && (scheme == std::string::npos || at > scheme + 3)) {
        const std::size_t start = scheme == std::string::npos ? 0 : scheme + 3;
        const std::size_t colon = url.find(':', start);
        if (colon != std::string::npos && colon < at)
            url.replace(colon + 1, at - colon - 1, "***");
    }
    for (const char* key : {"passwd=", "password=", "authkey=", "uid=", "token=", "license=", "device=", "cli_id="}) {
        std::size_t pos = url.find(key);
        while (pos != std::string::npos) {
            const std::size_t value_start = pos + std::strlen(key);
            std::size_t       value_end   = url.find('&', value_start);
            if (value_end == std::string::npos)
                value_end = url.size();
            url.replace(value_start, value_end - value_start, "***");
            pos = url.find(key, value_start + 3);
        }
    }
    return url;
}

std::string refresh_callback_address()
{
    return boost::lexical_cast<std::string>(&GUI::refresh_agora_url);
}

std::string append_local_common(std::string url, const BblTransportDeviceInfo& device, bool virtual_camera)
{
    url += "&device=" + device.dev_id;
    if (!virtual_camera)
        url += "&net_ver=" + device.net_ver;
    url += "&dev_ver=" + device.dev_ver;
    if (!virtual_camera) {
        url += "&cli_id=" + device.cli_id;
        url += "&cli_ver=" + std::string(SLIC3R_VERSION);
    }
    return url;
}

std::string append_remote_common(std::string url, const BblTransportDeviceInfo& device)
{
    if (!boost::algorithm::starts_with(url, "bambu:///"))
        return url;
    url += "&device=" + device.dev_id;
    url += "&net_ver=" + device.net_ver;
    url += "&dev_ver=" + device.dev_ver;
    url += "&refresh_url=" + refresh_callback_address();
    url += "&cli_id=" + device.cli_id;
    url += "&cli_ver=" + std::string(SLIC3R_VERSION);
    return url;
}

std::string local_user(const BblTransportDeviceInfo& device)
{
    return device.lan_user.empty() ? std::string("bblp") : device.lan_user;
}

std::string local_liveview_url(const BblTransportDeviceInfo& device, bool virtual_camera)
{
    if (device.lan_ip.empty())
        return {};
    const std::string user = local_user(device);
    std::string       url;
    switch (device.media.liveview_local) {
    case BblLiveviewLocal::Local:
        url = "bambu:///local/" + device.lan_ip + ".?port=6000&user=" + user + "&passwd=" + device.lan_passwd;
        break;
    case BblLiveviewLocal::Rtsps:
        url = "bambu:///rtsps___" + user + ":" + device.lan_passwd + "@" + device.lan_ip + "/streaming/live/1?proto=rtsps";
        break;
    case BblLiveviewLocal::Rtsp:
        url = "bambu:///rtsp___" + user + ":" + device.lan_passwd + "@" + device.lan_ip + "/streaming/live/1?proto=rtsp";
        break;
    case BblLiveviewLocal::None:
    case BblLiveviewLocal::Disable:
    default:
        return {};
    }
    return append_local_common(std::move(url), device, virtual_camera);
}

bool liveview_local_active(BblLiveviewLocal value)
{
    return value == BblLiveviewLocal::Local || value == BblLiveviewLocal::Rtsps || value == BblLiveviewLocal::Rtsp;
}

bool legacy_series_o_remote_none(const BblTransportDeviceInfo& device)
{
    if (device.model_id.empty())
        return false;
    return DevPrinterConfigUtil::get_printer_series_str(device.model_id) == "series_o" &&
           BBLNetworkPlugin::instance().use_legacy_network();
}

PrinterEndpointPlan immediate_plan(PrinterEndpointState state, std::string message, int error, std::string url = {})
{
    PrinterEndpointPlan plan;
    plan.state = state;
    plan.resolve = [state, message = std::move(message), error, url = std::move(url)](PrinterEndpointDone done) {
        if (!done)
            return;
        PrinterEndpointResult result;
        result.state   = state;
        result.url     = url;
        result.message = message;
        result.error   = error;
        done(std::move(result));
    };
    return plan;
}

} // namespace

BblMediaTransport bbl_media_transport_from_print_state(const nlohmann::json* raw_print, const nlohmann::json* profile_print)
{
    BblMediaTransport out;
    const nlohmann::json* raw_ipcam     = print_ipcam(raw_print);
    const nlohmann::json* profile_ipcam = print_ipcam(profile_print);

    out.liveview_local = parse_liveview_local(
        ipcam_string(raw_ipcam, profile_ipcam, "liveview", "local").value_or("none"));
    // rtsp_url is a raw-only override of the local live-view transport.
    if (raw_ipcam) {
        if (const auto rtsp_url = json_string(*raw_ipcam, "rtsp_url")) {
            if (rtsp_url->empty())
                out.liveview_local = BblLiveviewLocal::None;
            else if (*rtsp_url == "disable")
                out.liveview_local = BblLiveviewLocal::Disable;
            else if (rtsp_url->rfind("rtsps", 0) == 0)
                out.liveview_local = BblLiveviewLocal::Rtsps;
            else
                out.liveview_local = BblLiveviewLocal::Rtsp;
        }
    }

    out.liveview_remote = parse_remote(ipcam_string(raw_ipcam, profile_ipcam, "liveview", "remote").value_or("none"));
    out.file_local      = ipcam_string(raw_ipcam, profile_ipcam, "file", "local").value_or("none") == "local"
                              ? BblFileLocal::Local
                              : BblFileLocal::None;
    out.file_remote = parse_remote(ipcam_string(raw_ipcam, profile_ipcam, "file", "remote").value_or("none"));
    out.model_download = ipcam_model_download(raw_ipcam, profile_ipcam).value_or("disabled") == "enabled";

    bool support_agora = false;
    std::optional<bool> upload;
    if (raw_print) {
        if (const auto fun = json_hex_bit(*raw_print, "fun", 1); fun && *fun)
            support_agora = true;
        upload = json_bool(*raw_print, "support_brtc");
        if (!upload)
            upload = json_hex_bit(*raw_print, "fun", 31);
    }
    if (!upload && profile_print)
        upload = json_bool(*profile_print, "support_brtc");
    out.upload = upload.value_or(false);

    // Promote the Agora tunnel without mutating the snapshot through the getters.
    if (support_agora) {
        out.liveview_remote = promote_remote(out.liveview_remote, true);
        out.file_remote     = promote_remote(out.file_remote, true);
    }

    const auto internal_storage = [&](const nlohmann::json* object) -> std::optional<bool> {
        if (!object)
            return std::nullopt;
        if (const auto value = json_bool(*object, "support_internal_storage_print"))
            return value;
        if (const auto fun2 = json_hex_bit(*object, "fun2", 0))
            return *fun2;
        return std::nullopt;
    };
    if (const auto raw = internal_storage(raw_print); raw)
        out.internal_storage = *raw;
    else if (const auto profile_value = internal_storage(profile_print); profile_value)
        out.internal_storage = *profile_value;

    return out;
}

struct BBLPrinterTransport::Impl
{
    Impl(std::shared_ptr<BambuToOpcpAdapter> adapter_in, BBLPrinterTransport::AccessCodeFn access_code_in)
        : adapter(std::move(adapter_in))
        , access_code(std::move(access_code_in))
    {}

    std::shared_ptr<BambuToOpcpAdapter>          adapter;
    BBLPrinterTransport::AccessCodeFn            access_code;
    mutable std::mutex                  mutex;
    std::shared_ptr<ICloudServiceAgent> cloud;

    std::shared_ptr<ICloudServiceAgent> cloud_agent() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return cloud;
    }

    std::string access_code_for(const std::string& dev_id) const
    {
        return access_code ? access_code(dev_id) : std::string();
    }
};

BBLPrinterTransport::BBLPrinterTransport(std::shared_ptr<BambuToOpcpAdapter> adapter, AccessCodeFn access_code)
    : m_impl(std::make_shared<Impl>(std::move(adapter), std::move(access_code)))
{
}

BBLPrinterTransport::~BBLPrinterTransport() = default;

void BBLPrinterTransport::set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud)
{
    if (!m_impl)
        return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->cloud = std::move(cloud);
}

BblMediaTransport BBLPrinterTransport::media_transport(const std::string& dev_id) const
{
    if (!m_impl)
        return {};
    const PrintStateView state = load_print_state(m_impl->adapter, dev_id);
    return bbl_media_transport_from_print_state(state.raw_print(), state.profile_print());
}

BblTransportDeviceInfo BBLPrinterTransport::device_info(const PrinterTransportContext& context) const
{
    BblTransportDeviceInfo device;
    device.dev_id   = context.dev_id;
    device.model_id = context.model_id;
    device.lan_ip   = context.lan_ip;
    device.lan_mode = context.lan_mode;
    device.ready    = context.ready;

    const PrintStateView state = m_impl ? load_print_state(m_impl->adapter, context.dev_id) : PrintStateView{};
    if (device.model_id.empty() && state.raw_print())
        device.model_id = json_string(*state.raw_print(), "printer_type").value_or("");

    NetworkAgent* network = wxTheApp ? GUI::wxGetApp().getAgent() : nullptr;
    device.lan_user = network ? network->default_lan_username() : std::string();
    if (device.lan_user.empty())
        device.lan_user = "bblp";
    device.net_ver = network ? network->get_version() : "";
    device.cli_id = wxTheApp && GUI::wxGetApp().app_config ? GUI::wxGetApp().app_config->get("slicer_uuid") : std::string();
    device.camera_exists = state_has_camera(state);

    if (wxTheApp) {
        auto* devices = GUI::wxGetApp().getDeviceManager();
        auto* obj     = devices ? devices->get_my_machine(context.dev_id) : nullptr;
        if (obj) {
            if (device.model_id.empty())
                device.model_id = obj->printer_type;
            device.dev_ver       = obj->get_ota_version();
            device.lan_mode      = obj->is_lan_mode_printer();
            const std::string ip = obj->get_dev_ip();
            if (!ip.empty())
                device.lan_ip = ip;
            device.lan_passwd    = obj->get_access_code();
            device.device_busy   = obj->is_camera_busy_off();
            device.camera_exists = obj->has_ipcam;
            device.ready         = obj->is_info_ready() && obj->m_push_count > 0;
        }
    }
    if (device.lan_passwd.empty() && m_impl)
        device.lan_passwd = m_impl->access_code_for(context.dev_id);
    device.media = media_transport(context.dev_id);
    return device;
}

BblFileRoute bbl_file_route(const BblTransportDeviceInfo& device)
{
    const bool local  = device.media.file_local == BblFileLocal::Local;
    const bool remote = device.media.file_remote != BblTransportRemote::None;
    if (!local && !remote)
        return {PrinterEndpointState::Unsupported,
                _u8L("Browsing file in storage is not supported in current firmware. Please update the printer firmware.")};
    if (device.device_busy)
        return {PrinterEndpointState::Busy,
                _u8L("The printer is currently busy downloading. Please try again after it finishes.")};
    if ((device.lan_mode || !remote) && local && !device.lan_ip.empty())
        return {PrinterEndpointState::Local, {}};
    if (!remote && local)
        return {PrinterEndpointState::AddressRequired, _u8L("Please enter the IP of the printer to connect.")};
    if (device.lan_mode)
        return {PrinterEndpointState::LanOnlyUnavailable,
                _u8L("Browsing file in storage is not supported in LAN Only Mode.")};
    return {PrinterEndpointState::Remote, {}};
}

std::string BBLPrinterTransport::file_connection_status(const BblTransportDeviceInfo& device) const
{
    return bbl_file_route(device).status;
}

std::string BBLPrinterTransport::local_file_url(const BblTransportDeviceInfo& device) const
{
    if (device.media.file_local != BblFileLocal::Local || device.lan_ip.empty())
        return {};
    std::string url = "bambu:///local/" + device.lan_ip + ".?port=6000&user=" + local_user(device) +
                      "&passwd=" + device.lan_passwd;
    return append_local_common(std::move(url), device, false);
}

std::string BBLPrinterTransport::local_upload_url(const BblTransportDeviceInfo& device) const
{
    if (device.lan_ip.empty() || device.lan_passwd.empty())
        return {};
    // Upload keeps the legacy punctuation: no dot or slash before ?port=6000.
    return "bambu:///local/" + device.lan_ip + "?port=6000&user=" + local_user(device) + "&passwd=" + device.lan_passwd;
}

std::string BBLPrinterTransport::remote_protocol_json(BblTransportRemote protocol)
{
    switch (protocol) {
    case BblTransportRemote::Tutk: return "\"tutk\"";
    case BblTransportRemote::Agora: return "\"agora\"";
    case BblTransportRemote::TutkAgora: return "\"tutk\",\"agora\"";
    case BblTransportRemote::None:
    default: return "";
    }
}

void BBLPrinterTransport::resolve_remote_endpoint(const BblTransportDeviceInfo& device, BblTransportRemote protocol,
                                                  BblRemoteResolutionFn done) const
{
    resolve_remote_impl(m_impl, device, protocol, std::move(done));
}

void BBLPrinterTransport::resolve_remote_impl(std::shared_ptr<Impl> impl, const BblTransportDeviceInfo& device,
                                              BblTransportRemote protocol, BblRemoteResolutionFn done)
{
    if (!done)
        return;
    if (protocol == BblTransportRemote::None || device.dev_id.empty()) {
        BblRemoteResolution result;
        result.message = _u8L("Connection Failed. Please check the network and try again");
        result.error   = BAMBU_NETWORK_ERR_CONNECT_FAILED;
        done(std::move(result));
        return;
    }

    auto once = std::make_shared<std::once_flag>();
    auto finish = [device, done, once](std::string raw) {
        std::call_once(*once, [device, done, raw = std::move(raw)]() {
            BblRemoteResolution result;
            if (boost::algorithm::starts_with(raw, "bambu:///")) {
                const std::string url = append_remote_common(raw, device);
                BOOST_LOG_TRIVIAL(info) << "BBLPrinterTransport: camera_url: " << redact_url_for_log(url);
                result.ok  = true;
                result.url = url;
            } else {
                int code = 0;
                if (raw.size() >= 3 && raw.back() == ']') {
                    const std::size_t bracket = raw.find_last_of('[');
                    if (bracket != std::string::npos && bracket + 1 < raw.size()) {
                        try {
                            code = std::stoi(raw.substr(bracket + 1, raw.size() - bracket - 2));
                        } catch (...) {
                            code = 0;
                        }
                    }
                }
                result.message = _u8L("Connection Failed. Please check the network and try again");
                if (code > 0)
                    code = -code;
                else if (code == 0)
                    code = BAMBU_NETWORK_ERR_CONNECT_FAILED;
                result.error = code;
            }
            done(std::move(result));
        });
    };

    const std::string request = device.dev_id + "|" + device.dev_ver + "|" + remote_protocol_json(protocol);
    const auto        cloud    = impl ? impl->cloud_agent() : nullptr;
    if (cloud) {
        const int rc = cloud->get_camera_url(request, finish);
        if (rc != BAMBU_NETWORK_SUCCESS) {
            BOOST_LOG_TRIVIAL(warning) << "BBLPrinterTransport: camera_url dispatch failed: " << rc;
            finish(std::string());
        }
        return;
    }
    if (wxTheApp && wxIsMainThread()) {
        NetworkAgent* network = GUI::wxGetApp().getAgent();
        if (network) {
            const int rc = network->get_camera_url(request, finish, GUI::wxGetApp().get_printer_cloud_provider());
            if (rc != BAMBU_NETWORK_SUCCESS) {
                BOOST_LOG_TRIVIAL(warning) << "BBLPrinterTransport: camera_url dispatch failed: " << rc;
                finish(std::string());
            }
            return;
        }
    }
    finish(std::string());
}

PrinterEndpointPlan BBLPrinterTransport::plan_endpoint(const PrinterTransportContext& context, PrinterEndpointUse use)
{
    const BblTransportDeviceInfo device = device_info(context);

    if (use == PrinterEndpointUse::FileBrowser) {
        const BblFileRoute route = bbl_file_route(device);
        switch (route.state) {
        case PrinterEndpointState::Local:
            if (std::string url = local_file_url(device); !url.empty())
                return immediate_plan(PrinterEndpointState::Local, {}, 0, std::move(url));
            // Preserve the old fall-through if no local URL could be built for a local route.
            if (device.media.file_remote == BblTransportRemote::None && device.media.file_local == BblFileLocal::Local)
                return immediate_plan(PrinterEndpointState::AddressRequired,
                                      _u8L("Please enter the IP of the printer to connect."), 0);
            if (device.lan_mode)
                return immediate_plan(PrinterEndpointState::LanOnlyUnavailable,
                                      _u8L("Browsing file in storage is not supported in LAN Only Mode."), 0);
            if (device.media.file_remote == BblTransportRemote::None)
                return immediate_plan(PrinterEndpointState::Unsupported, route.status, 0);
            break;
        case PrinterEndpointState::Remote:
            break;
        case PrinterEndpointState::Unsupported:
        case PrinterEndpointState::Busy:
        case PrinterEndpointState::AddressRequired:
        case PrinterEndpointState::LanOnlyUnavailable:
        case PrinterEndpointState::Disabled:
        default:
            return immediate_plan(route.state, route.status, 0);
        }

        PrinterEndpointPlan plan;
        plan.state = PrinterEndpointState::Remote;
        plan.resolve = [impl = m_impl, device, protocol = device.media.file_remote](PrinterEndpointDone done) {
            BBLPrinterTransport::resolve_remote_impl(impl, device, protocol, [done](BblRemoteResolution resolution) {
                if (!done)
                    return;
                PrinterEndpointResult result;
                result.state   = PrinterEndpointState::Remote;
                result.url     = resolution.ok ? resolution.url : std::string();
                result.message = resolution.message;
                result.error   = resolution.error;
                done(std::move(result));
            });
        };
        return plan;
    }

    const bool virtual_camera = use == PrinterEndpointUse::VirtualCamera;
    if (!virtual_camera) {
        if (!device.ready)
            return immediate_plan(PrinterEndpointState::Disabled, _u8L("Please confirm if the printer is connected."), 0);
        if (!device.camera_exists)
            return immediate_plan(PrinterEndpointState::Unsupported, _u8L("Printer camera is malfunctioning."), 0);
        if (device.device_busy)
            return immediate_plan(PrinterEndpointState::Busy,
                                  _u8L("The printer is currently busy downloading. Please try again after it finishes."), 0);
    }

    BblTransportRemote remote = device.media.liveview_remote;
    if (legacy_series_o_remote_none(device))
        remote = BblTransportRemote::None;
    const BblLiveviewLocal local_proto  = device.media.liveview_local;
    const bool             local_active = liveview_local_active(local_proto);
    const bool             local_selected = local_active && (device.lan_mode || remote == BblTransportRemote::None) &&
                                            !device.lan_ip.empty();
    if (local_selected) {
        if (std::string url = local_liveview_url(device, virtual_camera); !url.empty())
            return immediate_plan(PrinterEndpointState::Local, {}, 0, std::move(url));
    }

    if (!local_active && (device.lan_mode || remote == BblTransportRemote::None)) {
        if (local_proto == BblLiveviewLocal::Disable)
            return immediate_plan(PrinterEndpointState::Disabled,
                                  _u8L("LAN Only Liveview is off. Please turn on the liveview on printer screen."), 0);
        return immediate_plan(PrinterEndpointState::Unsupported,
                              _u8L("A problem occurred. Please update the printer firmware and try again."), 0);
    }
    if (remote == BblTransportRemote::None) {
        if (local_active)
            return immediate_plan(PrinterEndpointState::AddressRequired, _u8L("Please enter the IP of the printer to connect."), -1);
        return immediate_plan(PrinterEndpointState::Unsupported,
                              _u8L("A problem occurred. Please update the printer firmware and try again."), 0);
    }

    PrinterEndpointPlan plan;
    plan.state = PrinterEndpointState::Remote;
    plan.resolve = [impl = m_impl, device, remote](PrinterEndpointDone done) {
        BBLPrinterTransport::resolve_remote_impl(impl, device, remote, [done](BblRemoteResolution resolution) {
            if (!done)
                return;
            PrinterEndpointResult result;
            result.state   = PrinterEndpointState::Remote;
            result.url     = resolution.ok ? resolution.url : std::string();
            result.message = resolution.message;
            result.error   = resolution.error;
            done(std::move(result));
        });
    };
    return plan;
}

} // namespace Slic3r
