#include "WebViewHostDialog.hpp"

#include "WebView.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "libslic3r/Utils.hpp"
#include <exception>
#include <nlohmann/json.hpp>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include <string>
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/filename.h>
#include <wx/filesys.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/GUI_Utils.hpp"
#include <wx/chartype.h>
#include <wx/log.h>
#include <wx/sizer.h>
#include <wx/string.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <utility>
#include <wx/webview.h>

namespace Slic3r { namespace GUI {

namespace {

// CSS "#rrggbb" for a wxColour (portable accessor used throughout the codebase).
std::string css_color(const wxColour& c) { return c.GetAsString(wxC2S_HTML_SYNTAX).ToStdString(); }

// "dark"/"light" for the live app theme — the value of both data-orca-theme and color-scheme.
std::string host_theme_name() { return wxGetApp().dark_mode() ? "dark" : "light"; }

// A custom accent's shades for the variables of resources/web/include/global.css, in both themes. Nothing for the
// teal, which that file falls back to.
std::string custom_accent_vars_css()
{
    if (!StateColor::HasCustomAccent())
        return {};
    auto block = [](const std::string& selector, bool dark) {
        auto shade = [](const char* color, bool dark_shade) { return css_color(StateColor::AccentShadeOf(wxColour(color), dark_shade)) + ";"; };
        return selector + "{"
            "--orca-main-color:" + shade("#009688", dark) +
            "--orca-main-color-hover:" + shade("#26A69A", dark) +
            "--orca-main-color-fixed:" + css_color(StateColor::AccentColor(dark)) + ";"
            "--orca-main-color-fixed-hover:" + css_color(StateColor::AccentHoverColor(dark)) + ";"
            "--orca-main-color-brightest:" + shade(dark ? "#22BFB0" : "#00FFD4", dark) +
            "--orca-checked-bg:" + shade("#BFE1DE", dark) +
            "--orca-focus-bg:" + shade("#E5F0EE", dark) + "}";
    };
    return block(":root", false) + block(":root[data-orca-theme=\"dark\"]", true);
}

// The host theme "contract": CSS custom properties filled from the LIVE app theme,
// plus color-scheme. Consumed by resources/web/dialog/css/theme.css and by plugin
// content. Variables only — no element styling — so it never fights a page's CSS.
std::string host_theme_vars_css()
{
    GUI_App&       app    = wxGetApp();
    const wxColour bg     = app.get_window_default_clr();
    const wxColour fg     = app.get_label_clr_default();
    const wxColour muted  = app.get_label_clr_sys();
    const wxColour border = app.get_highlight_default_clr();
    const wxColour accent = StateColor::darkModeColorFor(wxColour("#009688"));
    std::string    font   = app.normal_font().GetFaceName().ToStdString();
    // Strip characters that could break out of the CSS value / <style> block.
    font.erase(std::remove_if(font.begin(), font.end(), [](char c) {
                   return c == '\'' || c == '"' || c == '<' || c == '>' || c == '{' || c == '}' || c == ';';
               }),
               font.end());

    std::string s;
    s += ":root{";
    s += "--orca-bg:" + css_color(bg) + ";";
    s += "--orca-fg:" + css_color(fg) + ";";
    s += "--orca-muted:" + css_color(muted) + ";";
    s += "--orca-border:" + css_color(border) + ";";
    s += "--orca-accent:" + css_color(accent) + ";";
    s += "--orca-accent-fg:#ffffff;";
    s += "--orca-font:" + (font.empty() ? std::string() : "'" + font + "',") +
         "system-ui,-apple-system,'Segoe UI',Roboto,sans-serif;";
    s += "}";
    s += custom_accent_vars_css();
    // Follow data-orca-theme so color-scheme stays correct after a theme change.
    s += ":root[data-orca-theme=\"dark\"]{color-scheme:dark;}";
    s += ":root[data-orca-theme=\"light\"]{color-scheme:light;}";
    return s;
}

// JS to re-theme an already-loaded document live (no reload): replace the injected
// style's contents and update data-orca-theme. Everything downstream (theme.css
// tokens, plugin element defaults, page layout) re-cascades from these values.
std::string host_theme_apply_js()
{
    const std::string vars_literal = nlohmann::json(host_theme_vars_css()).dump();
    const std::string theme = host_theme_name();
    return "(function(){var css=" + vars_literal + ";var theme=\"" + theme + "\";" + R"JS(
var el=document.getElementById('orca-host-theme-vars');
if(el){el.textContent=css;}
else if(document.head){document.head.insertAdjacentHTML('afterbegin','<style id="orca-host-theme-vars"></style>');var e2=document.getElementById('orca-host-theme-vars');if(e2)e2.textContent=css;}
if(document.documentElement)
    document.documentElement.setAttribute('data-orca-theme',theme);
})();)JS";
}

} // namespace

std::string WebViewHostDialog::theme_apply_script() { return host_theme_apply_js(); }

std::string WebViewHostDialog::own_page_theme_apply_script() { return "if(location.protocol==='file:'){" + host_theme_apply_js() + "}"; }

void WebViewHostDialog::keep_accent_current(wxWebView* web)
{
    web->Bind(wxEVT_WEBVIEW_LOADED, [web, added = custom_accent_vars_css()](wxWebViewEvent& event) {
        event.Skip();
        if (custom_accent_vars_css() != added)
            WebView::RunScript(web, wxString::FromUTF8(own_page_theme_apply_script()));
    });
}

// Document-start user script: injects the theme <style> and sets data-orca-theme before
// first paint. The theme is read from the user agent on each load, so reloaded pages
// get the current theme.
std::string WebViewHostDialog::theme_user_script()
{
    const std::string style = "<style id=\"orca-host-theme-vars\">" + host_theme_vars_css() + "</style>";
    return document_start_injector(
        style, "orca-host-theme-vars", "afterbegin",
        "window.__orcaHostThemed=true;var theme=\"" + host_theme_name() + "\";"
        "var m=/BBL-Slicer\\/\\S*\\s+\\((dark|light)\\)/.exec(navigator.userAgent||'');if(m)theme=m[1];",
        "if(document.documentElement)document.documentElement.setAttribute('data-orca-theme',theme);");
}

std::string WebViewHostDialog::element_defaults_user_script()
{
    std::string css;
    css += "<style id=\"orca-plugin-defaults\">";
    css += "html,body{background:var(--orca-bg);color:var(--orca-fg);"
           "font-family:var(--orca-font);font-size:13px;}";
    css += "body{margin:0;}";
    css += "h1,h2,h3,h4,h5,h6{color:var(--orca-fg);font-weight:600;}";
    css += "a{color:var(--orca-accent);}";
    css += "hr{border:0;border-top:1px solid var(--orca-border);}";
    css += "button{font:inherit;color:var(--orca-accent-fg);background:var(--orca-accent);"
           "border:1px solid var(--orca-accent);border-radius:4px;padding:5px 14px;cursor:pointer;}";
    css += "button:hover{filter:brightness(1.1);}";
    css += "button:disabled{opacity:.5;cursor:default;}";
    css += "input,select,textarea{font:inherit;color:var(--orca-fg);"
           "background:var(--orca-bg);border:1px solid var(--orca-border);"
           "border-radius:4px;padding:4px 8px;}";
    css += "input:focus,select:focus,textarea:focus{outline:none;border-color:var(--orca-accent);}";
    css += "table{border-collapse:collapse;}";
    css += "th,td{text-align:left;padding:6px 10px;border-bottom:1px solid var(--orca-border);}";
    css += "th{color:var(--orca-muted);font-weight:600;}";
    css += "::-webkit-scrollbar{width:12px;height:12px;}";
    css += "::-webkit-scrollbar-thumb{background:var(--orca-border);border-radius:6px;}";
    css += "::-webkit-scrollbar-track{background:transparent;}";
    css += "</style>";
    return document_start_injector(css, "orca-plugin-defaults", "beforeend");
}

std::string WebViewHostDialog::document_start_injector(const std::string& markup,
                                                       const char*        dom_id,
                                                       const char*        position,
                                                       const std::string& prelude,
                                                       const std::string& on_inject)
{
    const std::string literal = nlohmann::json(markup).dump();
    std::string       s;
    s += "(function(){";
    // wxWebView's AddUserScript runs in child frames too (including cross-origin
    // frames on WebView2). Host theme state belongs only to the top-level page.
    s += "if(window.top!==window.self)return;";
    s += prelude;
    s += "var css=" + literal + ";";
    s += "function inject(){";
    s += "var root=document.head||document.documentElement;if(!root)return false;";
    s += "if(!document.getElementById('" + std::string(dom_id) + "'))root.insertAdjacentHTML('" +
         std::string(position) + "',css);";
    s += on_inject;
    s += "return true;}";
    s += "if(inject())return;";
    s += "var obs=new MutationObserver(function(){if(inject())obs.disconnect();});";
    s += "obs.observe(document,{childList:true});})();";
    return s;
}

bool WebViewHostDialog::own_page_navigation(const wxString& url, const wxFileName& page)
{
    if (url == "about:blank")
        return true;
    return url.Lower().StartsWith("file:") && wxFileSystem::URLToFileName(url.BeforeFirst('?').BeforeFirst('#')).SameAs(page);
}

boost::filesystem::path WebViewHostDialog::dropped_file(const wxString& url)
{
    if (!url.Lower().StartsWith("file:"))
        return {};
    return into_path(wxFileSystem::URLToFileName(url.BeforeFirst('?').BeforeFirst('#')).GetFullPath());
}

wxWebView* WebViewHostDialog::create_pane_web_view(wxWindow* pane, const boost::filesystem::path& page, const nlohmann::json& strings,
                                                   std::shared_ptr<std::atomic<bool>>         alive,
                                                   std::function<void(const nlohmann::json&)> on_message,
                                                   std::function<void(wxWebViewEvent&)>       on_navigating)
{
    // Created empty and loaded once the user scripts are in, so the first load has them, as a WebViewHostDialog's page does.
    wxWebView* web   = WebView::CreateWebView(pane, wxEmptyString);
    auto*      sizer = new wxBoxSizer(wxVERTICAL);
    if (web != nullptr)
        sizer->Add(web, 1, wxEXPAND);
    pane->SetSizer(sizer);
    if (web == nullptr)
        return nullptr;
    // WebView2's accelerator keys would reload the page (Ctrl+R, F5) and zoom it.
    web->EnableBrowserAcceleratorKeys(false);
    web->AddUserScript(wxString::FromUTF8(theme_user_script()));
    web->AddUserScript(wxString::FromUTF8(localized_strings_script(strings)));
    web->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, [alive, on_message = std::move(on_message)](wxWebViewEvent& event) {
        nlohmann::json payload;
        try {
            payload = nlohmann::json::parse(event.GetString().utf8_string());
        } catch (const std::exception&) {
            return;
        }
        // Out of the web view's message callback: window work on its stack (file dialogs, prompts) is a crash class on
        // GTK and macOS.
        wxGetApp().CallAfter([alive, on_message, payload = std::move(payload)] {
            if (alive->load())
                on_message(payload);
        });
    });
    web->Bind(wxEVT_WEBVIEW_NAVIGATING, std::move(on_navigating));
    // A theme toggle re-themes the page in place.
    web->Bind(EVT_WEBVIEW_RECREATED, [web](wxCommandEvent&) { WebView::RunScript(web, wxString::FromUTF8(theme_apply_script())); });
    wxString url = file_url_from_path(page);
    if (const wxString lang = wxGetApp().current_language_code_safe(); !lang.empty())
        url += "?lang=" + lang;
    WebView::LoadUrl(web, url);
    return web;
}

nlohmann::json WebViewHostDialog::code_editor_strings()
{
    // The annotation, error-marker and gutter-tooltip messages are left out: these editors never show them.
    return {
        {"autocomplete.loading", _u8L("Loading…")},
        {"autocomplete.popup.aria-label", _u8L("Suggestions")},
        {"autocomplete.popup.aria-roledescription", _u8L("Suggestions")},
        // TRN Read by a screen reader for one entry of the code editor's list of suggestions.
        {"autocomplete.popup.item.aria-roledescription", _u8L("Suggestion")},
        // TRN Read by a screen reader for the line numbers beside the code editor.
        {"editor.gutter.aria-label", _u8L("Line numbers. Press Enter to use the fold buttons with the arrow keys, and Escape to leave them.")},
        {"editor.gutter.aria-roledescription", _u8L("Line numbers")},
        // TRN Read by a screen reader for the code editor's text.
        {"editor.scroller.aria-label", _u8L("Code. Press Enter to start editing, and Escape to leave the editor.")},
        {"editor.scroller.aria-roledescription", _u8L("Code editor")},
        // TRN Shown when a person types in the code editor while a script runs.
        {"editor.tooltip.disable-editing", _u8L("You can edit once the run ends.")},
        // TRN The two %s are line numbers.
        {"gutter.code-folding.closed.aria-label", _u8L("Unfold lines %s to %s")},
        // TRN A button beside the code editor's line numbers that shows lines it hid.
        {"gutter.code-folding.closed.title", _u8L_CONTEXT("Unfold", "Code editor")},
        // TRN %s is a line number.
        {"gutter.code-folding.open.aria-label", _u8L("Fold the lines from line %s")},
        // TRN A button beside the code editor's line numbers that hides the lines of a block.
        {"gutter.code-folding.open.title", _u8L_CONTEXT("Fold", "Code editor")},
        // TRN The two %s are line numbers.
        {"gutter.code-folding.range.aria-label", _u8L("Fold or unfold lines %s to %s")},
        {"inline-fold.closed.title", _u8L_CONTEXT("Unfold", "Code editor")},
        {"search-box.find-all.text", _u8L("Find all")},
        {"search-box.find.placeholder", _u8L("Search for")},
        {"search-box.replace-all.text", _u8L("Replace all")},
        // TRN A button of the code editor's search box that replaces the next match.
        {"search-box.replace-next.text", _u8L_CONTEXT("Replace", "Code editor")},
        {"search-box.replace.placeholder", _u8L("Replace with")},
        // TRN The code editor's search box: the first %s is the match the cursor is on, the second how many there are.
        {"search-box.search-counter", _u8L("%s of %s")},
        {"search-box.toggle-case.title", _u8L("Match case")},
        {"search-box.toggle-in-selection.title", _u8L("Search in the selection")},
        {"search-box.toggle-regexp.title", _u8L("Use a regular expression")},
        // TRN Shows or hides the replace field of the code editor's search box.
        {"search-box.toggle-replace.title", _u8L("Show or hide Replace")},
        {"search-box.toggle-whole-word.title", _u8L("Match whole words")},
        // TRN Read by a screen reader as the cursor moves in the code editor; %s is a line number.
        {"text-input.aria-label", _u8L("Cursor on line %s")},
        {"text-input.aria-roledescription", _u8L("Code editor")},
    };
}

std::string WebViewHostDialog::localized_strings_script(const nlohmann::json& strings)
{
    return "window.ORCA_UI_STRINGS = " + strings.dump(-1, ' ', false, nlohmann::json::error_handler_t::ignore) + ";";
}

WebViewHostDialog::WebViewHostDialog(wxWindow* parent,
                                     wxWindowID id,
                                     const wxString& title,
                                     const wxPoint& pos,
                                     const wxSize& size,
                                     long style)
    : DPIDialog(parent, id, title, pos, size, style)
{
    SetBackgroundColour(*wxWHITE);
}

bool WebViewHostDialog::create_webview(const std::string& resource_path,
                                       const wxString& title,
                                       const wxSize& dialog_size,
                                       const wxSize& min_size)
{
    SetTitle(title);
    SetMinSize(FromDIP(min_size));

    const wxString target_url = build_resource_url(resource_path);
    wxBoxSizer*    topsizer   = new wxBoxSizer(wxVERTICAL);

    // Created empty and loaded below, after the user scripts are added, so the first load already has them.
    m_browser = WebView::CreateWebView(this, wxEmptyString);
    if (m_browser == nullptr) {
        wxLogError("Could not init m_browser");
        delete topsizer;
        return false;
    }

    SetSizer(topsizer);
    topsizer->Add(m_browser, wxSizerFlags().Expand().Proportion(1));

    SetSize(FromDIP(dialog_size));
    CenterOnParent();

    Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &WebViewHostDialog::on_script_message_event, this, m_browser->GetId());

    // Inject the shared host theme contract BEFORE the first load so the page paints in
    // the app theme with no flash, and re-theme live when the app theme toggles.
    register_theme_user_scripts();
    m_browser->Bind(EVT_WEBVIEW_RECREATED, &WebViewHostDialog::on_webview_recreated, this);

    load_url(target_url);
    wxGetApp().UpdateDlgDarkUI(this);
    return true;
}

wxString WebViewHostDialog::build_resource_url(const std::string& resource_path) const
{
    wxString target_url = file_url_from_path(boost::filesystem::path(resources_dir()) / resource_path);

    if (append_language_to_url()) {
        const wxString lang = wxGetApp().current_language_code_safe();
        if (!lang.empty()) {
            target_url += wxT("?lang=");
            target_url += lang;
        }
    }

    return target_url;
}

void WebViewHostDialog::load_url(const wxString& url)
{
    if (!m_browser)
        return;

    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << " enter, url=" << into_u8(url);
    WebView::LoadUrl(m_browser, url);
    m_browser->SetFocus();
}

bool WebViewHostDialog::run_script(const wxString& script)
{
    if (!m_browser)
        return false;

    return WebView::RunScript(m_browser, script);
}

void WebViewHostDialog::call_web_handler(const nlohmann::json& payload, const wxString& handler)
{
    const wxString payload_text = wxString::FromUTF8(payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::ignore));
    const wxString script       = handler + wxT("(") + payload_text + wxT(")");

    wxGetApp().CallAfter([this, script, alive = m_host_alive] {
        if (alive->load())
            run_script(script);
    });
}

void WebViewHostDialog::restore_z_order()
{
    // Deferred so it runs on a clean stack after the modal has fully torn down; the
    // alive guard covers the dialog being destroyed while the CallAfter is queued.
    wxGetApp().CallAfter([this, alive = m_host_alive] {
        if (alive->load() && IsShown())
            Raise();
    });
}

WebViewHostDialog::~WebViewHostDialog() { m_host_alive->store(false); }

bool WebViewHostDialog::handle_common_script_command(const nlohmann::json& payload, int close_return_code)
{
    const std::string command = payload.value("command", "");
    if (command == "close_page") {
        if (IsModal())
            EndModal(close_return_code);
        else
            Close();
        return true;
    }

    return false;
}

void WebViewHostDialog::on_dpi_changed(const wxRect&)
{
    Refresh();
}

void WebViewHostDialog::on_script_message_parse_error(const wxString& payload, const std::exception& error)
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << "; payload=" << into_u8(payload) << "; error=" << error.what();
}

void WebViewHostDialog::on_script_message_event(wxWebViewEvent& event)
{
    const wxString payload = event.GetString();

    try {
        on_script_message(nlohmann::json::parse(payload.utf8_string()));
    } catch (const std::exception& e) {
        on_script_message_parse_error(payload, e);
    }
}

void WebViewHostDialog::register_theme_user_scripts()
{
    if (!m_browser)
        return;
    // Added once, at creation. Deliberately no RemoveAllUserScripts() here: the "wx"
    // script message handler is registered separately (AddScriptMessageHandler), but on
    // some backends RemoveAllUserScripts() drops it too, which would break
    // window.wx.postMessage / HandleStudio. Live re-theme goes through apply_theme_live().
    m_browser->AddUserScript(wxString::FromUTF8(theme_user_script()));
    if (const nlohmann::json strings = localized_strings(); !strings.is_null())
        m_browser->AddUserScript(wxString::FromUTF8(localized_strings_script(strings)));
    add_user_scripts();
}

void WebViewHostDialog::apply_theme_live()
{
    if (!m_browser)
        return;
    // Update the already-loaded document in place (no reload, no flash) by rewriting the
    // injected :root variables + data-orca-theme; the whole cascade re-flows from these.
    // A later reload re-runs the document-start script, which keeps its creation-time
    // variables and takes only data-orca-theme from the user agent; these dialogs are
    // not reloaded on a theme toggle anyway (see WebView::RecreateAll).
    run_script(wxString::FromUTF8(host_theme_apply_js()));
}

void WebViewHostDialog::on_webview_recreated(wxCommandEvent&)
{
    // Handled: do NOT Skip(), so WebView::RecreateAll skips the redundant reload.
    apply_theme_live();
}

}} // namespace Slic3r::GUI
