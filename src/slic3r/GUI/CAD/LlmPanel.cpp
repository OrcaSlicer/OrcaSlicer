#include "slic3r/GUI/CAD/LlmPanel.hpp"
#include "slic3r/GUI/CAD/LlmChat.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmCli.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CAD/LlmRender.hpp"
#include "slic3r/GUI/CommandCatalog.hpp"
#include "slic3r/GUI/NativeCommands.hpp"
#include <boost/log/trivial.hpp>
#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/Widgets/WebView.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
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
#include <boost/system/error_code.hpp>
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

LlmPanel::LlmPanel(wxWindow* parent, std::function<void()> begin_turn, std::function<size_t()> end_turn, std::function<void()> undo_turn,
                   std::function<void(const std::string&)> keep_chat)
    : wxPanel(parent, wxID_ANY)
    , m_fg(StateColor::darkModeColorFor(wxColour("#262E30")))
    , m_begin_turn(std::move(begin_turn))
    , m_end_turn(std::move(end_turn))
    , m_undo_turn(std::move(undo_turn))
    , m_keep_chat(std::move(keep_chat))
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
        // The page has no script (its policy forbids it): the pane scrolls it to the end itself once it is loaded.
        m_web->Bind(wxEVT_WEBVIEW_LOADED, [this](wxWebViewEvent&) { m_web->RunScript("window.scrollTo(0,1e9)"); });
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
        // The settings and the conversation do not fit a floating pane together, and a web view given no height keeps painting
        // where it was, over the settings.
        (m_web ? static_cast<wxWindow*>(m_web) : m_log)->Show(!m_settings->IsShown());
        m_input->Show(!m_settings->IsShown());
        if (!m_settings->IsShown() && wxGetApp().app_config) wxGetApp().app_config->save();
        refresh_header();
        show_examples(m_hist.empty());
    });
    Bind(wxEVT_SHOW, [this](wxShowEvent& e) { if (e.IsShown()) refresh_header(); e.Skip(); });
    refresh_header();
    m_files_lbl->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) {
        // A pasted image that is taken back leaves the folder the agent reads.
        boost::system::error_code ec;
        for (const std::string& f : m_files)
            if (m_conversation && m_conversation->holds(f)) boost::filesystem::remove(f, ec);
        m_files.clear();
        refresh_attachments();
    });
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
    end_conversation();
}

// The session and the private folder, pasted images included, go now: a run being cancelled may still hold the object.
void LlmPanel::end_conversation()
{
    if (m_conversation) m_conversation->remove();
    m_conversation.reset();
}

// The selected agent's id.
static std::string chosen_agent()
{
    const AppConfig*  c     = wxGetApp().app_config;
    const std::string agent = c ? c->get("llm_agent") : std::string();
    return agent.empty() ? llm_agents().front().id : agent;
}

LlmConversation& LlmPanel::conversation()
{
    if (!m_conversation) m_conversation = std::make_shared<LlmConversation>(chosen_agent());
    return *m_conversation;
}

// The settings live here, in the pane, not in Preferences: a tab in the Preferences row pushed the Developer tab out of view, and the
// settings only matter to this pane. Every control writes straight to app_config, so the next turn sees it.
void LlmPanel::build_settings()
{
    AppConfig* cfg = wxGetApp().app_config;
    if (cfg) llm_settings_migrate(*cfg);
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
    const std::vector<LlmAgentChoice> agents = llm_agents();
    auto* agent = new wxChoice(m_settings, wxID_ANY);
    int sel = 0;
    for (size_t i = 0; i < agents.size(); ++i) {
        agent->Append(wxString::FromUTF8(agents[i].label));
        if (cfg && cfg->get("llm_agent") == agents[i].id) sel = int(i);
    }
    agent->SetSelection(sel);
    row(_L("Agent"), agent, _L("A local agent CLI runs with a private config: it gets the app's MCP server and may read the files you attach, with no shell and no writing. The API agents run the tool loop inside this app. Another agent starts a new conversation with the next message."));
    agent->Bind(wxEVT_CHOICE, [this, agent, agents](wxCommandEvent&) {
        const int i = agent->GetSelection();
        if (i >= 0 && i < int(agents.size()) && wxGetApp().app_config) wxGetApp().app_config->set("llm_agent", agents[size_t(i)].id);
        // The fields show the new agent's own values.
        if (wxGetApp().app_config)
            for (const auto& f : m_per_agent) f.first->ChangeValue(wxString::FromUTF8(llm_setting(*wxGetApp().app_config, f.second)));
        refresh_header();
    });
    // Each of these is kept for the selected agent (llm_setting): a model written for one agent is not one for another.
    auto text = [&](const wxString& label, const char* key, const wxString& tip) {
        auto* t = new wxTextCtrl(m_settings, wxID_ANY, cfg ? wxString::FromUTF8(llm_setting(*cfg, key)) : wxString());
        row(label, t, tip);
        m_per_agent.push_back({t, key});
        t->Bind(wxEVT_TEXT, [this, t, key](wxCommandEvent&) {
            if (wxGetApp().app_config) llm_setting_set(*wxGetApp().app_config, key, std::string(t->GetValue().ToUTF8()));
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
    m_save_box = new wxCheckBox(m_settings, wxID_ANY, _L("Save the chat in this project"));
    m_save_box->SetValue(m_save_chat);
    m_save_box->SetToolTip(_L("Off unless you turn it on. When on, the chat is saved inside the project file (.3mf), comes back when the project is opened, and whoever gets the file can read it. Published and sliced files never carry it. This choice belongs to the project."));
    m_save_box->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { m_save_chat = m_save_box->GetValue(); m_newer_chat = false; store_chat(); });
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
    col->Add(m_save_box, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
    col->Add(btns, 0, wxALL, FromDIP(6));
    col->Add(note, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(6));
    m_settings->SetSizer(col);
    m_settings->Hide();
}



// The chat is rendered from m_hist as one page (LlmRender.cpp), or as the plain log when the platform has no web view.
void LlmPanel::render()
{
    if (m_render_pending) return;
    m_render_pending = true;
    CallAfter([this]() {
        m_render_pending = false;
        if (!m_web) {   // no web view on this platform: plain log
            m_log->Clear();
            for (const LlmLine& l : m_hist) {
                wxTextAttr attr;
                attr.SetTextColour(l.kind == LlmLineKind::User ? wxColour(0, 122, 116) : l.kind == LlmLineKind::Error ? wxColour(190, 40, 40)
                                   : l.kind == LlmLineKind::Tool && l.dim ? wxColour(128, 128, 128) : m_fg);
                wxFont f = m_log->GetFont();
                if (l.kind == LlmLineKind::User) f.SetWeight(wxFONTWEIGHT_BOLD);
                attr.SetFont(f);
                m_log->SetDefaultStyle(attr);
                m_log->AppendText(l.kind == LlmLineKind::User ? _L("You") + ": " + wxString::FromUTF8(l.text) + "\n" : wxString::FromUTF8(l.text));
            }
            m_log->ShowPosition(m_log->GetLastPosition());
            return;
        }
        const std::string bg = StateColor::darkModeColorFor(wxColour("#FFFFFF")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        const std::string fg = StateColor::darkModeColorFor(wxColour("#262E30")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        m_web->SetPage(wxString::FromUTF8(llm_chat_page(m_hist, fg, bg, std::string(_L("You").ToUTF8()))), "");
    });
}

void LlmPanel::focus_input() { m_input->SetFocus(); }

void LlmPanel::append(const wxString& text, LlmLineKind kind, bool dim, bool transient)
{
    m_hist.push_back({std::string(text.ToUTF8()), kind, dim, transient});
    render();
}

void LlmPanel::store_chat()
{
    // A chat this version cannot read stays in the project as it is, until the user clicks New chat or changes the box.
    if (m_keep_chat && !m_newer_chat) m_keep_chat(llm_chat_to_json({m_save_chat, m_hist}));
}

void LlmPanel::open_chat(const std::string& json)
{
    if (m_busy) {
        // The turn belongs to the project that is going away: its late events must not land in this one.
        *m_alive = false;
        m_alive  = std::make_shared<bool>(true);
        if (m_run) m_run->cancel();
        m_run.reset();
        if (m_end_turn) m_end_turn();
        set_busy(false);
    }
    // No session comes with a project: the next message starts a conversation of its own.
    end_conversation();
    LlmChat chat = llm_chat_from_json(json);
    m_save_chat  = chat.save;
    m_newer_chat = chat.newer;
    m_save_box->SetValue(m_save_chat);
    m_hist = std::move(chat.lines);
    if (!m_hist.empty())
        m_hist.push_back({std::string(_L("From the saved project. The assistant does not remember it: your next message starts a new conversation.").ToUTF8()) + "\n",
                          LlmLineKind::Tool, true, true});
    if (m_newer_chat)
        m_hist.push_back({std::string(_L("This project's chat was saved by a newer version and cannot be shown here. It stays in the project until you click New chat or change \"Save the chat in this project\" in Settings.").ToUTF8()) + "\n",
                          LlmLineKind::Tool, false, true});
    m_result->Hide();
    m_files.clear();
    refresh_attachments();
    show_examples(m_hist.empty());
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
    const fs::path file = conversation().files_dir() / fs::unique_path("paste-%%%%-%%%%.png");
    if (bmp.GetBitmap().ConvertToImage().SaveFile(wxString::FromUTF8(file.string()), wxBITMAP_TYPE_PNG))
        add_files({file.string()});
}

void LlmPanel::refresh_header()
{
    AppConfig* c = wxGetApp().app_config;
    const std::string agent = c ? c->get("llm_agent") : std::string();
    const std::unique_ptr<LlmCliAgent> cli = llm_cli_agent(agent);   // null for an API agent
    const wxString label = wxString::FromUTF8(llm_agent_label(agent));
    const std::string model = c ? llm_setting(*c, "llm_model") : std::string();
    // window_screenshot answers with an image, which only the CLI agents pass on to the model.
    m_view->Show(!llm_agent_is_api(agent));
    if (llm_agent_is_api(agent)) m_view->SetValue(false);
    m_agent_lbl->SetLabel(label + (model.empty() ? wxString() : wxString::FromUTF8(" \xC2\xB7 ") + wxString::FromUTF8(model)));
    wxString why;
    if (llm_agent_is_api(agent)) {
        if (agent != "ollama" && !llm_api_key_present(agent)) why = _L("No API key. Open the settings to set it.");
        else if (model.empty()) why = _L("Choose a model. Open the settings.");
    } else if (llm_agent_executable().empty()) why = format_wxstr(_L("%1% was not found. Open the settings to point to it."), label);
    else if (cli && cli->needs_model() && model.empty()) why = format_wxstr(_L("%1% needs a model (provider/model). Open the settings."), label);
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

void LlmPanel::on_tool(const LlmEvent& e)
{
    for (const std::string& n : e.commands) {
        if (n == "tool_list" || n == "tool_describe") continue;   // the agent finding its way
        m_turn.note(NativeCommands::instance(), n);
        append(wxString::FromUTF8("  \xE2\x80\xA2 ") + words(n) + "\n", LlmLineKind::Tool, is_read_only(n));
        m_status->SetLabel(words(n) + "...");
    }
    if (m_raw->GetValue()) append(wxString("      ") + wxString::FromUTF8(e.text) + "\n", LlmLineKind::Tool, true, true);   // not saved: arguments can hold paths
}

void LlmPanel::new_chat()
{
    end_conversation();
    m_newer_chat = false;
    m_hist.clear();
    m_result->Hide();
    show_examples(true);
    m_files.clear();
    refresh_attachments();
    render();
    store_chat();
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
    // A session belongs to the agent that started it: another agent starts its own, taking over the images pasted for this message.
    if (m_conversation && m_conversation->agent() != chosen_agent()) {
        auto next = std::make_shared<LlmConversation>(chosen_agent());
        boost::system::error_code ec;
        for (std::string& f : m_files)
            if (m_conversation->holds(f)) {
                const boost::filesystem::path to = next->files_dir() / boost::filesystem::path(f).filename();
                boost::filesystem::rename(f, to, ec);
                if (!ec) f = to.string();
            }
        m_conversation = std::move(next);
        if (!m_hist.empty()) append(_L("New agent: it does not see the messages above.") + "\n", LlmLineKind::Tool, false, true);
    }
    conversation();
    append(text, LlmLineKind::User);
    store_chat();
    if (m_begin_turn) m_begin_turn();
    m_turn = LlmTurnStats();
    m_result->Hide();
    show_examples(false);
    set_busy(true);
    // The message goes to the agent as data (the words, the attached paths, the viewport request); each agent words it for its own model.
    LlmTurnInput input;
    input.text             = std::string(text.ToUTF8());
    input.files            = m_files;
    input.look_at_viewport = m_view->IsShown() && m_view->GetValue();
    if (!m_files.empty()) append("  [" + wxString::Format(_L("%d attached"), int(m_files.size())) + "]\n", LlmLineKind::Tool);
    m_files.clear();
    refresh_attachments();

    std::weak_ptr<bool> alive = m_alive;
    m_run = llm_agent_start(input, m_conversation,
        [this, alive](const LlmEvent& e) {
            if (alive.expired() || !*alive.lock()) return;
            switch (e.kind) {
            case LlmEvent::Text:   append(wxString::FromUTF8(e.text) + "\n", LlmLineKind::Reply); break;
            case LlmEvent::Tool:   on_tool(e); break;
            case LlmEvent::Result:
                if (e.error) append(wxString::FromUTF8(e.text) + "\n", LlmLineKind::Error);
                break;
            }
        },
        [this, alive](bool ok, const std::string& err) {
            if (alive.expired() || !*alive.lock()) return;
            // One turn = one undo step: the document keeps the snapshot taken before the turn's first edit and drops the rest.
            const size_t steps = m_end_turn ? m_end_turn() : 0;
            if (!ok) append(wxString::FromUTF8(err) + "\n", LlmLineKind::Error);
            append("\n", LlmLineKind::Reply);
            m_run.reset();
            set_busy(false);
            store_chat();
            BOOST_LOG_TRIVIAL(info) << "Assistant turn: " << m_turn.summary();
            if (steps > 0) {   // agy streams no tool events, so what the document counted is the source of truth
                const int changes = m_turn.edits + m_turn.creates + m_turn.wipes;
                wxString  text    = changes > 0 ? format_wxstr(_L_PLURAL("%1% change in this turn", "%1% changes in this turn", changes), changes)
                                               : _L("This turn changed the design");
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
