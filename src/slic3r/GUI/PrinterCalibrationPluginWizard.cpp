#include "PrinterCalibrationPluginWizard.hpp"

#include "CalibrationWizardPage.hpp"
#include "DeviceManager.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "WebPanel.hpp"
#include "Widgets/WebHosting.hpp"

#include "slic3r/GUI/Operations/PrinterOps.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/plugin/PluginManager.hpp"

#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/thread.h>
#include <wx/uri.h>
#include <wx/webview.h>

namespace Slic3r { namespace GUI {
namespace {

// WebView2's NavigateToString accepts at most 2 MB including host-injected bridge content. The
// plugin's own HTML is limited to 1 MiB by PrinterCalibrationPluginCapability; this leaves headroom
// for the injected CSP, bridge script and snapshot and guards the final document on every backend.
constexpr std::size_t max_printer_calibration_injected_page_bytes = 2 * 1024 * 1024 - 1;

nlohmann::json temperature_snapshot(const Ops::Temperature& temperature)
{
    nlohmann::json out = {{"current", nullptr}, {"target", nullptr}};
    if (temperature.current.has_value())
        out["current"] = *temperature.current;
    if (temperature.target.has_value())
        out["target"] = *temperature.target;
    return out;
}

// The sanitized state a printer calibration page may see. It deliberately omits the printer's
// name, serial, address, credentials, current filename, raw agent JSON and all live pointers.
nlohmann::json make_printer_snapshot(MachineObject* printer)
{
    nlohmann::json snapshot = {
        {"connected", false},
        {"online", false},
        {"ready", false},
        {"busy", false},
        {"agent", ""},
        {"model_id", ""},
        {"connection", ""},
        {"state", ""},
        {"stage", 0},
        {"progress", 0},
        {"layer", 0},
        {"total_layers", 0},
        {"temperatures",
         {{"nozzles", nlohmann::json::array()}, {"bed", temperature_snapshot(Ops::Temperature{})},
          {"chamber", temperature_snapshot(Ops::Temperature{})}}},
        {"support",
         {{"pa_calibration", false},
          {"flow_calibration", false},
          {"auto_recovery_step_loss", false},
          {"motor_noise_calibration", false},
          {"layer_num", false},
          {"ams", false},
          {"multi_extruder", false}}},
    };
    if (printer == nullptr)
        return snapshot;

    snapshot["connected"] = printer->is_connected();
    snapshot["online"]    = printer->is_online();
    snapshot["ready"]     = printer->is_info_ready();
    snapshot["busy"]      = printer->is_in_printing();
    snapshot["agent"]     = printer->printer_agent_id;
    // Agent ids other than Bambu fill printer_type with a placeholder, so only Bambu's model id is
    // reliable (the same rule as orca.host.selected_printer()).
    const bool bambu = printer->printer_agent_id == BBL_PRINTER_AGENT_ID;
    snapshot["model_id"]   = bambu ? printer->printer_type : std::string();
    snapshot["connection"] = printer->connection_type();
    snapshot["state"]      = printer->print_status;
    snapshot["stage"]      = printer->mc_print_stage;
    snapshot["progress"]   = printer->mc_print_percent;
    snapshot["layer"]      = printer->curr_layer;
    snapshot["total_layers"] = printer->total_layers;

    if (const std::optional<Ops::PrinterStatus> status = Ops::printer_status(printer)) {
        snapshot["online"]       = status->online;
        snapshot["state"]        = status->state;
        snapshot["stage"]        = status->stage;
        snapshot["progress"]     = status->percent;
        snapshot["layer"]        = status->layer;
        snapshot["total_layers"] = status->total_layers;
        nlohmann::json nozzles   = nlohmann::json::array();
        for (const Ops::Temperature& nozzle : status->nozzles)
            nozzles.push_back(temperature_snapshot(nozzle));
        snapshot["temperatures"]["nozzles"] = std::move(nozzles);
        snapshot["temperatures"]["bed"]     = temperature_snapshot(status->bed);
        snapshot["temperatures"]["chamber"] = temperature_snapshot(status->chamber);
    }

    snapshot["support"]["pa_calibration"]          = printer->is_support_pa_calibration;
    snapshot["support"]["flow_calibration"]        = printer->is_support_flow_calibration;
    snapshot["support"]["auto_recovery_step_loss"] = printer->is_support_auto_recovery_step_loss;
    snapshot["support"]["motor_noise_calibration"] = printer->is_support_motor_noise_cali;
    snapshot["support"]["layer_num"]               = printer->is_support_layer_num;
    snapshot["support"]["ams"]                     = printer->HasAms();
    snapshot["support"]["multi_extruder"]          = printer->is_multi_extruders();
    return snapshot;
}

MachineObject* safe_connected_printer()
{
    if (!wxIsMainThread() || dynamic_cast<GUI_App*>(wxTheApp) == nullptr)
        return nullptr;
    return Ops::connected_printer();
}

std::string observed_json(const nlohmann::json& value)
{
    std::string text = value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    // A string value may contain "</script>", which would end the inline script early.
    for (std::size_t at = text.find("</"); at != std::string::npos; at = text.find("</", at + 1))
        text.insert(at + 1, "\\");
    return text;
}

std::string html_escape(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += c; break;
        }
    }
    return out;
}

// Whether `url` names a document this host is allowed to render and bridge to. Only the bundled
// bootstrap page and the hosted SetPage content base are accepted; external links, remote frames
// and substituted error pages are rejected. The raw fragment is stripped before decoding so an
// encoded '#' in a resource path is not mistaken for a fragment; file URLs are decoded exactly
// once, matching WebHosting::is_content_url()'s comparison, and invalid UTF-8 decoding rejects.
bool is_printer_calibration_document_url(const wxString& url)
{
    const wxString raw = url.BeforeFirst('#');
    if (raw.empty() || raw.CmpNoCase("about:blank") == 0)
        return true;
    if (raw.length() < 5 || raw.Left(5).CmpNoCase("file:") != 0)
        return false;
    // Reject an encoded NUL explicitly: wxURI::Unescape() uses NUL-terminated buffers, so a decoded
    // %00 would truncate or empty the comparison string and fail open.
    for (std::size_t i = 0; i + 2 < raw.length(); ++i) {
        if (raw[i] == '%' && raw[i + 1] == '0' && raw[i + 2] == '0')
            return false;
    }
    // Normalize only the scheme so uppercase FILE: URLs compare, while keeping path case intact.
    const wxString normalized_raw = wxString("file:") + raw.Mid(5);
    const wxString decoded = wxURI::Unescape(normalized_raw);
    if (decoded.empty())
        return false;

    const wxString content_base = wxURI::Unescape(web_hosting::content_base_url().BeforeFirst('#'));
    const wxString bootstrap    = wxURI::Unescape(web_hosting::bootstrap_url().BeforeFirst('#'));
    if (content_base.empty() || bootstrap.empty())
        return false;
    return decoded == content_base || decoded == bootstrap;
}

std::string error_document(const std::string& error)
{
    const std::string message = error.empty() ? _u8L("The printer calibration plugin is unavailable.") : error;
    return "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head>"
           "<body style=\"padding:24px;font-family:var(--orca-font,system-ui,sans-serif);"
           "color:var(--orca-fg,#222);background:var(--orca-bg,#fff);\">"
           "<p>" +
           html_escape(message) +
           "</p></body></html>";
}

// The printer calibration page contract is self-contained HTML. Restrict it to inline scripts and
// styles plus data/blob resources, and forbid network connections, subframes and navigation.
constexpr char PRINTER_CALIBRATION_CSP[] =
    "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
    "img-src data: blob:; font-src data:; media-src data: blob:; connect-src 'none'; "
    "frame-src 'none'; worker-src 'none'; object-src 'none'; base-uri 'none'; form-action 'none'";

char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool is_html_tag_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ':' || c == '-' || c == '_';
}

// Inserts head content at the earliest safe point in the actual document: inside a real <head>,
// after the real <html> start tag, or immediately after leading BOM/whitespace/doctype and simple
// well-formed comments before any plugin-controlled title/script/style/text/body/comment or other
// content. Ambiguous comments (<!-->, <!--->, empty/extra-dash forms, --!>, nested --, unclosed)
// stop scanning and get the preamble injected before them.
std::string inject_head_content(std::string html, const std::string& head_content)
{
    const std::string head_block = "<head>" + head_content + "</head>";
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; };
    const auto starts_with_ci = [&html](std::size_t at, const char* prefix) -> bool {
        const std::size_t length = std::strlen(prefix);
        if (at + length > html.size())
            return false;
        for (std::size_t i = 0; i < length; ++i)
            if (ascii_lower(html[at + i]) != prefix[i])
                return false;
        return true;
    };
    // Strict start-tag parser for <html>/<head>: balanced quoted values, well-formed unquoted
    // values and boolean attributes only. Returns past '>' or npos on any ambiguity/malformed syntax.
    const auto simple_tag_end = [&html, &is_space](std::size_t name_end) -> std::size_t {
        std::size_t pos = name_end;
        while (true) {
            while (pos < html.size() && is_space(html[pos]))
                ++pos;
            if (pos >= html.size())
                return std::string::npos;
            const char c = html[pos];
            if (c == '>')
                return pos + 1;
            if (c == '/') {
                if (pos + 1 < html.size() && html[pos + 1] == '>')
                    return pos + 2;
                return std::string::npos;
            }
            if (c == '<' || c == '=' || c == '"' || c == '\'')
                return std::string::npos;

            const std::size_t attr_begin = pos;
            while (pos < html.size()) {
                const char a = html[pos];
                if (is_space(a) || a == '>' || a == '/' || a == '=' || a == '"' || a == '\'' || a == '<')
                    break;
                ++pos;
            }
            if (pos == attr_begin)
                return std::string::npos;
            while (pos < html.size() && is_space(html[pos]))
                ++pos;
            if (pos < html.size() && html[pos] == '=') {
                ++pos;
                while (pos < html.size() && is_space(html[pos]))
                    ++pos;
                if (pos >= html.size())
                    return std::string::npos;
                const char value_start = html[pos];
                if (value_start == '"' || value_start == '\'') {
                    const char        quote = value_start;
                    bool              closed = false;
                    ++pos;
                    while (pos < html.size()) {
                        const char q = html[pos++];
                        if (q == '<')
                            return std::string::npos;
                        if (q == quote) {
                            closed = true;
                            break;
                        }
                    }
                    if (!closed)
                        return std::string::npos;
                    if (pos < html.size() && !is_space(html[pos]) && html[pos] != '>' && html[pos] != '/')
                        return std::string::npos;
                } else {
                    if (value_start == '<' || value_start == '"' || value_start == '\'' || value_start == '=' ||
                        value_start == '`' || value_start == '>' || value_start == '/')
                        return std::string::npos;
                    const std::size_t value_begin = pos;
                    while (pos < html.size() && !is_space(html[pos]) && html[pos] != '>') {
                        const char u = html[pos];
                        if (u == '"' || u == '\'' || u == '=' || u == '<' || u == '`' || u == '/')
                            return std::string::npos;
                        ++pos;
                    }
                    if (pos == value_begin)
                        return std::string::npos;
                }
            }
        }
    };
    // Only a simple leading <!DOCTYPE html> form is trusted; quoted/complex/malformed doctypes stop
    // scanning and receive the preamble before them.
    const auto simple_doctype_end = [&html, &is_space, &starts_with_ci](std::size_t start) -> std::size_t {
        if (!starts_with_ci(start, "<!doctype"))
            return std::string::npos;
        std::size_t pos = start + 9;
        if (pos >= html.size() || !is_space(html[pos]))
            return std::string::npos;
        while (pos < html.size() && is_space(html[pos]))
            ++pos;
        if (!starts_with_ci(pos, "html"))
            return std::string::npos;
        pos += 4;
        while (pos < html.size() && is_space(html[pos]))
            ++pos;
        if (pos < html.size() && html[pos] == '>')
            return pos + 1;
        return std::string::npos;
    };
    // Returns past the terminator only for a simple well-formed comment with non-empty content,
    // no double-dash ("--") sequence in its body and a single normal "-->" terminator. Everything
    // else is ambiguous.
    const auto simple_comment_end = [&html](std::size_t start) -> std::size_t {
        const std::size_t content_begin = start + 4;
        const std::size_t end           = html.find("-->", content_begin);
        if (end == std::string::npos || end == content_begin)
            return std::string::npos;
        const char first = html[content_begin];
        if (first == '>' || first == '-')
            return std::string::npos;
        // The first "--" in the remainder must be the start of the terminator itself.
        if (html.find("--", content_begin) != end)
            return std::string::npos;
        return end + 3;
    };

    std::size_t document_start = 0;
    if (html.size() >= 3 && static_cast<unsigned char>(html[0]) == 0xEF && static_cast<unsigned char>(html[1]) == 0xBB &&
        static_cast<unsigned char>(html[2]) == 0xBF)
        document_start = 3;
    while (document_start < html.size()) {
        const char c = html[document_start];
        if (is_space(c)) {
            ++document_start;
            continue;
        }
        if (html.compare(document_start, 4, "<!--") == 0) {
            const std::size_t end = simple_comment_end(document_start);
            if (end == std::string::npos)
                break;
            document_start = end;
            continue;
        }
        if (starts_with_ci(document_start, "<!doctype")) {
            const std::size_t end = simple_doctype_end(document_start);
            if (end == std::string::npos)
                break;
            document_start = end;
            continue;
        }
        break;
    }

    std::size_t html_insert = std::string::npos;
    const auto insert_preamble = [&]() {
        html.insert(html_insert != std::string::npos ? html_insert : document_start, head_block);
        return html;
    };

    for (std::size_t at = document_start; at < html.size();) {
        const std::size_t lt = html.find('<', at);
        if (lt == std::string::npos)
            break;
        for (std::size_t i = at; i < lt; ++i)
            if (!is_space(html[i]))
                return insert_preamble();

        if (html.compare(lt, 4, "<!--") == 0) {
            const std::size_t end = simple_comment_end(lt);
            if (end == std::string::npos)
                return insert_preamble();
            at = end;
            continue;
        }
        if (lt + 1 < html.size() && (html[lt + 1] == '!' || html[lt + 1] == '?'))
            return insert_preamble();
        if (lt + 1 >= html.size() || !std::isalpha(static_cast<unsigned char>(html[lt + 1])))
            return insert_preamble();

        std::size_t name_end = lt + 1;
        while (name_end < html.size() && is_html_tag_name_char(html[name_end]))
            ++name_end;
        if (name_end >= html.size())
            return insert_preamble();
        const char delimiter = html[name_end];
        if (delimiter != '>' && delimiter != '/' && !is_space(delimiter))
            return insert_preamble();
        std::string name;
        name.reserve(name_end - (lt + 1));
        for (std::size_t i = lt + 1; i < name_end; ++i)
            name.push_back(ascii_lower(html[i]));

        const std::size_t tag_end = simple_tag_end(name_end);
        if (tag_end == std::string::npos)
            return insert_preamble();
        if (name == "head") {
            html.insert(tag_end, head_content);
            return html;
        }
        if (name == "html") {
            if (html_insert == std::string::npos)
                html_insert = tag_end;
            at = tag_end;
            continue;
        }
        // Any other start tag before <head> is plugin-controlled content (title, script, style,
        // link, body, element...). Put the preamble before it so CSP/bridge always win the race.
        return insert_preamble();
    }

    return insert_preamble();
}

std::string inject_printer_bridge(std::string html, const nlohmann::json& snapshot)
{
    // Wire-protocol tokens in this script and the host message handler are literal identifiers and
    // must never be translated (printer_calibration.*, window.orca*, onPrinter, onMessage).
    std::string script = "<script>(function () {\n"
                         "  window.orcaPrinterCalibration = { api: 1, printer: " +
                         observed_json(snapshot) +
                         " };\n"
                         "  var state = window.orcaPrinterCalibration;\n"
                         "  state._printerHandlers = [];\n"
                         "  state.onPrinter = function (callback) {\n"
                         "    if (typeof callback !== 'function') return;\n"
                         "    state._printerHandlers.push(callback);\n"
                         "    try { callback(state.printer); } catch (e) {}\n"
                         "  };\n"
                         "  function handle(data) {\n"
                         "    if (!data || typeof data !== 'object' || data.type !== 'printer_calibration.printer') return;\n"
                         "    if (!Object.prototype.hasOwnProperty.call(data, 'printer')) return;\n"
                         "    state.printer = data.printer;\n"
                         "    for (var i = 0; i < state._printerHandlers.length; i++) {\n"
                         "      try { state._printerHandlers[i](state.printer); } catch (e) {}\n"
                         "    }\n"
                         "  }\n"
                         "  var attempts = 0;\n"
                         "  function register() {\n"
                         "    if (window.orca && typeof window.orca.onMessage === 'function') {\n"
                         "      window.orca.onMessage(handle);\n"
                         "      return;\n"
                         "    }\n"
                         "    if (++attempts < 100) window.setTimeout(register, 25);\n"
                         "  }\n"
                         "  register();\n"
                         "})();</script>";
    const std::string meta = "<meta http-equiv=\"Content-Security-Policy\" content=\"" +
                             std::string(PRINTER_CALIBRATION_CSP) + "\">";
    return inject_head_content(std::move(html), meta + script);
}

} // namespace

std::string build_printer_calibration_page(std::string plugin_html, const nlohmann::json& snapshot)
{
    return inject_printer_bridge(std::move(plugin_html), snapshot);
}

bool printer_calibration_navigation_allowed(const wxString& url)
{
    return is_printer_calibration_document_url(url);
}

class PrinterCalibrationPluginWebPanel;

class PrinterCalibrationPluginPage final : public CalibrationWizardPage
{
public:
    PrinterCalibrationPluginPage(wxWindow* parent, PrinterCalibrationPluginWizard* wizard);
    ~PrinterCalibrationPluginPage() override;

    void msw_rescale() override;
    void on_sys_color_changed() override;
    bool Show(bool show = true) override;

    void on_activated();
    void push_printer_snapshot(const nlohmann::json& snapshot);
    void schedule_browser_dispose();

    PrinterCalibrationPluginWizard* wizard() const { return m_wizard; }
    const PrinterCalibrationPluginTarget& target() const;
    bool is_retired() const;

private:
    friend class PrinterCalibrationPluginWebPanel;

    void schedule_ensure_browser();
    void ensure_browser();
    void dispose_browser();

    PrinterCalibrationPluginWizard*   m_wizard{nullptr};
    wxBoxSizer*                       m_sizer{nullptr};
    PrinterCalibrationPluginWebPanel* m_web_panel{nullptr};
    bool                              m_browser_created{false};
    bool                              m_ensure_pending{false};
    bool                              m_dispose_pending{false};
    std::shared_ptr<std::atomic<bool>> m_lifetime{std::make_shared<std::atomic<bool>>(true)};
};

class PrinterCalibrationPluginWebPanel final : public WebPanel
{
public:
    PrinterCalibrationPluginWebPanel(wxWindow* parent, PrinterCalibrationPluginPage* page);
    ~PrinterCalibrationPluginWebPanel() override;

    void push_printer_snapshot(const nlohmann::json& snapshot);

protected:
    std::optional<std::string> page_html() override;
    bool                       on_page_message(const std::string& kind, const nlohmann::json& data) override;
    std::size_t                max_raw_page_message_bytes() const override;

private:
    bool dispatch_allowed() const;
    void on_document_loaded(wxWebViewEvent& event);
    void post_json(const nlohmann::json& message);
    void post_error(std::string message);
    void post_response(const nlohmann::json& response);

    PrinterCalibrationPluginPage*       m_page{nullptr};
    nlohmann::json                      m_last_pushed_printer;
    std::optional<nlohmann::json>       m_pending_printer_snapshot;
    bool                                m_has_pushed_printer{false};
    bool                                m_printer_delivery_pending{false};
    std::shared_ptr<std::atomic<bool>>  m_alive{std::make_shared<std::atomic<bool>>(true)};
};

PrinterCalibrationPluginPage::PrinterCalibrationPluginPage(wxWindow* parent, PrinterCalibrationPluginWizard* wizard)
    : CalibrationWizardPage(parent), m_wizard(wizard)
{
    SetBackgroundColour(*wxWHITE);
    SetMinSize(wxSize(GetMinSize().GetWidth(), FromDIP(480)));
    m_sizer = new wxBoxSizer(wxVERTICAL);
    SetSizer(m_sizer);
    Bind(wxEVT_SHOW, [this](wxShowEvent& event) {
        if (event.IsShown())
            schedule_ensure_browser();
        event.Skip();
    });
}

PrinterCalibrationPluginPage::~PrinterCalibrationPluginPage()
{
    m_lifetime->store(false, std::memory_order_release);
    m_web_panel = nullptr;
}

void PrinterCalibrationPluginPage::msw_rescale()
{
    // This page has no native step controls; avoid CalibrationWizardPage's caption/action pointers,
    // which are null here.
    if (m_web_panel != nullptr && !is_retired()) {
        Layout();
        m_web_panel->Refresh();
    }
}

void PrinterCalibrationPluginPage::on_sys_color_changed()
{
    if (m_web_panel != nullptr && !is_retired())
        m_web_panel->Refresh();
}

bool PrinterCalibrationPluginPage::Show(bool show)
{
    const bool result = CalibrationWizardPage::Show(show);
    if (show)
        schedule_ensure_browser();
    else if (is_retired())
        schedule_browser_dispose();
    return result;
}

const PrinterCalibrationPluginTarget& PrinterCalibrationPluginPage::target() const
{
    return m_wizard->target();
}

bool PrinterCalibrationPluginPage::is_retired() const
{
    return m_wizard == nullptr || m_wizard->is_retired();
}

void PrinterCalibrationPluginPage::on_activated()
{
    if (is_retired())
        return;
    if (m_browser_created && m_web_panel != nullptr) {
        if (m_wizard != nullptr)
            m_web_panel->push_printer_snapshot(m_wizard->printer_snapshot());
        return;
    }
    schedule_ensure_browser();
}

void PrinterCalibrationPluginPage::push_printer_snapshot(const nlohmann::json& snapshot)
{
    if (is_retired() || !m_browser_created || m_web_panel == nullptr)
        return;
    m_web_panel->push_printer_snapshot(snapshot);
}

void PrinterCalibrationPluginPage::schedule_ensure_browser()
{
    if (m_browser_created || m_ensure_pending || is_retired())
        return;
    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->is_closing() || PluginManager::instance().is_shutting_down())
        return;
    m_ensure_pending = true;
    const std::shared_ptr<std::atomic<bool>> lifetime = m_lifetime;
    app->CallAfter([this, lifetime] {
        if (!lifetime->load(std::memory_order_acquire))
            return;
        m_ensure_pending = false;
        if (is_retired() || !IsShownOnScreen())
            return;
        GUI_App* current_app = dynamic_cast<GUI_App*>(wxTheApp);
        if (current_app == nullptr || current_app->is_closing() || PluginManager::instance().is_shutting_down())
            return;
        ensure_browser();
    });
}

void PrinterCalibrationPluginPage::ensure_browser()
{
    if (m_browser_created || m_web_panel != nullptr || is_retired())
        return;
    m_web_panel = new PrinterCalibrationPluginWebPanel(this, this);
    m_browser_created = true;
    m_sizer->Add(m_web_panel, 1, wxEXPAND);
    m_sizer->Layout();
    m_web_panel->Layout();
    if (m_wizard != nullptr)
        m_wizard->relayout_for_page();
    else
        Layout();
}

void PrinterCalibrationPluginPage::schedule_browser_dispose()
{
    if (m_dispose_pending || !m_browser_created || m_web_panel == nullptr)
        return;
    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->is_closing())
        return;
    m_dispose_pending = true;
    const std::shared_ptr<std::atomic<bool>> lifetime = m_lifetime;
    app->CallAfter([this, lifetime] {
        if (!lifetime->load(std::memory_order_acquire))
            return;
        m_dispose_pending = false;
        if (!is_retired() || IsShownOnScreen())
            return;
        dispose_browser();
    });
}

void PrinterCalibrationPluginPage::dispose_browser()
{
    m_browser_created = false;
    if (m_web_panel == nullptr)
        return;
    PrinterCalibrationPluginWebPanel* panel = m_web_panel;
    m_web_panel = nullptr;
    if (m_sizer != nullptr)
        m_sizer->Detach(panel);
    panel->Hide();
    panel->Destroy();
}

PrinterCalibrationPluginWebPanel::PrinterCalibrationPluginWebPanel(wxWindow* parent, PrinterCalibrationPluginPage* page)
    : WebPanel(parent, web_hosting::orca_bridge_script()), m_page(page)
{
    SetBackgroundColour(*wxWHITE);
    browser()->Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent& event) { event.Veto(); });
    browser()->Bind(wxEVT_WEBVIEW_NAVIGATING, [](wxWebViewEvent& event) {
        if (!is_printer_calibration_document_url(event.GetURL())) {
            event.Veto();
            return;
        }
        event.Skip();
    });
    browser()->Bind(wxEVT_WEBVIEW_LOADED, &PrinterCalibrationPluginWebPanel::on_document_loaded, this);
}

std::size_t PrinterCalibrationPluginWebPanel::max_raw_page_message_bytes() const
{
    return kPrinterCalibrationMaxEnvelopeBytes;
}

void PrinterCalibrationPluginWebPanel::on_document_loaded(wxWebViewEvent& event)
{
    event.Skip();
    if (event.GetEventType() != wxEVT_WEBVIEW_LOADED || m_page == nullptr || m_page->is_retired())
        return;
    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->is_closing() || PluginManager::instance().is_shutting_down())
        return;
    const std::shared_ptr<std::atomic<bool>> alive = m_alive;
    app->CallAfter([this, alive] {
        if (!alive->load(std::memory_order_acquire))
            return;
        if (!dispatch_allowed())
            return;
        if (!is_printer_calibration_document_url(browser()->GetCurrentURL()))
            return;
        // Edge restores the original SetPage HTML on reload without calling page_html(); discard
        // what we thought was delivered and push the current snapshot to the freshly loaded page.
        m_has_pushed_printer = false;
        m_last_pushed_printer = nullptr;
        m_pending_printer_snapshot.reset();
        m_printer_delivery_pending = false;
        if (m_page->wizard() != nullptr)
            m_page->wizard()->refresh_printer_snapshot(nullptr, true);
    });
}

PrinterCalibrationPluginWebPanel::~PrinterCalibrationPluginWebPanel()
{
    m_alive->store(false, std::memory_order_release);
}

std::optional<std::string> PrinterCalibrationPluginWebPanel::page_html()
{
    if (m_page == nullptr || m_page->is_retired() || !dispatch_allowed())
        return std::nullopt;

    const PrinterCalibrationPluginTarget& target = m_page->target();
    std::string html;
    std::string error;
    if (!load_printer_calibration_ui(target, html, error)) {
        BOOST_LOG_TRIVIAL(error) << "Printer calibration plugin page '" << target.id << "' could not load: " << error;
        return error_document(error);
    }
    if (!dispatch_allowed())
        return std::nullopt;

    nlohmann::json snapshot = m_page->wizard() != nullptr ?
                                  m_page->wizard()->refresh_printer_snapshot(nullptr, false) :
                                  make_printer_snapshot(nullptr);
    m_last_pushed_printer = snapshot;
    m_has_pushed_printer = true;
    m_pending_printer_snapshot.reset();
    m_printer_delivery_pending = false;
    std::string page = build_printer_calibration_page(std::move(html), snapshot);
    if (page.size() > max_printer_calibration_injected_page_bytes) {
        BOOST_LOG_TRIVIAL(error) << "Printer calibration plugin page '" << target.id
                                 << "' is too large to display after host injection";
        return error_document(_u8L("The printer calibration page is too large to display."));
    }
    return page;
}

bool PrinterCalibrationPluginWebPanel::dispatch_allowed() const
{
    if (m_page == nullptr || m_page->is_retired())
        return false;
    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->is_closing())
        return false;
    return !PluginManager::instance().is_shutting_down();
}

bool PrinterCalibrationPluginWebPanel::on_page_message(const std::string& kind, const nlohmann::json& data)
{
    if (kind != "message")
        return false;
    if (m_page == nullptr || m_page->is_retired())
        return true;
    if (!is_printer_calibration_document_url(browser()->GetCurrentURL()))
        return true;
    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->is_closing() || PluginManager::instance().is_shutting_down())
        return true;
    if (!data.is_object()) {
        post_error(_u8L("Malformed printer calibration message: expected a JSON object."));
        return true;
    }
    const auto type = data.find("type");
    if (type == data.end() || !type->is_string() || *type != "printer_calibration.message") {
        // TRN printer_calibration.message is a literal protocol type string and must not be translated.
        post_error(_u8L("Malformed printer calibration message: expected type \"printer_calibration.message\"."));
        return true;
    }
    const auto payload = data.find("data");
    if (payload == data.end()) {
        post_error(_u8L("Malformed printer calibration message: missing data."));
        return true;
    }
    std::string validation_error;
    if (!validate_printer_calibration_message(*payload, validation_error)) {
        post_error(std::move(validation_error));
        return true;
    }

    // Validation above bounds the payload before this copy. Python runs on a clean main-loop turn,
    // not on the WebKit script-message callback stack, so a modal host call from on_message() is safe.
    auto message = std::make_shared<nlohmann::json>(*payload);
    const std::shared_ptr<std::atomic<bool>> alive = m_alive;
    app->CallAfter([this, alive, message]() mutable {
        if (!alive->load(std::memory_order_acquire))
            return;
        if (!dispatch_allowed())
            return;
        if (!is_printer_calibration_document_url(browser()->GetCurrentURL()))
            return;

        nlohmann::json snapshot = m_page->wizard() != nullptr ?
                                      m_page->wizard()->refresh_printer_snapshot(nullptr, false) :
                                      make_printer_snapshot(nullptr);
        nlohmann::json response;
        std::string    error;
        const bool     ok = dispatch_printer_calibration_message(m_page->target(), *message, snapshot, response, error);

        if (!alive->load(std::memory_order_acquire))
            return;
        if (!dispatch_allowed())
            return;
        if (!ok) {
            post_error(error.empty() ? _u8L("The printer calibration plugin failed.") : std::move(error));
            return;
        }
        post_response(response);
    });
    return true;
}

void PrinterCalibrationPluginWebPanel::push_printer_snapshot(const nlohmann::json& snapshot)
{
    if (m_page == nullptr || m_page->is_retired() || !m_page->IsShownOnScreen())
        return;
    if (m_has_pushed_printer && snapshot == m_last_pushed_printer) {
        m_pending_printer_snapshot.reset();
        return;
    }
    if (m_pending_printer_snapshot.has_value() && *m_pending_printer_snapshot == snapshot)
        return;
    m_pending_printer_snapshot = snapshot;
    if (m_printer_delivery_pending)
        return;

    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->is_closing() || PluginManager::instance().is_shutting_down()) {
        m_pending_printer_snapshot.reset();
        return;
    }
    m_printer_delivery_pending = true;
    const std::shared_ptr<std::atomic<bool>> alive = m_alive;
    app->CallAfter([this, alive] {
        if (!alive->load(std::memory_order_acquire))
            return;
        m_printer_delivery_pending = false;
        if (!dispatch_allowed()) {
            m_pending_printer_snapshot.reset();
            return;
        }
        if (!m_pending_printer_snapshot.has_value())
            return;
        if (!m_page->IsShownOnScreen() || !is_printer_calibration_document_url(browser()->GetCurrentURL())) {
            m_pending_printer_snapshot.reset();
            return;
        }
        nlohmann::json delivered = std::move(*m_pending_printer_snapshot);
        m_pending_printer_snapshot.reset();
        if (m_has_pushed_printer && delivered == m_last_pushed_printer)
            return;
        const std::string text = nlohmann::json{{"type", "printer_calibration.printer"}, {"printer", delivered}}.dump(
            -1, ' ', false, nlohmann::json::error_handler_t::replace);
        if (post_to_page(text)) {
            m_last_pushed_printer = std::move(delivered);
            m_has_pushed_printer = true;
        }
    });
}

void PrinterCalibrationPluginWebPanel::post_json(const nlohmann::json& message)
{
    if (!m_alive->load(std::memory_order_acquire) || !dispatch_allowed())
        return;
    GUI_App* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (app == nullptr || app->is_closing())
        return;
    std::string text = message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    const std::shared_ptr<std::atomic<bool>> alive = m_alive;
    app->CallAfter([this, alive, text = std::move(text)]() mutable {
        if (!alive->load(std::memory_order_acquire))
            return;
        if (!dispatch_allowed())
            return;
        if (!is_printer_calibration_document_url(browser()->GetCurrentURL()))
            return;
        post_to_page(text);
    });
}

void PrinterCalibrationPluginWebPanel::post_error(std::string message)
{
    post_json({{"type", "printer_calibration.error"}, {"message", std::move(message)}});
}

void PrinterCalibrationPluginWebPanel::post_response(const nlohmann::json& response)
{
    post_json({{"type", "printer_calibration.response"}, {"data", response}});
}

PrinterCalibrationPluginWizard::PrinterCalibrationPluginWizard(wxWindow* parent, PrinterCalibrationPluginTarget target)
    : CalibrationWizard(parent, CalibMode::Calib_None), m_target(std::move(target)),
      m_printer_snapshot(make_printer_snapshot(nullptr))
{
    SetBackgroundColour(*wxWHITE);

    // The base wizard adds the pages sizer to a horizontal padding sizer without vertical expand.
    // The HTML step needs to fill the scrolled window's height, not collapse to its best size.
    if (m_scrolledWindow != nullptr) {
        if (wxSizer* pages_sizer = m_scrolledWindow->GetSizer()) {
            if (wxSizerItem* pages_item = pages_sizer->GetItem(m_all_pages_sizer))
                pages_item->SetFlag(pages_item->GetFlag() | wxEXPAND);
            pages_sizer->Layout();
            m_scrolledWindow->Layout();
            m_scrolledWindow->FitInside();
        }
    }

    add_page_step(m_plugin_step, [this] {
        auto* page = new PrinterCalibrationPluginPage(m_scrolledWindow, this);
        m_plugin_page = page;
        return page;
    });
    add_build_step([this] {
        if (m_plugin_step == nullptr || m_plugin_step->page == nullptr)
            return;
        m_page_steps.push_back(m_plugin_step);
        show_step(m_plugin_step);
        relayout_for_page();
    });
}

PrinterCalibrationPluginWizard::~PrinterCalibrationPluginWizard() = default;

void PrinterCalibrationPluginWizard::update(MachineObject* obj)
{
    if (is_retired())
        return;
    refresh_printer_snapshot(obj, true);
}

void PrinterCalibrationPluginWizard::on_device_connected(MachineObject* obj)
{
    if (is_retired())
        return;
    refresh_printer_snapshot(obj, true);
}

void PrinterCalibrationPluginWizard::update_print_error_info(int code, std::string msg, std::string extra)
{
    (void) code;
    (void) msg;
    (void) extra;
}

bool PrinterCalibrationPluginWizard::Show(bool show)
{
    const bool result = CalibrationWizard::Show(show);
    if (show) {
        if (!is_retired()) {
            refresh_printer_snapshot(nullptr, true);
            if (m_plugin_page != nullptr)
                m_plugin_page->on_activated();
        }
    } else if (is_retired()) {
        schedule_browser_dispose();
    }
    return result;
}

nlohmann::json PrinterCalibrationPluginWizard::refresh_printer_snapshot(MachineObject* obj, bool push)
{
    MachineObject* printer = obj != nullptr ? obj : safe_connected_printer();
    m_printer_snapshot     = make_printer_snapshot(printer);
    // Deduplication belongs to the delivered page state, not this last observed value: a message
    // may refresh this snapshot without pushing it, and the next poll must still deliver it.
    if (push && m_plugin_page != nullptr)
        m_plugin_page->push_printer_snapshot(m_printer_snapshot);
    return m_printer_snapshot;
}

void PrinterCalibrationPluginWizard::relayout_for_page()
{
    if (m_scrolledWindow != nullptr) {
        m_scrolledWindow->Layout();
        m_scrolledWindow->FitInside();
    }
    Layout();
}

void PrinterCalibrationPluginWizard::schedule_browser_dispose()
{
    if (m_plugin_page != nullptr)
        m_plugin_page->schedule_browser_dispose();
}

}} // namespace Slic3r::GUI
