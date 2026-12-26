#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmCli.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CAD/LlmPrompt.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/process.hpp>
#include <boost/system/error_code.hpp>
#include <wx/stdpaths.h>

#include <atomic>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

namespace fs = boost::filesystem;
namespace bp = boost::process;

// The selected agent. Claude Code until the user chooses another.
std::string selected_agent(const AppConfig& cfg)
{
    const std::string a = cfg.get("llm_agent");
    return a.empty() ? "claude" : a;
}

const char* const kPerAgentKeys[] = {"llm_cli_path", "llm_model", "llm_api_url", "llm_cli_args"};

// What an agent CLI runs to reach the app: this program's own stdio bridge, which finds the running app's endpoint in the discovery file of
// the data folder (LlmCli.cpp gives it the Assistant's token).
std::vector<std::string> bridge_command()
{
    std::vector<std::string> v = {std::string(wxStandardPaths::Get().GetExecutablePath().ToUTF8()), "--mcp-stdio"};
    if (!data_dir().empty()) { v.push_back("--datadir"); v.push_back(data_dir()); }
    return v;
}

std::vector<std::string> split_args(const std::string& s)
{
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string w; in >> w;) out.push_back(w);
    return out;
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

std::string llm_setting_key(const std::string& key, const std::string& agent) { return key + "." + agent; }

std::string llm_setting(const AppConfig& cfg, const std::string& key) { return cfg.get(llm_setting_key(key, selected_agent(cfg))); }

void llm_setting_set(AppConfig& cfg, const std::string& key, const std::string& value) { cfg.set(llm_setting_key(key, selected_agent(cfg)), value); }

void llm_settings_migrate(AppConfig& cfg)
{
    if (cfg.has("llm_settings_per_agent")) return;
    // The values written so far were written for the agent that was selected: they stay with it, and the others start empty.
    const std::string agent = selected_agent(cfg);
    for (const char* key : kPerAgentKeys) {
        const std::string old = cfg.get(key);
        if (!old.empty() && !cfg.has(llm_setting_key(key, agent))) cfg.set(llm_setting_key(key, agent), old);
        cfg.erase("app", key);
    }
    cfg.set("llm_settings_per_agent", "1");
}

std::string llm_agent_executable()
{
    const AppConfig* cfg = wxGetApp().app_config;
    if (cfg == nullptr) return {};
    const std::unique_ptr<LlmCliAgent> cli = llm_cli_agent(selected_agent(*cfg));
    const std::string name = cli ? cli->id() : "claude";
    fs::path exe = llm_setting(*cfg, "llm_cli_path");
    if (exe.empty()) exe = bp::search_path(name);
    // A desktop launcher does not run the shell profile, so PATH often lacks where the installer put the CLI.
    if (exe.empty())
        for (const char* d : {"/.local/bin", "/.claude/local", "/.npm-global/bin", "/.bun/bin", "/.opencode/bin"})
            if (const char* home = std::getenv("HOME"); home && fs::exists(fs::path(home + std::string(d)) / name)) { exe = fs::path(home + std::string(d)) / name; break; }
    if (exe.empty() && fs::exists("/usr/local/bin/" + name)) exe = "/usr/local/bin/" + name;
    return (!exe.empty() && fs::exists(exe)) ? exe.string() : std::string();
}

std::shared_ptr<LlmAgentRun> llm_agent_start(const LlmTurnInput& input, const std::string& session_id, std::function<void(const LlmEvent&)> on_event,
                                             std::function<void(bool, const std::string&)> done)
{
    if (g_busy.exchange(true)) { done(false, "an agent run is already in progress"); return nullptr; }

    // Everything read from Preferences is copied here: the worker must not touch app_config.
    const AppConfig&  cfg   = *wxGetApp().app_config;
    const std::string agent = selected_agent(cfg);
    const bool        api   = llm_agent_is_api(agent);
    const std::shared_ptr<LlmCliAgent> cli(api ? nullptr : llm_cli_agent(agent).release());
    const std::string api_url = llm_setting(cfg, "llm_api_url");
    const std::string api_key = api ? llm_api_key(agent) : std::string();   // keyring: UI thread
    LlmCliSettings    settings;
    settings.exe    = api ? std::string() : llm_agent_executable();
    settings.model  = llm_setting(cfg, "llm_model");
    settings.extra  = llm_setting(cfg, "llm_cli_args");
    settings.bridge = bridge_command();
    std::string why_off;
    settings.endpoint = llm_mcp_endpoint(why_off);   // UI thread
    std::string problem;
    if (!api && !cli)                       problem = "unknown agent " + agent;
    else if (!api && settings.exe.empty())  problem = cli->label() + " was not found: install it so that `" + cli->id() + "` is on PATH, or set its path in the Assistant pane (Settings)";
    else if (!api)                          problem = cli->problem(settings);
    if (problem.empty() && settings.endpoint.url.empty()) problem = why_off;
    if (!problem.empty()) { g_busy = false; done(false, problem); return nullptr; }

    auto run = std::make_shared<Run>();
    std::thread([=]() {
        bool        ok = false;
        std::string err;
        auto post = [](std::function<void()> f) { wxGetApp().CallAfter(std::move(f)); };
        const auto emit = [post, on_event](const LlmEvent& e) { post([on_event, e]() { on_event(e); }); };
        if (api) {
            // No child process: the app runs the tool loop itself against its own MCP endpoint (LlmApi.cpp).
            LlmApiRequest rq;
            rq.provider   = agent;
            rq.url        = api_url;
            rq.key        = api_key;
            rq.model      = settings.model;
            rq.endpoint   = settings.endpoint;
            rq.input      = input;
            rq.session_id = session_id;
            rq.system     = kLlmSystemPrompt;
            err = llm_api_run(rq, emit, [run]() { return run->cancelled(); }, [run](std::function<void()> f) { run->set_canceller(std::move(f)); });
            ok = err.empty();
            g_busy = false;
            post([done, ok, err]() { done(ok, err); });
            return;
        }
        const fs::path scratch = fs::temp_directory_path() / fs::unique_path("orca-llm-%%%%-%%%%");
        const fs::path errf    = scratch.string() + ".err";
        LlmCliLaunch   launch;
        try {
            launch = cli->prepare(settings, input, session_id, scratch);
            std::vector<std::string> args = launch.args;
            // Extra arguments go before the prompt where the CLI takes it last (Codex), else at the end.
            const std::vector<std::string> extra = split_args(settings.extra);
            if (launch.extra_before_prompt && !args.empty()) args.insert(args.end() - 1, extra.begin(), extra.end());
            else args.insert(args.end(), extra.begin(), extra.end());

            bp::ipstream    out;
            bp::environment env = boost::this_process::environment();
            for (const auto& kv : launch.env) env[kv.first] = kv.second;
            bp::child c(fs::path(settings.exe), bp::args(args), bp::env = env,
                        bp::start_dir = launch.start_dir.empty() ? fs::temp_directory_path() : fs::path(launch.start_dir),
                        bp::std_out > out, bp::std_err > errf.string(), bp::std_in.close());
            run->set_child(&c);
            std::string line;
            while (std::getline(out, line)) cli->line(line, emit);
            c.wait();
            run->set_child(nullptr);
            cli->finish(run->cancelled(), emit);
            ok = cli->replied() && c.exit_code() == 0;
            if (run->cancelled()) err = "stopped";
            else if (!ok) {
                std::ifstream in(errf.string());
                std::stringstream ss; ss << in.rdbuf();
                err = cli->failure(ss.str(), c.exit_code());
            }
        } catch (const std::exception& e) {
            err = e.what();
        }
        boost::system::error_code ec;
        for (const fs::path& p : launch.scratch) fs::remove_all(p, ec);
        fs::remove(errf, ec);
        // A conversation that never began leaves no private folder behind; one that did is dropped by llm_agent_forget().
        if (!ok && session_id.empty() && !launch.session_dir.empty()) llm_cli_forget(launch.session_dir);
        g_busy = false;
        post([done, ok, err]() { done(ok, err); });
    }).detach();
    return run;
}

void llm_agent_forget(const std::string& session_id)
{
    if (!llm_cli_forget(session_id)) llm_api_forget(session_id);
}

void llm_agent_run(const std::string& prompt, std::function<void(bool, const std::string&)> done)
{
    auto reply = std::make_shared<std::string>();
    LlmTurnInput input;
    input.text = prompt;
    llm_agent_start(input, "",
        [reply](const LlmEvent& e) { if (e.kind == LlmEvent::Result) *reply = e.text; },
        [reply, done](bool ok, const std::string& err) { done(ok, ok ? *reply : err); });
}

}} // namespace Slic3r::GUI
