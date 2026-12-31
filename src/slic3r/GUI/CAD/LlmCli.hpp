#ifndef slic3r_GUI_LlmCli_hpp_
#define slic3r_GUI_LlmCli_hpp_

// The local agent CLIs (Claude Code, opencode, agy, Codex) behind one interface: what a run needs written for it, what it may do, and how
// its output reads. Each is one class and one line of the list in LlmCli.cpp; LlmAgent.cpp runs whichever one is selected.
// docs/HLSD/design-assistant.md

#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"

#include <boost/filesystem/path.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

// What a CLI turn is started with: the selected agent's settings, copied on the UI thread, and the endpoint it connects to.
struct LlmCliSettings
{
    std::string              exe;      // full path of the CLI
    std::string              model;
    std::string              extra;    // extra arguments, split on spaces
    std::string              home;     // the user's home folder, where the CLIs keep their sign-in
    std::vector<std::string> bridge;   // the stdio bridge a CLI runs as the app's MCP server: program, then arguments
    LlmMcpEndpoint           endpoint; // the Assistant's token goes into the CLI's private config
};

// What to run for a turn, after the agent has written whatever private config it needs.
struct LlmCliLaunch
{
    std::vector<std::string>                        args;
    std::vector<std::pair<std::string, std::string>> env;            // set on top of the app's environment
    std::string                                     start_dir;
    std::vector<boost::filesystem::path>            scratch;         // removed when the turn ends, whatever came of it (the token is in them)
    boost::filesystem::path                         stdin_file;      // the CLI's input, or empty for none
    bool                                            extra_before_prompt = false;   // the prompt is the last argument, so extras go before it
};

class LlmCliAgent
{
public:
    virtual ~LlmCliAgent() = default;
    virtual std::string id() const    = 0;   // the value of the llm_agent setting; also the executable's name
    virtual std::string label() const = 0;   // "Claude Code"

    // Why the agent cannot start with these settings, or "".
    virtual std::string problem(const LlmCliSettings&) const { return {}; }
    virtual bool needs_model() const { return false; }
    // Throws std::runtime_error when the executable cannot be used. Runs it, so: on the worker thread.
    virtual void check_executable(const LlmCliSettings&) const {}

    // Writes the private config of the run and says what to run. `dir` is the conversation's private folder: the run starts in an empty
    // folder of it and may read its "files" folder only; `input.files` are the paths the CLI is told. An empty `session_id` starts a
    // conversation. Throws std::runtime_error with a message fit for the user.
    LlmCliLaunch prepare(const LlmCliSettings& settings, const LlmTurnInput& input, const std::string& session_id,
                         const boost::filesystem::path& dir);
    // One line of the CLI's output: the events it holds, in order. Called on the worker thread, in order, one run per object.
    virtual void line(const std::string& text, const std::function<void(const LlmEvent&)>& emit) = 0;
    // The output is over; `cancelled` when the user stopped the run. Whatever the CLI only says at the end (a final reply it never
    // marked) is emitted here.
    virtual void finish(bool cancelled, const std::function<void(const LlmEvent&)>& emit) { (void) cancelled; (void) emit; }
    // The words for a run that failed, from what the CLI wrote to stderr (may be empty).
    virtual std::string failure(const std::string& stderr_text, int exit_code) const;
    // Whether the CLI ended well: its exit code, and a reply having come.
    bool replied() const { return m_replied; }

protected:
    // The CLI's own part of prepare(): `launch` has the start folder, `files` is the folder it may read.
    virtual void write(LlmCliLaunch& launch, const LlmCliSettings& settings, const LlmTurnInput& input, const std::string& session_id,
                       const boost::filesystem::path& dir, const boost::filesystem::path& files) = 0;
    void note_reply() { m_replied = true; }

private:
    bool m_replied = false;
};

// The ids of the CLI agents, the default one first.
std::vector<std::string> llm_cli_agent_ids();
// The CLI agent whose id this is ("" is the default); null for anything else (the API agents).
std::unique_ptr<LlmCliAgent> llm_cli_agent(const std::string& id);

// The message a CLI is given: the user's words, then the attachments as paths to read or import, then the viewport request.
std::string llm_cli_prompt(const LlmTurnInput& input);

}} // namespace Slic3r::GUI

#endif
