#ifndef slic3r_GUI_LlmPanel_hpp_
#define slic3r_GUI_LlmPanel_hpp_

// The Design tab's assistant chat: a wxAUI pane (dock it, or drag it out as a floating window) that drives the local agent
// CLI, or the app's own API loop, through llm_agent_start. docs/HLSD/design-assistant.md

#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmRender.hpp"
#include "slic3r/GUI/CAD/LlmTurn.hpp"

#include <wx/panel.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <cstddef>
#include <utility>
#include <wx/colour.h>
#include <wx/webview.h>
#include <wx/string.h>

class wxButton;
class wxCheckBox;
class wxPanel;
class wxStaticText;
class wxTextCtrl;

namespace Slic3r { namespace GUI {

class LlmPanel : public wxPanel
{
public:
    // `begin_turn` / `end_turn` bracket a turn's edits so that they are ONE undo step (the document's begin_group / end_group); `end_turn`
    // returns how many edits the turn made. `undo_turn` takes back the last undo step, which after a turn is the whole turn.
    // `keep_chat` is handed the chat as the project keeps it (LlmChat.hpp) whenever it changes.
    LlmPanel(wxWindow* parent, std::function<void()> begin_turn, std::function<size_t()> end_turn, std::function<void()> undo_turn,
             std::function<void(const std::string&)> keep_chat);
    ~LlmPanel() override;

    void focus_input();
    // The project is another one (new, opened, closed): show its chat ("" for none). The agent's conversation ends here; a turn in
    // flight is stopped and its document group closed, so call this before the document is dropped.
    void open_chat(const std::string& json);

private:
    void send();
    void stop();
    void new_chat();
    void store_chat();       // hand the chat to the project
    void end_conversation();   // drops the session and its private folder
    void append(const wxString& text, LlmLineKind kind, bool dim = false, bool transient = false);
    void set_busy(bool busy);
    void add_files(const std::vector<std::string>& paths);
    void paste_image();
    LlmConversation& conversation();   // the current one, started if there is none
    void refresh_attachments();
    void build_settings();   // the settings section, shown by the Settings button
    void refresh_header();   // agent + model, ready dot, setup hint
    void show_examples(bool on);
    void on_tool(const LlmEvent& e);
    void render();           // redraw the chat (web view, or the plain log when there is none)

    wxTextCtrl*   m_log    = nullptr;   // fallback when the platform has no web view
    wxWebView*    m_web    = nullptr;
    bool          m_render_pending = false;
    wxTextCtrl*   m_input  = nullptr;
    wxButton*     m_send   = nullptr;
    wxButton*     m_stop   = nullptr;
    wxButton*     m_new    = nullptr;
    wxButton*     m_attach = nullptr;
    wxCheckBox*   m_view   = nullptr;
    wxStaticText* m_files_lbl = nullptr;
    std::vector<std::string> m_files;   // attached files for the next message
    wxStaticText* m_status = nullptr;
    wxStaticText* m_agent_lbl = nullptr;   // header: "opencode · model"
    wxStaticText* m_setup_lbl = nullptr;   // header: why the agent is not ready
    wxButton*     m_gear      = nullptr;
    std::vector<std::pair<wxTextCtrl*, const char*>> m_per_agent;   // the settings fields that hold one value for each agent
    wxPanel*      m_settings  = nullptr;   // the settings section (hidden until the Settings button)
    wxCheckBox*   m_raw       = nullptr;   // show the raw tool call under each action
    wxCheckBox*   m_save_box  = nullptr;   // Settings: save the chat in this project
    bool          m_save_chat = false;     // this project's choice, saved with it
    bool          m_newer_chat = false;    // the project has a chat of a newer format, which is left alone
    wxPanel*      m_examples  = nullptr;   // empty state: click-to-fill prompts
    wxPanel*      m_result    = nullptr;   // end of turn: "N edits" + Undo this turn
    wxStaticText* m_result_lbl = nullptr;
    LlmTurnStats  m_turn;                // the commands this turn ran, counted
    std::vector<LlmLine> m_hist;           // what the log shows, so that it can be drawn again
    wxColour      m_fg;                  // body text colour of a reply

    std::function<void()>       m_begin_turn;
    std::function<size_t()>     m_end_turn;
    std::function<void()>       m_undo_turn;
    std::function<void(const std::string&)> m_keep_chat;
    std::shared_ptr<LlmAgentRun> m_run;
    std::shared_ptr<LlmConversation> m_conversation;   // the agent, its session and private folder; null until needed
    bool         m_busy          = false;
    // Callbacks outlive the panel only as long as this flag: a turn that finishes after the panel is gone does nothing.
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};

}} // namespace Slic3r::GUI

#endif
