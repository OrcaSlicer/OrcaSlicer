#include "slic3r/GUI/CAD/LlmPanel.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CommandCatalog.hpp"
#include "slic3r/GUI/NativeCommands.hpp"
#include <boost/log/trivial.hpp>
#include "libslic3r/AppConfig.hpp"
#include <regex>
#include "slic3r/GUI/Widgets/WebView.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <md4c/src/md4c.h>
#include "md4c/src/md4c-html.h"
#include <wx/webview.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/msgdlg.h>
#include <wx/textdlg.h>
#include <wx/clipbrd.h>
#include <wx/dnd.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/stdpaths.h>
#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <cctype>
#include <memory>
#include <wx/arrstr.h>
#include <wx/colour.h>
#include <wx/dataobj.h>
#include <wx/font.h>
#include <wx/types.h>
#include <wx/utils.h>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <wx/anybutton.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/string.h>

namespace Slic3r { namespace GUI {

namespace {
// The commands one tool event ran, in the order it ran them: "solid_extrude" for "solid_extrude  {json}". opencode wraps calls in JavaScript,
// so they are read out of `tools["orcaslicer"].tool_call({tool: "name"`. A call of tool_list or tool_describe is the agent finding its way,
// not shown.
std::vector<std::string> action_names(const std::string& raw)
{
    std::vector<std::string> v;
    if (raw.rfind("execute", 0) == 0 || raw.rfind("search", 0) == 0) {
        static const std::regex re("orcaslicer\"\\]\\.tool_call\\(\\{[^}]*?tool\"?\\s*:\\s*[\"']([A-Za-z0-9_]+)");
        for (std::sregex_iterator it(raw.begin(), raw.end(), re), end; it != end; ++it) v.push_back((*it)[1]);
    } else if (const size_t sp = raw.find("  "); !raw.empty()) {
        const std::string n = raw.substr(0, sp);
        if (n != "tool_list" && n != "tool_describe") v.push_back(n);
    }
    return v;
}
wxString words(std::string n)
{
    std::replace(n.begin(), n.end(), '_', ' ');
    if (!n.empty()) n[0] = char(std::toupper((unsigned char) n[0]));
    return wxString::FromUTF8(n);
}
// From the catalog: a command it does not know (a typo of the agent's) counts as a change.
bool is_read_only(const std::string& n)
{
    const std::shared_ptr<const NativeCommand> def = NativeCommands::instance().lookup(n);
    return def && def->read_only;
}
} // namespace

LlmPanel::LlmPanel(wxWindow* parent, std::function<size_t()> undo_depth, std::function<void(size_t)> drop_undo_to, std::function<void()> undo_turn)
    : wxPanel(parent, wxID_ANY)
    , m_fg(StateColor::darkModeColorFor(wxColour("#262E30")))
    , m_undo_depth(std::move(undo_depth))
    , m_drop_undo_to(std::move(drop_undo_to))
    , m_undo_turn(std::move(undo_turn))
{
    m_log = new wxTextCtrl(this, wxID_ANY, wxString(), wxDefaultPosition, wxSize(FromDIP(320), FromDIP(200)),
                           wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2 | wxTE_WORDWRAP | wxBORDER_SIMPLE);
    m_input = new wxTextCtrl(this, wxID_ANY, wxString(), wxDefaultPosition, wxSize(-1, FromDIP(64)),
                             wxTE_MULTILINE | wxTE_PROCESS_ENTER | wxTE_WORDWRAP);
    m_input->SetHint(_L("Ask the assistant to build or change the design. Enter sends, Shift+Enter adds a line."));
    m_send = new wxButton(this, wxID_ANY, _L("Send"));
    m_stop = new wxButton(this, wxID_ANY, _L("Stop"));
    m_new  = new wxButton(this, wxID_ANY, _L("New chat"));
    m_status = new wxStaticText(this, wxID_ANY, wxString());
    m_stop->Hide();
    m_attach = new wxButton(this, wxID_ANY, _L("Attach"));
    m_attach->SetToolTip(_L("Attach images, PDFs, text or CAD files (STEP, SolidWorks, Fusion...). You can also drop files here or paste an image."));
    m_view = new wxCheckBox(this, wxID_ANY, _L("Look at the viewport"));
    m_files_lbl = new wxStaticText(this, wxID_ANY, wxString());
    m_agent_lbl = new wxStaticText(this, wxID_ANY, wxString());
    m_agent_lbl->SetFont(m_agent_lbl->GetFont().Bold());
    m_setup_lbl = new wxStaticText(this, wxID_ANY, wxString());
    m_setup_lbl->SetForegroundColour(wxColour(190, 40, 40));
    m_gear = new wxButton(this, wxID_ANY, _L("Settings"));
    m_gear->SetToolTip(_L("Agent, model, API key and the other assistant settings"));
    m_raw = new wxCheckBox(this, wxID_ANY, _L("Raw calls"));
    m_raw->SetToolTip(_L("Show the exact tool call under each action"));
    // Empty state: three prompts that work, one click to fill the box.
    m_examples = new wxPanel(this);
    auto* ex = new wxBoxSizer(wxVERTICAL);
    ex->Add(new wxStaticText(m_examples, wxID_ANY, _L("Try asking:")), 0, wxBOTTOM, FromDIP(4));
    for (const wxString& t : {_L("Make a 20 mm cube and fillet the top edges by 2 mm"),
                              _L("What is the volume and the bounding box of this part?"),
                              _L("Add a 6 mm hole through the centre of the top face")}) {
        auto* b = new wxButton(m_examples, wxID_ANY, t, wxDefaultPosition, wxDefaultSize, wxBU_LEFT);
        b->Bind(wxEVT_BUTTON, [this, t](wxCommandEvent&) { m_input->SetValue(t); m_input->SetFocus(); m_input->SetInsertionPointEnd(); });
        ex->Add(b, 0, wxEXPAND | wxBOTTOM, FromDIP(4));
    }
    m_examples->SetSizer(ex);
    // End of turn: how many edits it made, and one button to take them all back.
    m_result = new wxPanel(this);
    auto* rs = new wxBoxSizer(wxHORIZONTAL);
    m_result_lbl = new wxStaticText(m_result, wxID_ANY, wxString());
    auto* undo = new wxButton(m_result, wxID_ANY, _L("Undo this turn"));
    rs->Add(m_result_lbl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    rs->Add(undo, 0);
    m_result->SetSizer(rs);
    m_result->Hide();
    undo->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { m_result->Hide(); if (m_undo_turn) m_undo_turn(); Layout(); });

    auto* row = new wxBoxSizer(wxHORIZONTAL);
    row->Add(m_new, 0, wxRIGHT, FromDIP(6));
    row->Add(m_status, 1, wxALIGN_CENTER_VERTICAL);
    row->Add(m_stop, 0, wxRIGHT, FromDIP(6));
    row->Add(m_send, 0);
    auto* head = new wxBoxSizer(wxHORIZONTAL);
    head->Add(m_raw, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    head->Add(m_gear, 0);
    auto* col = new wxBoxSizer(wxVERTICAL);
    col->Add(m_agent_lbl, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
    col->Add(head, 0, wxEXPAND | wxALL, FromDIP(6));
    build_settings();
    col->Add(m_settings, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(6));
    col->Add(m_setup_lbl, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(6));
    col->Add(m_examples, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
    m_web = WebView::CreateWebView(this, "");
    if (m_web) {
        m_log->Hide();
        m_web->SetMinSize(wxSize(FromDIP(100), FromDIP(80)));   // a webview ignores a short slot and paints over its neighbours
        col->Add(m_web, 1, wxEXPAND | wxALL, FromDIP(6));
        // Links in a reply open in the browser, never inside the pane.
        m_web->Bind(wxEVT_WEBVIEW_NAVIGATING, [](wxWebViewEvent& e) {
            const wxString u = e.GetURL();
            if (u.StartsWith("http://") || u.StartsWith("https://")) { e.Veto(); wxLaunchDefaultBrowser(u); }
        });
    }
    col->Add(m_log, m_web ? 0 : 1, wxEXPAND | wxALL, m_web ? 0 : FromDIP(6));
    col->Add(m_result, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(6));
    col->Add(m_input, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(6));
    auto* att = new wxBoxSizer(wxHORIZONTAL);
    att->Add(m_attach, 0, wxRIGHT, FromDIP(6));
    att->Add(m_view, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    att->Add(m_files_lbl, 1, wxALIGN_CENTER_VERTICAL);
    col->Add(att, 0, wxEXPAND | wxALL, FromDIP(6));
    col->Add(row, 0, wxEXPAND | wxALL, FromDIP(6));
    SetSizer(col);

    m_send->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { send(); });
    m_gear->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        m_settings->Show(!m_settings->IsShown());
        m_gear->SetLabel(m_settings->IsShown() ? _L("Close settings") : _L("Settings"));
        if (!m_settings->IsShown() && wxGetApp().app_config) wxGetApp().app_config->save();
        refresh_header();
        show_examples(m_hist.empty());
    });
    Bind(wxEVT_SHOW, [this](wxShowEvent& e) { if (e.IsShown()) refresh_header(); e.Skip(); });
    refresh_header();
    m_files_lbl->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) { m_files.clear(); refresh_attachments(); });
    m_attach->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxFileDialog dlg(this, _L("Attach files"), wxEmptyString, wxEmptyString, _L("All files") + "|*",
                         wxFD_OPEN | wxFD_MULTIPLE | wxFD_FILE_MUST_EXIST);
        if (dlg.ShowModal() != wxID_OK) return;
        wxArrayString paths; dlg.GetPaths(paths);
        std::vector<std::string> v;
        for (const wxString& p : paths) v.push_back(std::string(p.ToUTF8()));
        add_files(v);
    });
    struct Drop : wxFileDropTarget {
        LlmPanel* p;
        explicit Drop(LlmPanel* panel) : p(panel) {}
        bool OnDropFiles(wxCoord, wxCoord, const wxArrayString& names) override {
            std::vector<std::string> v;
            for (const wxString& n : names) v.push_back(std::string(n.ToUTF8()));
            p->add_files(v);
            return true;
        }
    };
    SetDropTarget(new Drop(this));
    m_stop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { stop(); });
    m_new->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { new_chat(); });
    m_input->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
        if ((e.GetKeyCode() == WXK_RETURN || e.GetKeyCode() == WXK_NUMPAD_ENTER) && !e.ShiftDown()) { send(); return; }
        if (e.GetKeyCode() == 'V' && e.ControlDown()) { paste_image(); }   // an image on the clipboard becomes an attachment; text still pastes
        e.Skip();
    });
}

LlmPanel::~LlmPanel()
{
    *m_alive = false;
    if (m_run) m_run->cancel();
}

// The settings live here, in the pane, not in Preferences: a tab in the Preferences row pushed the Developer tab out of view, and the
// settings only matter to this pane. Every control writes straight to app_config, so the next turn sees it.
void LlmPanel::build_settings()
{
    AppConfig* cfg = wxGetApp().app_config;
    m_settings = new wxPanel(this);
    auto* grid = new wxFlexGridSizer(2, FromDIP(4), FromDIP(6));
    grid->AddGrowableCol(1, 1);
    auto row = [&](const wxString& label, wxWindow* w, const wxString& tip) {
        auto* l = new wxStaticText(m_settings, wxID_ANY, label);
        l->SetToolTip(tip);
        w->SetToolTip(tip);
        grid->Add(l, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(w, 1, wxEXPAND);
    };
    static const std::vector<std::pair<const char*, const char*>> agents = {
        {"claude", "Claude Code"}, {"opencode", "opencode"}, {"agy", "Antigravity (agy)"}, {"codex", "Codex (OpenAI)"},
        {"anthropic", "Anthropic API"}, {"openai", "OpenAI-compatible API"}, {"ollama", "Ollama (local)"}};
    auto* agent = new wxChoice(m_settings, wxID_ANY);
    int sel = 0;
    for (size_t i = 0; i < agents.size(); ++i) {
        agent->Append(wxString::FromUTF8(agents[i].second));
        if (cfg && cfg->get("llm_agent") == agents[i].first) sel = int(i);
    }
    agent->SetSelection(sel);
    row(_L("Agent"), agent, _L("Claude Code runs with only the three discovery tools of the app's MCP server and file reading. opencode, agy and Codex run with their own private config: every tool is denied except the app's MCP server and reading files (no shell). The API agents run the tool loop inside this app."));
    agent->Bind(wxEVT_CHOICE, [this, agent](wxCommandEvent&) {
        const int i = agent->GetSelection();
        if (i >= 0 && i < int(agents.size()) && wxGetApp().app_config) wxGetApp().app_config->set("llm_agent", agents[size_t(i)].first);
        refresh_header();
    });
    auto text = [&](const wxString& label, const char* key, const wxString& tip) {
        auto* t = new wxTextCtrl(m_settings, wxID_ANY, cfg ? wxString::FromUTF8(cfg->get(key)) : wxString());
        row(label, t, tip);
        t->Bind(wxEVT_TEXT, [this, t, key](wxCommandEvent&) {
            if (wxGetApp().app_config) wxGetApp().app_config->set(key, std::string(t->GetValue().ToUTF8()));
            refresh_header();
        });
    };
    text(_L("Executable"), "llm_cli_path", _L("Full path of the agent CLI. Leave empty to find it on PATH."));
    text(_L("Model"), "llm_model", _L("Claude Code: passed as --model, empty for its default. opencode: required, written provider/model (see `opencode models`). API agents: the model name (e.g. claude-sonnet-5-5, qwen3.8:27b)."));
    text(_L("API URL"), "llm_api_url", _L("API agents only. Empty = the provider's own (Anthropic, OpenAI) or http://localhost:11434/v1 for Ollama. Any OpenAI-compatible server works: set its /v1 address."));
    text(_L("Extra arguments"), "llm_cli_args", _L("Appended to the agent's command line, split on spaces."));
    auto* sugg = new wxCheckBox(m_settings, wxID_ANY, _L("Show suggestions"));
    sugg->SetValue(!(cfg && cfg->get("llm_hide_suggestions") == "1"));
    sugg->SetToolTip(_L("The example prompts shown in an empty chat. Switch them off once you know what to ask."));
    sugg->Bind(wxEVT_CHECKBOX, [this, sugg](wxCommandEvent&) {
        if (wxGetApp().app_config) wxGetApp().app_config->set("llm_hide_suggestions", sugg->GetValue() ? "0" : "1");
        show_examples(m_hist.empty());
    });
    auto* key = new wxButton(m_settings, wxID_ANY, _L("API key..."));
    key->SetToolTip(_L("API agents only. Stored in the system keyring, never in the settings file. The ANTHROPIC_API_KEY / OPENAI_API_KEY / ORCA_LLM_API_KEY environment variables also work."));
    key->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const std::string a = wxGetApp().app_config ? wxGetApp().app_config->get("llm_agent") : std::string();
        if (!llm_agent_is_api(a)) {
            wxMessageBox(_L("Choose an API agent (Anthropic, OpenAI-compatible or Ollama) first."), _L("API key"), wxOK | wxICON_INFORMATION, this);
            return;
        }
        wxPasswordEntryDialog dlg(this, _L("API key for the selected provider. It is kept in the system keyring. Leave empty to remove the stored key."), _L("API key"));
        if (dlg.ShowModal() != wxID_OK) return;
        const bool ok = llm_api_key_save(a, std::string(dlg.GetValue().ToUTF8()));
        wxMessageBox(ok ? _L("Saved in the system keyring.") : _L("The system keyring is not available; use the ANTHROPIC_API_KEY or OPENAI_API_KEY environment variable instead."),
                     _L("API key"), wxOK | (ok ? wxICON_INFORMATION : wxICON_WARNING), this);
        refresh_header();
    });
    auto* test = new wxButton(m_settings, wxID_ANY, _L("Test the agent"));
    test->SetToolTip(_L("Starts the agent against this app's MCP and asks it to read the open document."));
    test->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        llm_agent_run("Use the app's MCP tools: run design_describe once through tool_call, then reply with one short sentence saying how many bodies the open document has.",
                      [this](bool ok, const std::string& reply) {
            wxMessageBox(wxString::FromUTF8(reply.empty() ? std::string("(no output)") : reply), ok ? _L("Agent test: OK") : _L("Agent test: failed"),
                         wxOK | (ok ? wxICON_INFORMATION : wxICON_ERROR), this);
        });
    });
    std::string why_off;
    const LlmMcpEndpoint endpoint = llm_mcp_endpoint(why_off);
    auto* note = new wxStaticText(m_settings, wxID_ANY, endpoint.url.empty() ? wxString::FromUTF8(why_off) : wxString::Format(_L("MCP endpoint: %s"), wxString::FromUTF8(endpoint.url)));
    auto* btns = new wxBoxSizer(wxHORIZONTAL);
    btns->Add(key, 0, wxRIGHT, FromDIP(6));
    btns->Add(test, 0);
    auto* col = new wxBoxSizer(wxVERTICAL);
    col->Add(grid, 0, wxEXPAND | wxALL, FromDIP(6));
    col->Add(sugg, 0, wxLEFT | wxRIGHT, FromDIP(6));
    col->Add(btns, 0, wxALL, FromDIP(6));
    col->Add(note, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(6));
    m_settings->SetSizer(col);
    m_settings->Hide();
}


namespace {
std::string html_escape(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    for (char c : s) switch (c) {
        case '\x26': o += "\x26" "amp;"; break;
        case '<': o += "\x26" "lt;"; break;
        case '>': o += "\x26" "gt;"; break;
        case '\n': o += "<br>"; break;
        default: o += c;
    }
    return o;
}
std::string markdown_html(const std::string& md)
{
    std::string out;
    md_html(md.data(), static_cast<MD_SIZE>(md.size()), [](const MD_CHAR* t, MD_SIZE n, void* u) { static_cast<std::string*>(u)->append(t, n); }, &out,
            MD_DIALECT_GITHUB | MD_FLAG_STRIKETHROUGH, 0);
    return out;
}
// The colours the panel itself uses for the timeline and errors; any other non-bold line is the assistant's reply (markdown).
bool is_chrome_colour(unsigned long rgb)
{
    const wxColour c(rgb);
    return (c.Red() == c.Green() && c.Green() == c.Blue() && c.Red() >= 110 && c.Red() <= 160) || (c.Red() == 190 && c.Green() == 40 && c.Blue() == 40);
}
} // namespace

// The chat is rendered from m_hist as one page: replies go through md4c (tables, lists, code), the rest is escaped text.
void LlmPanel::render()
{
    if (m_render_pending) return;
    m_render_pending = true;
    CallAfter([this]() {
        m_render_pending = false;
        if (!m_web) {   // no web view on this platform: plain log
            m_log->Clear();
            for (const Line& l : m_hist) {
                wxTextAttr attr;
                attr.SetTextColour(wxColour(l.rgb));
                wxFont f = m_log->GetFont();
                if (l.bold) f.SetWeight(wxFONTWEIGHT_BOLD);
                attr.SetFont(f);
                m_log->SetDefaultStyle(attr);
                m_log->AppendText(l.text);
            }
            m_log->ShowPosition(m_log->GetLastPosition());
            return;
        }
        const std::string bg = StateColor::darkModeColorFor(wxColour("#FFFFFF")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        const std::string fg = StateColor::darkModeColorFor(wxColour("#262E30")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        std::string h = "<html><head><meta charset=\"utf-8\"><style>body{color:" + fg + ";background-color:" + bg + ";font-family:sans-serif;font-size:13px;margin:6px}"
                        "a{color:#009688} p{margin:4px 0} ul,ol{padding-inline-start:20px;margin:4px 0}"
                        "table{border-collapse:collapse;margin:4px 0} th,td{border:1px solid #888;padding:2px 6px} th{background:rgba(128,128,128,.2)}"
                        "pre{background:rgba(128,128,128,.15);padding:4px;overflow-x:auto} code{font-family:monospace}"
                        ".u{color:#007a74;font-weight:bold} .t{white-space:pre-wrap}</style></head><body onload=\"window.scrollTo(0,1e9)\">";
        std::string reply;   // consecutive reply lines form one markdown block, so a table or a list is not cut at a line break
        bool user_next = false;
        auto flush = [&]() { if (!reply.empty()) { h += markdown_html(reply); reply.clear(); } };
        for (const Line& l : m_hist) {
            const std::string t(l.text.ToUTF8());
            if (l.bold) { flush(); h += "<div><span class=\"u\">" + html_escape(t) + "</span>"; user_next = true; continue; }
            if (is_chrome_colour(l.rgb)) {
                flush();
                if (user_next) { h += "</div>"; user_next = false; }
                std::string st = wxColour(l.rgb).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
                h += "<div class=\"t\" style=\"color:" + st + "\">" + html_escape(t.size() && t.back() == '\n' ? t.substr(0, t.size() - 1) : t) + "</div>";
            } else if (user_next) {
                h += html_escape(t) + "</div>";
                user_next = false;
            } else
                reply += t;
        }
        flush();
        if (user_next) h += "</div>";
        h += "</body></html>";
        m_web->SetPage(wxString::FromUTF8(h), "");
    });
}

void LlmPanel::focus_input() { m_input->SetFocus(); }

void LlmPanel::append(const wxString& text, const wxColour& colour, bool bold)
{
    m_hist.push_back({text, colour.GetRGB(), bold});
    render();
}

void LlmPanel::set_busy(bool busy)
{
    m_busy = busy;
    m_send->Show(!busy);
    m_stop->Show(busy);
    m_input->Enable(!busy);
    m_new->Enable(!busy);
    m_attach->Enable(!busy);
    m_status->SetLabel(busy ? _L("Working...") : wxString());
    Layout();
}

void LlmPanel::add_files(const std::vector<std::string>& paths)
{
    for (const std::string& p : paths)
        if (std::find(m_files.begin(), m_files.end(), p) == m_files.end()) m_files.push_back(p);
    refresh_attachments();
}

void LlmPanel::refresh_attachments()
{
    wxString s;
    for (const std::string& f : m_files) s += (s.empty() ? "" : ", ") + wxString::FromUTF8(boost::filesystem::path(f).filename().string());
    m_files_lbl->SetLabel(s.empty() ? wxString() : s + "  (click to remove)");
    m_files_lbl->SetToolTip(_L("Click to remove the attachments"));
    Layout();
}

void LlmPanel::paste_image()
{
    if (!wxTheClipboard->Open()) return;
    wxBitmapDataObject bmp;
    wxTextDataObject   txt;
    const bool has_text = wxTheClipboard->IsSupported(wxDF_UNICODETEXT) || wxTheClipboard->IsSupported(wxDF_TEXT);
    const bool got = !has_text && wxTheClipboard->IsSupported(wxDF_BITMAP) && wxTheClipboard->GetData(bmp);
    wxTheClipboard->Close();
    if (!got) return;
    namespace fs = boost::filesystem;
    const fs::path dir = fs::temp_directory_path() / "orca-llm-attach";
    boost::system::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / fs::unique_path("paste-%%%%-%%%%.png");
    if (bmp.GetBitmap().ConvertToImage().SaveFile(wxString::FromUTF8(file.string()), wxBITMAP_TYPE_PNG))
        add_files({file.string()});
}

void LlmPanel::refresh_header()
{
    AppConfig* c = wxGetApp().app_config;
    const std::string agent = c ? c->get("llm_agent") : std::string();
    const bool oc = agent == "opencode";
    const bool ag = agent == "agy";
    const bool cx = agent == "codex";
    const std::string model = c ? c->get("llm_model") : std::string();
    m_agent_lbl->SetLabel(wxString::FromUTF8(agent == "anthropic" ? "Anthropic API" : agent == "openai" ? "OpenAI-compatible API" : agent == "ollama" ? "Ollama" : oc ? "opencode" : ag ? "Antigravity" : cx ? "Codex" : "Claude Code") + (model.empty() ? wxString() : wxString::FromUTF8(" \xC2\xB7 ") + wxString::FromUTF8(model)));
    wxString why;
    if (llm_agent_is_api(agent)) {
        if (agent != "ollama" && !llm_api_key_present(agent)) why = _L("No API key. Open the settings to set it.");
        else if (model.empty()) why = _L("Choose a model. Open the settings.");
    } else if (llm_agent_executable().empty()) why = oc ? _L("opencode was not found. Open the settings to point to it.") : ag ? _L("agy was not found. Open the settings to point to it.") : cx ? _L("codex was not found. Open the settings to point to it.") : _L("Claude Code was not found. Open the settings to point to it.");
    else if (oc && model.empty()) why = _L("opencode needs a model (provider/model). Open the settings.");
    m_setup_lbl->SetLabel(why);
    m_setup_lbl->Show(!why.empty());
    m_setup_lbl->Wrap(std::max(FromDIP(200), GetClientSize().x - FromDIP(16)));
    Layout();
}

// The "Try asking" prompts are for the first sessions; the Settings checkbox (llm_hide_suggestions) turns them off for good.
void LlmPanel::show_examples(bool on)
{
    AppConfig* c = wxGetApp().app_config;
    // Hidden while the Settings section is open: both do not fit the pane.
    m_examples->Show(on && !(m_settings && m_settings->IsShown()) && !(c && c->get("llm_hide_suggestions") == "1"));
    Layout();
}

void LlmPanel::on_tool(const std::string& raw)
{
    const wxColour grey(110, 110, 110);
    for (const std::string& n : action_names(raw)) {
        m_turn.note(NativeCommands::instance(), n);
        append(wxString::FromUTF8("  \xE2\x80\xA2 ") + words(n) + "\n", is_read_only(n) ? wxColour(150, 150, 150) : grey);
        m_status->SetLabel(words(n) + "...");
    }
    if (m_raw->GetValue()) append(wxString("      ") + wxString::FromUTF8(raw) + "\n", wxColour(160, 160, 160));
}

void LlmPanel::new_chat()
{
    m_session_id.clear();
    m_hist.clear();
    m_result->Hide();
    show_examples(true);
    m_files.clear();
    refresh_attachments();
    render();
}

void LlmPanel::stop()
{
    if (m_run) m_run->cancel();
}

void LlmPanel::send()
{
    if (m_busy) return;
    const wxString text = m_input->GetValue().Trim().Trim(false);
    if (text.IsEmpty()) return;
    m_input->Clear();
    append(_L("You") + ": ", wxColour(0, 122, 116), true);
    append(text + "\n", m_fg);
    m_undo_at_start = m_undo_depth();
    m_turn = LlmTurnStats();
    m_result->Hide();
    show_examples(false);
    set_busy(true);
    // Attachments ride in the prompt as paths: the agent reads them (images, PDFs, text) or imports them (CAD files).
    std::string prompt(text.ToUTF8());
    std::vector<std::string> dirs;
    if (!m_files.empty()) {
        prompt += "\n\nAttached files. Read images, PDFs and text with the Read tool; a CAD file (STEP, SolidWorks, Fusion, Inventor, FreeCAD, Rhino, IGES...) is imported with design_import_step, giving it the path:";
        for (const std::string& f : m_files) {
            prompt += "\n- " + f;
            const std::string d = boost::filesystem::path(f).parent_path().string();
            if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
        }
        append("  [" + wxString::Format(_L("%d attached"), int(m_files.size())) + "]\n", wxColour(110, 110, 110));
    }
    if (m_view->GetValue()) prompt += "\n\nFirst look at the current viewport with window_screenshot {target: \"canvas\"}.";
    m_files.clear();
    refresh_attachments();

    std::weak_ptr<bool> alive = m_alive;
    m_run = llm_agent_start(prompt, m_session_id, dirs,
        [this, alive](const LlmEvent& e) {
            if (alive.expired() || !*alive.lock()) return;
            switch (e.kind) {
            case LlmEvent::Text:   append(wxString::FromUTF8(e.text) + "\n", m_fg); break;
            case LlmEvent::Tool:   on_tool(e.text); break;
            case LlmEvent::Result:
                if (!e.session_id.empty()) m_session_id = e.session_id;
                if (e.error) append(wxString::FromUTF8(e.text) + "\n", wxColour(190, 40, 40));
                break;
            }
        },
        [this, alive](bool ok, const std::string& err) {
            if (alive.expired() || !*alive.lock()) return;
            // One turn = one undo step: keep the snapshot taken before the turn's first edit, drop the rest.
            if (m_undo_depth() > m_undo_at_start + 1) m_drop_undo_to(m_undo_at_start + 1);
            if (!ok) append(wxString::FromUTF8(err) + "\n", wxColour(190, 40, 40));
            append("\n", m_fg);
            m_run.reset();
            set_busy(false);
            BOOST_LOG_TRIVIAL(info) << "Assistant turn: " << m_turn.summary();
            if (m_undo_depth() > m_undo_at_start) {   // agy streams no tool events, so the undo stack is the source of truth
                const int changes = m_turn.edits + m_turn.creates + m_turn.wipes;
                wxString  text    = changes > 0 ? wxString::Format(_L("%d changes in this turn"), changes) : _L("This turn changed the design");
                // The telemetry: a delete followed by creates means the part was drawn again instead of edited.
                if (m_turn.recreated > 0) text += wxString::Format(_L(" (%d created after a delete)"), m_turn.recreated);
                m_result_lbl->SetLabel(text);
                m_result->Show();
                Layout();
            }
            m_input->SetFocus();
        });
}

}} // namespace Slic3r::GUI
