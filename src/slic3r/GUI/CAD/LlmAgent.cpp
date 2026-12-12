#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CAD/LlmPrompt.hpp"
#include "slic3r/GUI/NativeCommands.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/process.hpp>
#include <wx/stdpaths.h>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <exception>
#include <functional>
#include <memory>
#include <utility>

namespace Slic3r { namespace GUI {

namespace {

namespace fs = boost::filesystem;
namespace bp = boost::process;

std::string pref(const char* key)
{
    return wxGetApp().app_config ? wxGetApp().app_config->get(key) : std::string();
}

// The name the agents know the app's MCP server by, as `orcaslicer mcp add` and the Preferences setups name it.
constexpr const char* kServer = "orcaslicer";
const std::string      kPrefix = std::string("mcp__") + kServer + "__";   // how Claude Code names its tools

// What an agent CLI runs to reach the app: this program's own stdio bridge, which finds the running app's endpoint in the discovery file
// of the data folder. The token it presents is the Assistant's own (ORCA_MCP_TOKEN, which the bridge prefers to the install's token in that
// file): the endpoint holds every call on it to llm_call_refusal(), whatever the agent does. It lives in memory until the app quits and is
// written only into the private config of one run.
std::vector<std::string> bridge_command()
{
    std::vector<std::string> v = {std::string(wxStandardPaths::Get().GetExecutablePath().ToUTF8()), "--mcp-stdio"};
    if (!data_dir().empty()) { v.push_back("--datadir"); v.push_back(data_dir()); }
    return v;
}

// The bridge as an MCP server entry of the agents that take `{command, args, env}`.
nlohmann::json bridge_server(const std::vector<std::string>& bridge, const std::string& token)
{
    return {{"command", bridge[0]}, {"args", std::vector<std::string>(bridge.begin() + 1, bridge.end())}, {"env", {{"ORCA_MCP_TOKEN", token}}}};
}

// A file only the user can read, from its first byte.
void write_private(const fs::path& path, const std::string& content)
{
    boost::system::error_code ec;
    { std::ofstream touch(path.string()); }
    fs::permissions(path, fs::owner_read | fs::owner_write, ec);
    std::ofstream(path.string(), std::ios::trunc) << content;
}

std::vector<std::string> split_args(const std::string& s)
{
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

std::string clip(std::string s, size_t n)
{
    if (s.size() > n) { s.resize(n); s += "..."; }
    return s;
}

class Run final : public LlmAgentRun {
public:
    void cancel() override
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_cancelled = true;
        if (m_child && m_child->running()) m_child->terminate();
        if (m_canceller) m_canceller();
    }
    void set_canceller(std::function<void()> f) { std::lock_guard<std::mutex> lk(m_mutex); m_canceller = std::move(f); }
    void set_child(bp::child* c) { std::lock_guard<std::mutex> lk(m_mutex); m_child = c; }
    bool cancelled() { std::lock_guard<std::mutex> lk(m_mutex); return m_cancelled; }
private:
    std::mutex m_mutex;
    bp::child* m_child     = nullptr;
    std::function<void()> m_canceller;   // API backends: aborts the request in flight
    bool       m_cancelled = false;
};

std::atomic<bool> g_busy{false};

} // namespace

static bool llm_agent_is_opencode() { return pref("llm_agent") == "opencode"; }
static bool llm_agent_is_agy() { return pref("llm_agent") == "agy"; }
static bool llm_agent_is_codex() { return pref("llm_agent") == "codex"; }

std::string llm_agent_executable()
{
    const std::string name = llm_agent_is_opencode() ? "opencode" : llm_agent_is_agy() ? "agy" : llm_agent_is_codex() ? "codex" : "claude";
    fs::path exe = pref("llm_cli_path");
    if (exe.empty()) exe = bp::search_path(name);
    // A desktop launcher does not run the shell profile, so PATH often lacks where the installer put the CLI.
    if (exe.empty())
        for (const char* d : {"/.local/bin", "/.claude/local", "/.npm-global/bin", "/.bun/bin", "/.opencode/bin"})
            if (const char* home = std::getenv("HOME"); home && fs::exists(fs::path(home + std::string(d)) / name)) { exe = fs::path(home + std::string(d)) / name; break; }
    if (exe.empty() && fs::exists("/usr/local/bin/" + name)) exe = "/usr/local/bin/" + name;
    return (!exe.empty() && fs::exists(exe)) ? exe.string() : std::string();
}

std::shared_ptr<LlmAgentRun> llm_agent_start(const std::string& prompt, const std::string& session_id, const std::vector<std::string>& read_dirs,
                                             std::function<void(const LlmEvent&)> on_event,
                                             std::function<void(bool, const std::string&)> done)
{
    if (g_busy.exchange(true)) { done(false, "an agent run is already in progress"); return nullptr; }

    // Everything read from Preferences is copied here: the worker must not touch app_config.
    const bool        oc     = llm_agent_is_opencode();
    const bool        ag     = llm_agent_is_agy();
    const bool        cx     = llm_agent_is_codex();
    const std::string agent  = pref("llm_agent");
    const bool        api    = llm_agent_is_api(agent);
    const std::string api_url = pref("llm_api_url");
    const std::string api_key = api ? llm_api_key(agent) : std::string();   // keyring: UI thread
    const std::string exe    = llm_agent_executable();
    const std::string model  = pref("llm_model");
    const std::string extra  = pref("llm_cli_args");
    const std::vector<std::string> bridge = bridge_command();
    std::string       why_off;
    const LlmMcpEndpoint endpoint = llm_mcp_endpoint(why_off);   // UI thread
    std::string problem;
    if (!api && exe.empty())             problem = std::string(oc ? "opencode" : ag ? "Antigravity (agy)" : cx ? "Codex" : "Claude Code") + " was not found: install it so that `" + (oc ? "opencode" : ag ? "agy" : cx ? "codex" : "claude") + "` is on PATH, or set its path in the Assistant pane (Settings)";
    else if (oc && model.empty())        problem = "opencode needs a model in the Assistant pane (Settings), written provider/model (see `opencode models`)";
    else if (endpoint.url.empty())       problem = why_off;
    if (!problem.empty()) { g_busy = false; done(false, problem); return nullptr; }

    auto run = std::make_shared<Run>();
    std::thread([=]() {
        bool        ok = false;
        std::string err;
        const fs::path tmp = fs::temp_directory_path() / fs::unique_path("orca-llm-%%%%-%%%%");
        const fs::path cfg = tmp.string() + ".mcp.json";
        const fs::path errf = tmp.string() + ".err";
        auto post = [](std::function<void()> f) { wxGetApp().CallAfter(std::move(f)); };
        bool got_result = false;
        if (api) {
            // No child process: the app runs the tool loop itself against its own MCP endpoint (LlmApi.cpp).
            LlmApiRequest rq{agent, api_url, api_key, model, endpoint, prompt, session_id, kLlmSystemPrompt};
            err = llm_api_run(rq, [&](const LlmEvent& e) { post([on_event, e]() { on_event(e); }); }, [&]() { return run->cancelled(); },
                              [&](std::function<void()> f) { run->set_canceller(std::move(f)); });
            ok = err.empty();
            g_busy = false;
            post([done, ok, err]() { done(ok, err); });
            return;
        }
        try {
            std::vector<std::string> args;
            std::vector<std::string> env_kv;   // opencode only
            fs::path start_dir;
            fs::path agy_home;   // agy only: the private HOME that also carries the conversation between turns
            fs::path cx_home;    // codex only: the private CODEX_HOME that also carries the conversation between turns
            if (ag) {
                // agy has no per-run config switch, so it gets a private HOME holding only: a symlink to the user's login token (never
                // copied), our MCP server, and an allow-list. In headless mode anything not allowed is auto-denied: no shell, no
                // writes outside the throwaway workspace, no reads outside the attachment folders. Verified with agy 1.0.1.
                const char* home = std::getenv("HOME");
                const fs::path token = fs::path(home ? home : "") / ".gemini/antigravity-cli/antigravity-oauth-token";
                if (!fs::exists(token)) throw std::runtime_error("agy is not signed in: run `agy` once in a terminal and sign in");
                agy_home = session_id.empty() ? fs::path(tmp.string() + ".agy") : fs::path(session_id);
                const fs::path ws = agy_home / "ws";
                fs::create_directories(agy_home / ".gemini/antigravity-cli");
                fs::create_directories(agy_home / ".gemini/config");
                fs::create_directories(ws);
                boost::system::error_code lec;
                fs::create_symlink(token, agy_home / ".gemini/antigravity-cli/antigravity-oauth-token", lec);
                const fs::path iid = fs::path(home) / ".gemini/antigravity-cli/installation_id";
                if (fs::exists(iid)) fs::create_symlink(iid, agy_home / ".gemini/antigravity-cli/installation_id", lec);
                nlohmann::json mj = {{"mcpServers", {{kServer, bridge_server(bridge, endpoint.token)}}}};
                write_private(agy_home / ".gemini/config/mcp_config.json", mj.dump());
                nlohmann::json allow = nlohmann::json::array({std::string("mcp(") + kServer + "/*)"});
                for (const std::string& d : read_dirs) allow.push_back("read_file(" + d + ")");
                nlohmann::json sj = {{"trustedWorkspaces", {ws.string()}}, {"permissions", {{"allow", allow}}}};
                if (!model.empty()) sj["model"] = model;
                std::ofstream((agy_home / ".gemini/antigravity-cli/settings.json").c_str()) << sj.dump();
                start_dir = ws;
                args = {"--sandbox"};
                if (!session_id.empty()) args.push_back("--continue");
                // --print takes the prompt as its value, so it goes last.
                args.push_back("--print");
                args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + prompt);
            } else if (cx) {
                // codex reads ONLY this CODEX_HOME: the user's global MCP servers and rules are not in play. The shell and file-edit
                // tools are switched off (not just refused), MCP calls are pre-approved because a headless turn has nobody to ask, and
                // the sandbox is read-only. The login is a symlink, never a copy. Verified with codex-cli 0.167.0.
                const char* home = std::getenv("HOME");
                cx_home = session_id.empty() ? fs::path(tmp.string() + ".cx") : fs::path(session_id);
                const fs::path ws = cx_home / "ws";
                fs::create_directories(ws);
                boost::system::error_code lec;
                const fs::path auth = fs::path(home ? home : "") / ".codex/auth.json";
                if (fs::exists(auth)) fs::create_symlink(auth, cx_home / "auth.json", lec);
                std::ostringstream cf;
                cf << "web_search = \"disabled\"\n[features]\nshell_tool = false\nunified_exec = false\napply_patch_freeform = false\nview_image = false\n"
                   << "[mcp_servers." << kServer << "]\ncommand = " << nlohmann::json(bridge[0]).dump() << "\nargs = " << nlohmann::json(std::vector<std::string>(bridge.begin() + 1, bridge.end())).dump()
                   << "\ndefault_tools_approval_mode = \"approve\"\n"
                   << "[mcp_servers." << kServer << ".env]\nORCA_MCP_TOKEN = " << nlohmann::json(endpoint.token).dump() << "\n";
                write_private(cx_home / "config.toml", cf.str());
                start_dir = ws;
                args = {"exec"};
                if (!session_id.empty()) { args.push_back("resume"); args.push_back("--last"); }
                for (const char* a : {"--skip-git-repo-check", "--json", "-c", "sandbox_mode=\"read-only\""}) args.push_back(a);
                if (!model.empty()) { args.push_back("-m"); args.push_back(model); }
                args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + prompt);
            } else if (oc) {
                // The isolation below (--standalone + private config) exists from opencode 2; v1 would run with the user's global config.
                bp::ipstream vout;
                bp::child vc(fs::path(exe), "--version", bp::std_out > vout, bp::std_err > bp::null, bp::std_in.close());
                std::string ver; std::getline(vout, ver); vc.wait();
                const size_t digit = ver.find_first_of("0123456789");
                if (digit == std::string::npos || std::atoi(ver.c_str() + digit) < 2)
                    throw std::runtime_error("opencode 2 or newer is required (found '" + ver + "'); set the path of a newer one in the Assistant pane (Settings)");
                // opencode reads ONLY this config (its own XDG_CONFIG_HOME): the user's global servers and shell access are not in play.
                // Everything is denied except reading and the app's MCP server, whose tools opencode exposes through its sandboxed
                // JavaScript `execute` tool (no shell, no require, no filesystem). Verified with opencode 2.2.5.
                fs::create_directories(tmp.string() + ".oc/opencode");
                // Anything not listed is denied, never "ask": with no one to answer, a prompt would hang the turn. opencode parks oversized
                // tool results in its data dir and the agent reads them back from there.
                const char* home = std::getenv("HOME");
                nlohmann::json ext = {{"*", "deny"}, {"/tmp/**", "allow"}};
                if (home) ext[std::string(home) + "/.local/share/opencode/tool-output/**"] = "allow";
                for (const std::string& d : read_dirs) ext[d + "/**"] = "allow";
                nlohmann::json oj = {
                    {"permission", {{"bash", "deny"}, {"edit", "deny"}, {"write", "deny"}, {"patch", "deny"}, {"webfetch", "deny"},
                                    {"websearch", "deny"}, {"task", "deny"}, {"todowrite", "deny"}, {"skill", "deny"},
                                    {"read", "allow"}, {"glob", "allow"}, {"grep", "allow"}, {"external_directory", ext}}},
                    {"mcp", {{kServer, {{"type", "local"}, {"command", bridge}, {"enabled", true}, {"environment", {{"ORCA_MCP_TOKEN", endpoint.token}}}}}}},
                    {"autoupdate", false}};
                write_private(tmp.string() + ".oc/opencode/opencode.json", oj.dump());
                start_dir = tmp.string() + ".oc";
                args = {"run", "--standalone", "--format", "json", "--model", model};
                if (!session_id.empty()) { args.push_back("--session"); args.push_back(session_id); }
                args.push_back(std::string(kLlmSystemPrompt) + "\n\n" + prompt);
            } else {
            nlohmann::json j = {{"mcpServers", {{kServer, bridge_server(bridge, endpoint.token)}}}};
            write_private(cfg, j.dump());
            const std::string allowed_tools = kPrefix + "tool_list," + kPrefix + "tool_describe," + kPrefix + "tool_call,Read";
            args = {"-p", prompt, "--output-format", "stream-json", "--verbose",
                                             "--mcp-config", cfg.string(), "--strict-mcp-config", "--allowedTools", allowed_tools,
                                             // --allowedTools only pre-approves: an allow rule in the user's own settings still applies to a -p run.
                                             // A deny on the command line wins over any allow.
                                             "--disallowedTools", "Bash,Edit,Write,NotebookEdit,WebFetch,WebSearch",
                                             "--append-system-prompt", kLlmSystemPrompt};
            for (const std::string& d : read_dirs) { args.push_back("--add-dir"); args.push_back(d); }
            if (!session_id.empty()) { args.push_back("--resume"); args.push_back(session_id); }
            if (!model.empty()) { args.push_back("--model"); args.push_back(model); }
            }
            // Extra arguments go before the prompt, which every CLI takes last (codex too).
            if (cx) {
                const std::string last = args.back();
                args.pop_back();
                for (const std::string& a : split_args(extra)) args.push_back(a);
                args.push_back(last);
            } else
                for (const std::string& a : split_args(extra)) args.push_back(a);

            bp::ipstream out;
            bp::environment env = boost::this_process::environment();
            if (oc) env["XDG_CONFIG_HOME"] = tmp.string() + ".oc";
            if (ag) env["HOME"] = agy_home.string();
            if (cx) env["CODEX_HOME"] = cx_home.string();
            bp::child c(fs::path(exe), bp::args(args), bp::env = env, bp::start_dir = start_dir.empty() ? fs::temp_directory_path() : start_dir,
                        bp::std_out > out, bp::std_err > errf.string(), bp::std_in.close());
            run->set_child(&c);
            std::string line, oc_session, oc_text, ag_text;
            while (std::getline(out, line)) {
                if (ag) { ag_text += line + "\n"; continue; }   // agy --print writes the final answer as plain text
                if (line.empty() || line[0] != '{') continue;
                nlohmann::json ev = nlohmann::json::parse(line, nullptr, false);
                if (ev.is_discarded()) continue;
                const std::string type = ev.value("type", "");
                if (cx) {
                    // codex exec --json: thread.started / item.started|completed {mcp_tool_call, agent_message, error} / turn.completed.
                    const nlohmann::json item = ev.contains("item") && ev["item"].is_object() ? ev["item"] : nlohmann::json::object();
                    const std::string it = item.value("type", "");
                    LlmEvent e;
                    if (type == "item.completed" && it == "agent_message") { e.kind = LlmEvent::Text; e.text = item.value("text", ""); oc_text = e.text; }
                    else if (type == "item.started" && it == "mcp_tool_call") {
                        e.kind = LlmEvent::Tool;
                        e.text = llm_tool_text(item.value("tool", ""), item.contains("arguments") ? item["arguments"] : nlohmann::json::object());
                    } else continue;
                    if (!e.text.empty()) post([on_event, e]() { on_event(e); });
                    continue;
                }
                if (oc) {
                    // opencode --format json: step_start / text / tool_use / step_finish, each with sessionID and a "part".
                    oc_session = ev.value("sessionID", oc_session);
                    const nlohmann::json part = ev.contains("part") ? ev["part"] : nlohmann::json::object();
                    LlmEvent e;
                    if (type == "text") { e.kind = LlmEvent::Text; e.text = part.value("text", ""); oc_text = e.text; }
                    else if (type == "tool_use") {
                        e.kind = LlmEvent::Tool;
                        const nlohmann::json in = part.contains("state") && part["state"].contains("input") ? part["state"]["input"] : nlohmann::json::object();
                        e.text = part.value("tool", "") + "  " + clip(in.value("code", in.dump()), 200);
                    } else continue;
                    if (!e.text.empty()) post([on_event, e]() { on_event(e); });
                    continue;
                }
                if (type == "assistant" && ev.contains("message") && ev["message"].contains("content") && ev["message"]["content"].is_array()) {
                    for (const auto& blk : ev["message"]["content"]) {
                        const std::string bt = blk.value("type", "");
                        LlmEvent e;
                        if (bt == "text") { e.kind = LlmEvent::Text; e.text = blk.value("text", ""); }
                        else if (bt == "tool_use") {
                            std::string name = blk.value("name", "");
                            if (name.rfind(kPrefix, 0) == 0) name = name.substr(kPrefix.size());
                            e.kind = LlmEvent::Tool;
                            e.text = llm_tool_text(name, blk.contains("input") ? blk["input"] : nlohmann::json::object());
                        } else continue;
                        if (!e.text.empty()) post([on_event, e]() { on_event(e); });
                    }
                } else if (type == "result") {
                    LlmEvent e;
                    e.kind       = LlmEvent::Result;
                    e.text       = ev.value("result", "");
                    e.session_id = ev.value("session_id", "");
                    e.error      = ev.value("is_error", false);
                    got_result   = true;
                    post([on_event, e]() { on_event(e); });
                }
            }
            c.wait();
            run->set_child(nullptr);
            if ((oc || cx) && !oc_text.empty() && !run->cancelled()) {
                // opencode and codex have no final "result" event: the last text is the reply (codex: the conversation lives in its private home).
                LlmEvent e; e.kind = LlmEvent::Result; e.text = oc_text; e.session_id = cx ? cx_home.string() : oc_session; got_result = true;
                post([on_event, e]() { on_event(e); });
            }
            if (ag && !ag_text.empty() && !run->cancelled()) {
                LlmEvent t; t.kind = LlmEvent::Text; t.text = ag_text;
                LlmEvent e; e.kind = LlmEvent::Result; e.text = ag_text; e.session_id = agy_home.string(); got_result = true;
                post([on_event, t, e]() { on_event(t); on_event(e); });
            }
            ok = got_result && c.exit_code() == 0;
            if (run->cancelled()) err = "stopped";
            else if (!ok) {
                std::ifstream in(errf.string());
                std::stringstream ss; ss << in.rdbuf();
                err = ss.str();
                // agy ends the whole turn when the model reaches for a tool that is not allowed; say so in plain words.
                if (const size_t p = err.find("required the \""); ag && p != std::string::npos) {
                    const size_t q = err.find('"', p + 14);
                    err = "The agent tried to use a tool that is not allowed here (" + err.substr(p + 14, q == std::string::npos ? 0 : q - p - 14) +
                          "), so the request was stopped. Rephrase it as a design request.";
                }
                if (err.empty()) err = "the agent exited with code " + std::to_string(c.exit_code());
            }
        } catch (const std::exception& e) {
            err = e.what();
        }
        boost::system::error_code ec;
        fs::remove(cfg, ec); fs::remove(errf, ec); fs::remove_all(tmp.string() + ".oc", ec);
        g_busy = false;
        post([done, ok, err]() { done(ok, err); });
    }).detach();
    return run;
}

void llm_agent_run(const std::string& prompt, std::function<void(bool, const std::string&)> done)
{
    auto reply = std::make_shared<std::string>();
    llm_agent_start(prompt, "", {},
        [reply](const LlmEvent& e) { if (e.kind == LlmEvent::Result) *reply = e.text; },
        [reply, done](bool ok, const std::string& err) { done(ok, ok ? *reply : err); });
}

}} // namespace Slic3r::GUI
