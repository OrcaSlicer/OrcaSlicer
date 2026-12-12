#ifndef slic3r_GUI_LlmAgent_hpp_
#define slic3r_GUI_LlmAgent_hpp_

// Runs one Assistant turn: a local agent CLI (Claude Code, opencode, agy, Codex; LlmCli.hpp) or the API loop of LlmApi.cpp, against this
// app's own MCP server. A CLI is the user's own install and keeps its own login; the pane's Settings only hold where it is, an optional
// model and extra arguments, for each agent separately.
// docs/HLSD/design-assistant.md

#include <functional>
#include <memory>
#include <string>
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
    std::string session_id;   // Result only: pass it to the next llm_agent_start to continue the conversation
    bool        error = false;
};

class LlmAgentRun {
public:
    virtual ~LlmAgentRun() = default;
    virtual void cancel() = 0;   // kills the agent process; `done` then reports "stopped"
};

// Start one agent turn. Runs on a worker thread; `on_event` and `done` are called on the UI thread, `done` exactly once
// (ok=false carries the reason). `session_id` continues an earlier turn ("" starts a conversation). A CLI may read inside the folders of
// the attached files (and only them) besides driving the MCP. Only one run at a time: a second call while one is in flight is refused
// through `done` and returns null.
std::shared_ptr<LlmAgentRun> llm_agent_start(const LlmTurnInput& input, const std::string& session_id,
                                             std::function<void(const LlmEvent&)> on_event,
                                             std::function<void(bool ok, const std::string& err)> done);

// The conversation of a session id is over (new chat, pane closed): drops what the app kept for it, the in-memory messages of an API
// agent and the private folder of agy and Codex. Does nothing for an id it did not make.
void llm_agent_forget(const std::string& session_id);

// Convenience for the Preferences Test button: one turn, only the final reply.
void llm_agent_run(const std::string& prompt, std::function<void(bool ok, const std::string& text)> done);

}} // namespace Slic3r::GUI

#endif
