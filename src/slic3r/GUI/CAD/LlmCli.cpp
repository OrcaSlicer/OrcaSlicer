#include "slic3r/GUI/CAD/LlmCli.hpp"
#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CAD/LlmPrompt.hpp"

#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/process.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <memory>
#include <ios>
#include <iterator>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

namespace fs = boost::filesystem;
namespace bp = boost::process;
using json   = nlohmann::json;

// The name the agents know the app's MCP server by, as `orcaslicer mcp add` and the Preferences setups name it.
constexpr const char* kServer = "orcaslicer";
const std::string      kPrefix = std::string("mcp__") + kServer + "__";   // how Claude Code names its tools

constexpr const char* kLookAtViewport = "First look at the current viewport with window_screenshot {target: \"canvas\"}.";

bool is_image(const std::string& path)
{
    std::string ext = fs::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" || ext == ".webp";
}

std::string clip(std::string s, size_t n)
{
    if (s.size() > n) { s.resize(n); s += "..."; }
    return s;
}

// The bridge as an MCP server entry of the agents that take `{command, args, env}`. The token is the Assistant's own (ORCA_MCP_TOKEN, which
// the bridge prefers to the install's token in the discovery file): the endpoint holds every call on it to llm_call_refusal(), whatever the
// agent does. It lives in memory until the app quits and is written only into the private config of one run.
json bridge_server(const LlmCliSettings& s)
{
    return {{"command", s.bridge[0]}, {"args", std::vector<std::string>(s.bridge.begin() + 1, s.bridge.end())}, {"env", {{"ORCA_MCP_TOKEN", s.endpoint.token}}}};
}

// A file only the user can read, from its first byte.
void write_private(const fs::path& path, const std::string& content)
{
    boost::system::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    { boost::nowide::ofstream touch(path.string()); }
    fs::permissions(path, fs::owner_read | fs::owner_write, ec);
    boost::nowide::ofstream(path.string(), std::ios::trunc) << content;
}

void emit_tool(const std::function<void(const LlmEvent&)>& emit, const std::string& text, std::vector<std::string> commands)
{
    LlmEvent e;
    e.kind     = LlmEvent::Tool;
    e.text     = text;
    e.commands = std::move(commands);
    emit(e);
}

// Links a CLI's sign-in into its private folder: never a copy. A folder of an earlier turn has the link already.
void link_login(const fs::path& target, const fs::path& link, const std::string& cli)
{
    boost::system::error_code ec;
    if (fs::is_symlink(fs::symlink_status(link, ec))) return;
    fs::create_symlink(target, link, ec);
    if (ec)
        throw std::runtime_error("the sign-in of " + cli + " could not be linked into the chat's private folder (" + ec.message() +
                                 "); on Windows this needs Developer Mode or administrator rights");
}

json parse_json_line(const std::string& line)
{
    if (line.empty() || line[0] != '{') return json();
    return json::parse(line, nullptr, false);
}

// ---- Claude Code -------------------------------------------------------------------------------------------------------------------

class ClaudeAgent final : public LlmCliAgent
{
public:
    std::string id() const override { return "claude"; }
    std::string label() const override { return "Claude Code"; }

    void write(LlmCliLaunch& out, const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& dir,
               const fs::path& files) override
    {
        const fs::path cfg = dir / "claude.mcp.json";   // outside the start folder and `files`, so a Read of it is refused
        write_private(cfg, json{{"mcpServers", {{kServer, bridge_server(s)}}}}.dump());
        out.scratch.push_back(cfg);
        // Only the app's three tools are pre-approved. Read, the one built-in tool of the run (--tools), is not: a bare Read in this list approves
        // any path, the printer presets with their API key and ~/.ssh among them. Inside the folders the run is given (`files`, --add-dir, and
        // its own empty start folder) a read needs no approval; anywhere else dontAsk refuses it.
        const std::string allowed = kPrefix + "tool_list," + kPrefix + "tool_describe," + kPrefix + "tool_call";
        out.args = {"-p", llm_cli_prompt(input), "--output-format", "stream-json", "--verbose", "--mcp-config", cfg.string(), "--strict-mcp-config",
                    "--allowedTools", allowed,
                    // No other built-in tool exists, whatever Claude Code adds later or the user's settings allow (PowerShell and Monitor run
                    // commands), and the user's default permission mode (bypassPermissions, say) does not apply to this run.
                    "--tools", "Read", "--permission-mode", "dontAsk",
                    // An allow rule for Read in the user's own settings would approve any path, whatever --permission-mode says. Those settings
                    // are not loaded; the project and local ones are the start folder's, which is empty.
                    "--setting-sources", "project,local",
                    // --allowedTools only pre-approves: an allow rule in the user's own settings still applies to a -p run. A deny on the command
                    // line wins over any allow.
                    "--disallowedTools", "Bash,Edit,Write,NotebookEdit,WebFetch,WebSearch",
                    "--append-system-prompt", kLlmSystemPrompt};
        out.args.push_back("--add-dir");
        out.args.push_back(files.string());
        if (!session_id.empty()) { out.args.push_back("--resume"); out.args.push_back(session_id); }
        if (!s.model.empty()) { out.args.push_back("--model"); out.args.push_back(s.model); }
    }

    void line(const std::string& text, const std::function<void(const LlmEvent&)>& emit) override
    {
        const json ev = parse_json_line(text);
        if (!ev.is_object()) return;
        const std::string type = ev.value("type", "");
        if (type == "assistant" && ev.contains("message") && ev["message"].contains("content") && ev["message"]["content"].is_array()) {
            for (const json& blk : ev["message"]["content"]) {
                const std::string bt = blk.value("type", "");
                if (bt == "text") {
                    LlmEvent e;
                    e.kind = LlmEvent::Text;
                    e.text = blk.value("text", "");
                    if (!e.text.empty()) emit(e);
                } else if (bt == "tool_use") {
                    std::string name = blk.value("name", "");
                    if (name == "ToolSearch") continue;   // Claude Code loading the app's tools: not an action
                    if (name.rfind(kPrefix, 0) == 0) name = name.substr(kPrefix.size());
                    const json in = blk.contains("input") ? blk["input"] : json::object();
                    emit_tool(emit, llm_tool_text(name, in), {llm_command_of(name, in)});
                }
            }
        } else if (type == "result") {
            LlmEvent e;
            e.kind       = LlmEvent::Result;
            e.text       = ev.value("result", "");
            e.session_id = ev.value("session_id", "");
            e.error      = ev.value("is_error", false);
            note_reply();
            emit(e);
        }
    }
};

// ---- opencode ----------------------------------------------------------------------------------------------------------------------

class OpencodeAgent final : public LlmCliAgent
{
public:
    std::string id() const override { return "opencode"; }
    std::string label() const override { return "opencode"; }

    std::string problem(const LlmCliSettings& s) const override
    {
        return s.model.empty() ? "opencode needs a model in the Assistant pane (Settings), written provider/model (see `opencode models`)" : std::string();
    }

    bool needs_model() const override { return true; }

    void check_executable(const LlmCliSettings& s) const override
    {
        // The isolation of write() (--standalone + private config) exists from opencode 2; v1 would run with the user's global config.
        bp::ipstream vout;
        bp::child    vc(fs::path(s.exe), "--version", bp::std_out > vout, bp::std_err > bp::null, bp::std_in.close());
        std::string  ver;
        std::getline(vout, ver);
        vc.wait();
        const size_t digit = ver.find_first_of("0123456789");
        if (digit == std::string::npos || std::atoi(ver.c_str() + digit) < 2)
            throw std::runtime_error("opencode 2 or newer is required (found '" + ver + "'); set the path of a newer one in the Assistant pane (Settings)");
    }

    void write(LlmCliLaunch& out, const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& dir,
               const fs::path& files) override
    {
        // opencode reads ONLY this config (its own XDG_CONFIG_HOME): the user's global servers and shell access are not in play. Everything,
        // named here or not, is denied ("*", which sorts first, so what follows wins), never "ask": with no one to answer, a prompt would hang
        // the turn. Allowed: reading, the app's MCP tools and the sandboxed JavaScript `execute` tool opencode calls them through (no shell,
        // no require, no filesystem). Verified with opencode 2.4.2. It parks oversized tool results in its data dir and reads them back.
        json ext = {{"*", "deny"}, {files.string() + "/**", "allow"}};
        ext[s.home + "/.local/share/opencode/tool-output/**"] = "allow";
        const json cfg = {
            {"permission", {{"*", "deny"}, {"read", "allow"}, {"glob", "allow"}, {"grep", "allow"}, {"execute", "allow"},
                            {std::string(kServer) + "_*", "allow"}, {"external_directory", ext}}},
            {"mcp", {{kServer, {{"type", "local"}, {"command", s.bridge}, {"enabled", true}, {"environment", {{"ORCA_MCP_TOKEN", s.endpoint.token}}}}}}},
            {"autoupdate", false}};
        const fs::path config = dir / "opencode-config";
        write_private(config / "opencode/opencode.json", cfg.dump());
        out.scratch.push_back(config / "opencode/opencode.json");
        out.env.push_back({"XDG_CONFIG_HOME", config.string()});
        out.args = {"run", "--standalone", "--format", "json", "--model", s.model};
        if (!session_id.empty()) { out.args.push_back("--session"); out.args.push_back(session_id); }
        out.args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + llm_cli_prompt(input));
    }

    void line(const std::string& text, const std::function<void(const LlmEvent&)>& emit) override
    {
        // opencode --format json: step_start / text / tool_use / step_finish, each with sessionID and a "part".
        const json ev = parse_json_line(text);
        if (!ev.is_object()) return;
        const std::string type = ev.value("type", "");
        m_session              = ev.value("sessionID", m_session);
        const json part        = ev.contains("part") ? ev["part"] : json::object();
        if (type == "text") {
            LlmEvent e;
            e.kind = LlmEvent::Text;
            e.text = part.value("text", "");
            m_text = e.text;
            if (!e.text.empty()) emit(e);
        } else if (type == "tool_use") {
            const json in = part.contains("state") && part["state"].contains("input") ? part["state"]["input"] : json::object();
            const std::string tool = part.value("tool", "");
            const std::string code = in.value("code", in.dump());
            // `execute` and `search` run a script, whose calls read tools.orcaslicer.tool_call({tool: "name" or with ["orcaslicer"].
            std::vector<std::string> commands;
            if (tool == "execute" || tool == "search") {
                static const std::regex call(R"re(orcaslicer(?:"\])?\.tool_call\(\{[^}]*?tool"?\s*:\s*["']([A-Za-z0-9_]+))re");
                for (std::sregex_iterator it(code.begin(), code.end(), call), end; it != end; ++it) commands.push_back((*it)[1]);
            } else
                commands.push_back(tool);
            emit_tool(emit, tool + "  " + clip(code, 200), std::move(commands));
        }
    }

    // opencode has no final "result" event: the last text is the reply.
    void finish(bool cancelled, const std::function<void(const LlmEvent&)>& emit) override
    {
        if (m_text.empty() || cancelled) return;
        LlmEvent e;
        e.kind       = LlmEvent::Result;
        e.text       = m_text;
        e.session_id = m_session;
        note_reply();
        emit(e);
    }

private:
    std::string m_session, m_text;
};

// ---- Antigravity (agy) -------------------------------------------------------------------------------------------------------------

class AgyAgent final : public LlmCliAgent
{
public:
    std::string id() const override { return "agy"; }
    std::string label() const override { return "Antigravity (agy)"; }

    void write(LlmCliLaunch& out, const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& dir,
               const fs::path& files) override
    {
        // agy has no per-run config switch, so it gets a private HOME holding only: a link to the user's sign-in, our MCP server, and an
        // allow-list. In headless mode anything not allowed is auto-denied: no shell, no writes outside the throwaway workspace, no reads
        // outside `files`. Verified with agy 1.0.1.
        const fs::path login = fs::path(s.home) / ".gemini/antigravity-cli";
        if (!fs::exists(login / "antigravity-oauth-token")) throw std::runtime_error("agy is not signed in: run `agy` once in a terminal and sign in");
        const fs::path agy_home = dir / "agy";
        const fs::path own      = agy_home / ".gemini/antigravity-cli";
        fs::create_directories(own);
        link_login(login / "antigravity-oauth-token", own / "antigravity-oauth-token", "agy");
        if (fs::exists(login / "installation_id")) link_login(login / "installation_id", own / "installation_id", "agy");
        const fs::path mcp = agy_home / ".gemini/config/mcp_config.json";
        write_private(mcp, json{{"mcpServers", {{kServer, bridge_server(s)}}}}.dump());
        out.scratch.push_back(mcp);
        json sj = {{"trustedWorkspaces", {out.start_dir}},
                   {"permissions", {{"allow", {std::string("mcp(") + kServer + "/*)", "read_file(" + files.string() + ")"}}}}};
        if (!s.model.empty()) sj["model"] = s.model;
        write_private(own / "settings.json", sj.dump());
        out.env.push_back({"HOME", agy_home.string()});
        out.env.push_back({"USERPROFILE", agy_home.string()});   // the home folder on Windows
        out.args = {"--sandbox"};
        if (!session_id.empty()) out.args.push_back("--continue");
        // --print takes the prompt as its value, so it goes last.
        out.args.push_back("--print");
        out.args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + llm_cli_prompt(input));
    }

    // agy --print writes the final answer as plain text.
    void line(const std::string& text, const std::function<void(const LlmEvent&)>&) override { m_text += text + "\n"; }

    void finish(bool cancelled, const std::function<void(const LlmEvent&)>& emit) override
    {
        if (m_text.empty() || cancelled) return;
        LlmEvent t;
        t.kind = LlmEvent::Text;
        t.text = m_text;
        emit(t);
        LlmEvent e;
        e.kind       = LlmEvent::Result;
        e.text       = m_text;
        e.session_id = "agy";   // the conversation is in its private home
        note_reply();
        emit(e);
    }

    // agy ends the whole turn when the model reaches for a tool that is not allowed; say so in plain words.
    std::string failure(const std::string& err, int code) const override
    {
        if (const size_t p = err.find("required the \""); p != std::string::npos) {
            const size_t q = err.find('"', p + 14);
            return "The agent tried to use a tool that is not allowed here (" + err.substr(p + 14, q == std::string::npos ? 0 : q - p - 14) +
                   "), so the request was stopped. Rephrase it as a design request.";
        }
        return LlmCliAgent::failure(err, code);
    }

private:
    std::string m_text;
};

// ---- Codex -------------------------------------------------------------------------------------------------------------------------

class CodexAgent final : public LlmCliAgent
{
public:
    std::string id() const override { return "codex"; }
    std::string label() const override { return "Codex"; }

    void write(LlmCliLaunch& out, const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& dir,
               const fs::path&) override
    {
        // codex reads ONLY this CODEX_HOME: the user's global MCP servers and rules are not in play. The shell and file-edit tools are
        // switched off (not just refused), MCP calls are pre-approved because a headless turn has nobody to ask, and the sandbox is
        // read-only. The sign-in is a link, never a copy. With no tool that reads files, the attachments go with the message: images with
        // --image, text in it. Verified with codex-cli 0.167.0.
        const fs::path cx_home = dir / "codex";
        fs::create_directories(cx_home);
        const fs::path auth = fs::path(s.home) / ".codex/auth.json";
        if (fs::exists(auth)) link_login(auth, cx_home / "auth.json", "Codex");
        std::ostringstream cf;
        cf << "web_search = \"disabled\"\n[features]\nshell_tool = false\nunified_exec = false\napply_patch_freeform = false\nview_image = false\n"
           << "[mcp_servers." << kServer << "]\ncommand = " << json(s.bridge[0]).dump() << "\nargs = "
           << json(std::vector<std::string>(s.bridge.begin() + 1, s.bridge.end())).dump() << "\ndefault_tools_approval_mode = \"approve\"\n"
           << "[mcp_servers." << kServer << ".env]\nORCA_MCP_TOKEN = " << json(s.endpoint.token).dump() << "\n";
        write_private(cx_home / "config.toml", cf.str());
        out.scratch.push_back(cx_home / "config.toml");
        out.env.push_back({"CODEX_HOME", cx_home.string()});
        out.args = {"exec"};
        if (!session_id.empty()) { out.args.push_back("resume"); out.args.push_back("--last"); }
        for (const char* a : {"--skip-git-repo-check", "--json", "-c", "sandbox_mode=\"read-only\""}) out.args.push_back(a);
        if (!s.model.empty()) { out.args.push_back("-m"); out.args.push_back(s.model); }
        for (const std::string& f : input.files)
            if (is_image(f)) out.args.push_back("--image=" + f);
        LlmApiAttachments att;
        std::string       prompt = std::string(kLlmSystemPrompt) + "\n\n" + llm_api_prompt(input, att);
        if (input.look_at_viewport) prompt += std::string("\n\n") + kLookAtViewport;
        // The message carries whole text files, too long for a command line: it goes in on stdin ("-").
        out.stdin_file = dir / "prompt.txt";
        write_private(out.stdin_file, prompt);
        out.scratch.push_back(out.stdin_file);
        out.args.push_back("-");
        out.extra_before_prompt = true;
    }

    void line(const std::string& text, const std::function<void(const LlmEvent&)>& emit) override
    {
        // codex exec --json: thread.started / item.started|completed {mcp_tool_call, agent_message, error} / turn.completed.
        const json ev = parse_json_line(text);
        if (!ev.is_object()) return;
        const std::string type = ev.value("type", "");
        const json        item = ev.contains("item") && ev["item"].is_object() ? ev["item"] : json::object();
        const std::string it   = item.value("type", "");
        if (type == "item.completed" && it == "agent_message") {
            LlmEvent e;
            e.kind = LlmEvent::Text;
            e.text = item.value("text", "");
            m_text = e.text;
            if (!e.text.empty()) emit(e);
        } else if (type == "item.started" && it == "mcp_tool_call") {
            const std::string name = item.value("tool", "");
            const json        args = item.contains("arguments") ? item["arguments"] : json::object();
            emit_tool(emit, llm_tool_text(name, args), {llm_command_of(name, args)});
        }
    }

    // Codex has no final "result" event either: the last message is the reply, and the conversation lives in its private home.
    void finish(bool cancelled, const std::function<void(const LlmEvent&)>& emit) override
    {
        if (m_text.empty() || cancelled) return;
        LlmEvent e;
        e.kind       = LlmEvent::Result;
        e.text       = m_text;
        e.session_id = "codex";   // the conversation is in its private home
        note_reply();
        emit(e);
    }

private:
    std::string m_text;
};

} // namespace

std::string LlmCliAgent::failure(const std::string& stderr_text, int exit_code) const
{
    return stderr_text.empty() ? "the agent exited with code " + std::to_string(exit_code) : stderr_text;
}

LlmCliLaunch LlmCliAgent::prepare(const LlmCliSettings& settings, const LlmTurnInput& input, const std::string& session_id, const fs::path& dir)
{
    const fs::path files = dir / "files";
    const fs::path start = dir / "ws";   // empty, and the same for every turn: a CLI keeps a session by the folder it ran in
    fs::create_directories(files);
    fs::create_directories(start);
    LlmCliLaunch out;
    out.start_dir = start.string();
    write(out, settings, input, session_id, dir, files);
    // opencode takes its project folder, which it may read, from PWD: without this it is the folder the app was started from.
    out.env.push_back({"PWD", out.start_dir});
    return out;
}

namespace {

template<class Agent> std::unique_ptr<LlmCliAgent> make_agent() { return std::make_unique<Agent>(); }

// Every CLI agent, the default one first.
const std::pair<const char*, std::unique_ptr<LlmCliAgent> (*)()> kAgents[] = {
    {"claude", make_agent<ClaudeAgent>},
    {"opencode", make_agent<OpencodeAgent>},
    {"agy", make_agent<AgyAgent>},
    {"codex", make_agent<CodexAgent>},
};

} // namespace

std::vector<std::string> llm_cli_agent_ids()
{
    std::vector<std::string> ids;
    for (const auto& a : kAgents) ids.push_back(a.first);
    return ids;
}

std::unique_ptr<LlmCliAgent> llm_cli_agent(const std::string& id)
{
    const std::string wanted = id.empty() ? std::string(kAgents[0].first) : id;
    for (const auto& a : kAgents)
        if (wanted == a.first) return a.second();
    return nullptr;
}

std::string llm_cli_prompt(const LlmTurnInput& input)
{
    std::string prompt = input.text;
    if (!input.files.empty()) {
        prompt += "\n\nAttached files. Read images, PDFs and text with the Read tool; a CAD file (STEP, SolidWorks, Fusion, Inventor, FreeCAD, Rhino, IGES...) is imported with design_import_step, giving it the path:";
        for (const std::string& f : input.files) prompt += "\n- " + f;
    }
    if (input.look_at_viewport) prompt += std::string("\n\n") + kLookAtViewport;
    return prompt;
}

}} // namespace Slic3r::GUI
