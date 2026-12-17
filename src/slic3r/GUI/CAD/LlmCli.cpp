#include "slic3r/GUI/CAD/LlmCli.hpp"
#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CAD/LlmPrompt.hpp"

#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/process.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <memory>
#include <ios>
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
    { std::ofstream touch(path.string()); }
    fs::permissions(path, fs::owner_read | fs::owner_write, ec);
    std::ofstream(path.string(), std::ios::trunc) << content;
}

void emit_tool(const std::function<void(const LlmEvent&)>& emit, const std::string& text)
{
    if (text.empty()) return;
    LlmEvent e;
    e.kind = LlmEvent::Tool;
    e.text = text;
    emit(e);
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

    LlmCliLaunch prepare(const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& scratch) override
    {
        LlmCliLaunch out;
        const fs::path cfg = scratch.string() + ".mcp.json";
        write_private(cfg, json{{"mcpServers", {{kServer, bridge_server(s)}}}}.dump());
        out.scratch.push_back(cfg);
        // Only the app's three tools are pre-approved. Read, the one built-in tool of the run (--tools), is not: a bare Read in this list approves
        // any path, the printer presets with their API key and ~/.ssh among them. Inside the folders the run is given (the attachments, --add-dir,
        // and its own empty start folder) a read needs no approval; anywhere else dontAsk refuses it.
        const std::string allowed = kPrefix + "tool_list," + kPrefix + "tool_describe," + kPrefix + "tool_call";
        const fs::path    home    = scratch.string() + ".cwd";
        boost::system::error_code ec;
        fs::create_directories(home, ec);
        fs::permissions(home, fs::owner_all, ec);
        out.scratch.push_back(home);
        out.start_dir = home.string();
        out.args = {"-p", llm_cli_prompt(input), "--output-format", "stream-json", "--verbose", "--mcp-config", cfg.string(), "--strict-mcp-config",
                    "--allowedTools", allowed,
                    // No other built-in tool exists, whatever Claude Code adds later or the user's settings allow (PowerShell and Monitor run
                    // commands), and the user's default permission mode (bypassPermissions, say) does not apply to this run.
                    "--tools", "Read", "--permission-mode", "dontAsk",
                    // --allowedTools only pre-approves: an allow rule in the user's own settings still applies to a -p run. A deny on the command
                    // line wins over any allow.
                    "--disallowedTools", "Bash,Edit,Write,NotebookEdit,WebFetch,WebSearch",
                    "--append-system-prompt", kLlmSystemPrompt};
        for (const std::string& d : llm_attachment_dirs(input)) { out.args.push_back("--add-dir"); out.args.push_back(d); }
        if (!session_id.empty()) { out.args.push_back("--resume"); out.args.push_back(session_id); }
        if (!s.model.empty()) { out.args.push_back("--model"); out.args.push_back(s.model); }
        return out;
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
                    emit_tool(emit, llm_tool_text(name, blk.contains("input") ? blk["input"] : json::object()));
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

    LlmCliLaunch prepare(const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& scratch) override
    {
        // The isolation below (--standalone + private config) exists from opencode 2; v1 would run with the user's global config.
        bp::ipstream vout;
        bp::child    vc(fs::path(s.exe), "--version", bp::std_out > vout, bp::std_err > bp::null, bp::std_in.close());
        std::string  ver;
        std::getline(vout, ver);
        vc.wait();
        const size_t digit = ver.find_first_of("0123456789");
        if (digit == std::string::npos || std::atoi(ver.c_str() + digit) < 2)
            throw std::runtime_error("opencode 2 or newer is required (found '" + ver + "'); set the path of a newer one in the Assistant pane (Settings)");
        LlmCliLaunch out;
        // opencode reads ONLY this config (its own XDG_CONFIG_HOME): the user's global servers and shell access are not in play. Everything is
        // denied except reading and the app's MCP server, whose tools opencode exposes through its sandboxed JavaScript `execute` tool (no
        // shell, no require, no filesystem). Verified with opencode 2.2.5.
        const fs::path dir = scratch.string() + ".oc";
        // Anything not listed is denied, never "ask": with no one to answer, a prompt would hang the turn. opencode parks oversized tool
        // results in its data dir and the agent reads them back from there.
        const char* home = std::getenv("HOME");
        json        ext  = {{"*", "deny"}, {"/tmp/**", "allow"}};
        if (home) ext[std::string(home) + "/.local/share/opencode/tool-output/**"] = "allow";
        for (const std::string& d : llm_attachment_dirs(input)) ext[d + "/**"] = "allow";
        const json cfg = {
            {"permission", {{"bash", "deny"}, {"edit", "deny"}, {"write", "deny"}, {"patch", "deny"}, {"webfetch", "deny"}, {"websearch", "deny"},
                            {"task", "deny"}, {"todowrite", "deny"}, {"skill", "deny"}, {"read", "allow"}, {"glob", "allow"}, {"grep", "allow"},
                            {"external_directory", ext}}},
            {"mcp", {{kServer, {{"type", "local"}, {"command", s.bridge}, {"enabled", true}, {"environment", {{"ORCA_MCP_TOKEN", s.endpoint.token}}}}}}},
            {"autoupdate", false}};
        write_private(dir / "opencode/opencode.json", cfg.dump());
        out.scratch.push_back(dir);
        out.start_dir = dir.string();
        out.env.push_back({"XDG_CONFIG_HOME", dir.string()});
        out.args = {"run", "--standalone", "--format", "json", "--model", s.model};
        if (!session_id.empty()) { out.args.push_back("--session"); out.args.push_back(session_id); }
        out.args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + llm_cli_prompt(input));
        return out;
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
            emit_tool(emit, part.value("tool", "") + "  " + clip(in.value("code", in.dump()), 200));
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

    LlmCliLaunch prepare(const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& scratch) override
    {
        // agy has no per-run config switch, so it gets a private HOME holding only: a symlink to the user's login token (never copied), our
        // MCP server, and an allow-list. In headless mode anything not allowed is auto-denied: no shell, no writes outside the throwaway
        // workspace, no reads outside the attachment folders. Verified with agy 1.0.1.
        LlmCliLaunch out;
        const char*  home  = std::getenv("HOME");
        const fs::path token = fs::path(home ? home : "") / ".gemini/antigravity-cli/antigravity-oauth-token";
        if (!fs::exists(token)) throw std::runtime_error("agy is not signed in: run `agy` once in a terminal and sign in");
        const fs::path agy_home = session_id.empty() ? fs::path(scratch.string() + ".agy") : fs::path(session_id);
        const fs::path ws       = agy_home / "ws";
        fs::create_directories(agy_home / ".gemini/antigravity-cli");
        fs::create_directories(ws);
        out.session_dir = agy_home.string();
        boost::system::error_code lec;
        fs::create_symlink(token, agy_home / ".gemini/antigravity-cli/antigravity-oauth-token", lec);
        const fs::path iid = fs::path(home ? home : "") / ".gemini/antigravity-cli/installation_id";
        if (fs::exists(iid)) fs::create_symlink(iid, agy_home / ".gemini/antigravity-cli/installation_id", lec);
        write_private(agy_home / ".gemini/config/mcp_config.json", json{{"mcpServers", {{kServer, bridge_server(s)}}}}.dump());
        json allow = json::array({std::string("mcp(") + kServer + "/*)"});
        for (const std::string& d : llm_attachment_dirs(input)) allow.push_back("read_file(" + d + ")");
        json sj = {{"trustedWorkspaces", {ws.string()}}, {"permissions", {{"allow", allow}}}};
        if (!s.model.empty()) sj["model"] = s.model;
        write_private(agy_home / ".gemini/antigravity-cli/settings.json", sj.dump());
        m_home    = agy_home.string();
        out.start_dir = ws.string();
        out.env.push_back({"HOME", m_home});
        out.args = {"--sandbox"};
        if (!session_id.empty()) out.args.push_back("--continue");
        // --print takes the prompt as its value, so it goes last.
        out.args.push_back("--print");
        out.args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + llm_cli_prompt(input));
        return out;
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
        e.session_id = m_home;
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
    std::string m_text, m_home;
};

// ---- Codex -------------------------------------------------------------------------------------------------------------------------

class CodexAgent final : public LlmCliAgent
{
public:
    std::string id() const override { return "codex"; }
    std::string label() const override { return "Codex"; }

    LlmCliLaunch prepare(const LlmCliSettings& s, const LlmTurnInput& input, const std::string& session_id, const fs::path& scratch) override
    {
        // codex reads ONLY this CODEX_HOME: the user's global MCP servers and rules are not in play. The shell and file-edit tools are
        // switched off (not just refused), MCP calls are pre-approved because a headless turn has nobody to ask, and the sandbox is
        // read-only. The login is a symlink, never a copy. Verified with codex-cli 0.167.0.
        LlmCliLaunch out;
        const char*  home    = std::getenv("HOME");
        const fs::path cx_home = session_id.empty() ? fs::path(scratch.string() + ".cx") : fs::path(session_id);
        const fs::path ws      = cx_home / "ws";
        fs::create_directories(ws);
        out.session_dir = cx_home.string();
        boost::system::error_code lec;
        const fs::path auth = fs::path(home ? home : "") / ".codex/auth.json";
        if (fs::exists(auth)) fs::create_symlink(auth, cx_home / "auth.json", lec);
        std::ostringstream cf;
        cf << "web_search = \"disabled\"\n[features]\nshell_tool = false\nunified_exec = false\napply_patch_freeform = false\nview_image = false\n"
           << "[mcp_servers." << kServer << "]\ncommand = " << json(s.bridge[0]).dump() << "\nargs = "
           << json(std::vector<std::string>(s.bridge.begin() + 1, s.bridge.end())).dump() << "\ndefault_tools_approval_mode = \"approve\"\n"
           << "[mcp_servers." << kServer << ".env]\nORCA_MCP_TOKEN = " << json(s.endpoint.token).dump() << "\n";
        write_private(cx_home / "config.toml", cf.str());
        m_home        = cx_home.string();
        out.start_dir = ws.string();
        out.env.push_back({"CODEX_HOME", m_home});
        out.args = {"exec"};
        if (!session_id.empty()) { out.args.push_back("resume"); out.args.push_back("--last"); }
        for (const char* a : {"--skip-git-repo-check", "--json", "-c", "sandbox_mode=\"read-only\""}) out.args.push_back(a);
        if (!s.model.empty()) { out.args.push_back("-m"); out.args.push_back(s.model); }
        out.args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + llm_cli_prompt(input));
        out.extra_before_prompt = true;
        return out;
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
        } else if (type == "item.started" && it == "mcp_tool_call")
            emit_tool(emit, llm_tool_text(item.value("tool", ""), item.contains("arguments") ? item["arguments"] : json::object()));
    }

    // Codex has no final "result" event either: the last message is the reply, and the conversation lives in its private home.
    void finish(bool cancelled, const std::function<void(const LlmEvent&)>& emit) override
    {
        if (m_text.empty() || cancelled) return;
        LlmEvent e;
        e.kind       = LlmEvent::Result;
        e.text       = m_text;
        e.session_id = m_home;
        note_reply();
        emit(e);
    }

private:
    std::string m_text, m_home;
};

} // namespace

std::string LlmCliAgent::failure(const std::string& stderr_text, int exit_code) const
{
    return stderr_text.empty() ? "the agent exited with code " + std::to_string(exit_code) : stderr_text;
}

std::unique_ptr<LlmCliAgent> llm_cli_agent(const std::string& id)
{
    if (id == "opencode") return std::make_unique<OpencodeAgent>();
    if (id == "agy") return std::make_unique<AgyAgent>();
    if (id == "codex") return std::make_unique<CodexAgent>();
    if (id.empty() || id == "claude") return std::make_unique<ClaudeAgent>();
    return nullptr;
}

std::vector<std::string> llm_attachment_dirs(const LlmTurnInput& input)
{
    std::vector<std::string> dirs;
    for (const std::string& f : input.files) {
        const std::string d = fs::path(f).parent_path().string();
        if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    }
    return dirs;
}

std::string llm_cli_prompt(const LlmTurnInput& input)
{
    std::string prompt = input.text;
    if (!input.files.empty()) {
        prompt += "\n\nAttached files. Read images, PDFs and text with the Read tool; a CAD file (STEP, SolidWorks, Fusion, Inventor, FreeCAD, Rhino, IGES...) is imported with design_import_step, giving it the path:";
        for (const std::string& f : input.files) prompt += "\n- " + f;
    }
    if (input.look_at_viewport) prompt += "\n\nFirst look at the current viewport with window_screenshot {target: \"canvas\"}.";
    return prompt;
}

boost::filesystem::path llm_new_paste_dir()
{
    boost::system::error_code ec;
    const fs::path            dir = fs::temp_directory_path(ec) / fs::unique_path("orca-llm-%%%%-%%%%.paste");
    fs::create_directories(dir, ec);
    fs::permissions(dir, fs::owner_all, ec);   // before anything is written into it
    return dir;
}

bool llm_cli_forget(const std::string& session_id)
{
    if (session_id.empty()) return false;
    boost::system::error_code ec;
    const fs::path            p(session_id);
    const std::string         ext = p.extension().string();
    // Only a folder this app made: right where it makes them, named as it names them.
    if ((ext != ".agy" && ext != ".cx" && ext != ".paste") || p.filename().string().rfind("orca-llm-", 0) != 0 || !fs::equivalent(p.parent_path(), fs::temp_directory_path(ec), ec)) return false;
    return fs::remove_all(p, ec) > 0;
}

}} // namespace Slic3r::GUI
