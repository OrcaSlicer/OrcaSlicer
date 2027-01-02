#ifndef slic3r_GUI_LlmAgent_hpp_
#define slic3r_GUI_LlmAgent_hpp_

// Runs one Assistant turn: a local agent CLI (Claude Code, opencode, agy, Codex; LlmCli.hpp) or the API loop of LlmApi.cpp, against this
// app's own MCP server. A CLI is the user's own install and keeps its own login; the pane's Settings only hold where it is, an optional
// model and extra arguments, for each agent separately.
// docs/HLSD/design-assistant.md

#include <boost/filesystem/path.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
class AppConfig;
namespace GUI {

// What the user sent in one message. The agents format it themselves: a CLI is told the paths, an API agent is given the content.
struct LlmTurnInput {
    std::string              text;
    std::vector<std::string> files;                  // attachments, as the paths the user picked
    bool                     look_at_viewport = false;   // start with a look at the viewport (agents that can see images)
};

// An agent the user can choose.
// What an attached file is, told by its name alone.
enum class LlmFileKind {
    Image,
    Text,
    Pdf,
    Cad,     // design_import_step is for these: the app reads them itself
    Other,
};
LlmFileKind llm_file_kind(const std::string& path);

struct LlmAgentChoice {
    std::string id;      // the value of the llm_agent setting
    std::string label;   // "Claude Code"
};
// Every agent, the CLIs (LlmCli.cpp) and then the APIs (LlmApi.cpp): each is listed once, there. The first is the default.
std::vector<LlmAgentChoice> llm_agents();
// The label of this id; of the default agent for an id that is not listed.
std::string llm_agent_label(const std::string& id);

// The Preferences keys of the settings that differ from one agent to the next, written `<key>.<agent>` ("llm_model.opencode"): a model
// name for one agent is not one for another.
std::string llm_setting_key(const std::string& key, const std::string& agent);
// The selected agent's value of `key` (llm_cli_path, llm_model, llm_api_url or llm_cli_args), and where to write it.
std::string llm_setting(const AppConfig& cfg, const std::string& key);
void        llm_setting_set(AppConfig& cfg, const std::string& key, const std::string& value);
// Once: the values written before the settings were kept for each agent move to the agent that was selected, so that nobody loses them.
void llm_settings_migrate(AppConfig& cfg);

// Full path of the agent CLI: the Preferences path if set, else `claude` on PATH or where its installer puts it. Empty when absent.
std::string llm_agent_executable();

// One thing the agent did while it worked, in the order it did it.
struct LlmEvent {
    enum Kind { Text, Tool, Result } kind = Text;
    std::string text;         // Text: the agent's words. Tool: "name  {arguments}". Result: the final reply.
    std::vector<std::string> commands;   // Tool only: the commands the call ran, in order
    std::string session_id;   // Result only: what continues the conversation (llm_agent_start keeps it in the LlmConversation)
    bool        error = false;
};

// One conversation with one agent: the agent, the session that continues it, and a private folder (only the user can enter it) with the
// copies of the attachments, the pasted images and what a CLI keeps of the session. All of it goes with the object.
class LlmConversation {
public:
    explicit LlmConversation(std::string agent) : m_agent(std::move(agent)) {}
    ~LlmConversation() { remove(); }
    LlmConversation(const LlmConversation&)            = delete;
    LlmConversation& operator=(const LlmConversation&) = delete;

    const std::string& agent() const { return m_agent; }
    std::string        session_id;   // "" until a turn has replied

    const boost::filesystem::path& dir();         // made on first use
    boost::filesystem::path        files_dir();   // the one folder an agent may read
    bool holds(const std::string& file) const;    // whether the file is one of files_dir()
    // The path a CLI is given for an attachment: a copy in files_dir(), so that it reads that folder and no other, on every turn. A CAD
    // file keeps its own path, since the app reads it. Throws std::runtime_error when the file cannot be copied.
    std::string take(const std::string& file);
    // Drops the session and the folder now (the destructor does too).
    void remove();

private:
    const std::string       m_agent;
    boost::filesystem::path m_dir;
    std::once_flag          m_made;
};

class LlmAgentRun {
public:
    virtual ~LlmAgentRun() = default;
    virtual void cancel() = 0;   // kills the agent process; `done` then reports "stopped"
};

// Start one agent turn. Runs on a worker thread; `on_event` and `done` are called on the UI thread, `done` exactly once
// (ok=false carries the reason). `conversation` is continued, and kept alive until the run is over; its agent must be the selected one.
// A CLI may read inside the conversation's files folder (and only there) besides driving the MCP. Only one run at a time: a second call while one is in flight is refused
// through `done` and returns null.
// A run that Stop can reach at any moment: whoever starts something that can be stopped says how, and if Stop was pressed before that,
// it is stopped there and then.
class LlmRun final : public LlmAgentRun {
public:
    void cancel() override;
    void set_stopper(std::function<void()> stop);   // empty when what it stops has ended
    bool cancelled();

private:
    std::mutex            m_mutex;
    std::function<void()> m_stop;
    bool                  m_cancelled = false;
};

std::shared_ptr<LlmAgentRun> llm_agent_start(const LlmTurnInput& input, std::shared_ptr<LlmConversation> conversation,
                                             std::function<void(const LlmEvent&)> on_event,
                                             std::function<void(bool ok, const std::string& err)> done);

// Convenience for the Preferences Test button: one turn, only the final reply.
void llm_agent_run(const std::string& prompt, std::function<void(bool ok, const std::string& text)> done);

}} // namespace Slic3r::GUI

#endif
