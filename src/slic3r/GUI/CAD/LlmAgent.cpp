#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmCli.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CAD/LlmPrompt.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <cstddef>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/process.hpp>
#include <boost/system/error_code.hpp>
#include <wx/stdpaths.h>
#include <wx/string.h>
#include <wx/utils.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <exception>
#include <ios>
#include <iterator>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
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

std::atomic<bool> g_busy{false};

std::string home_dir() { return std::string(wxGetHomeDir().ToUTF8()); }

} // namespace

LlmFileKind llm_file_kind(const std::string& path)
{
    const size_t name = path.find_last_of("/\\") + 1;   // either separator: a path may come from another system
    const size_t dot  = path.find_last_of('.');
    std::string  ext  = dot == std::string::npos || dot < name ? std::string() : path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    static const std::pair<LlmFileKind, std::vector<std::string>> kinds[] = {
        {LlmFileKind::Image, {".png", ".jpg", ".jpeg", ".gif", ".webp"}},
        {LlmFileKind::Text, {".txt", ".md", ".csv", ".json", ".yaml", ".yml", ".py", ".xml", ".log"}},
        {LlmFileKind::Pdf, {".pdf"}},
        {LlmFileKind::Cad, {".step", ".stp", ".iges", ".igs", ".brep", ".brp", ".sldprt", ".sldasm", ".f3d", ".ipt", ".iam", ".fcstd", ".3dm",
                            ".x_t", ".x_b", ".sat", ".stl", ".obj", ".3mf", ".amf"}},
    };
    for (const auto& k : kinds)
        if (std::find(k.second.begin(), k.second.end(), ext) != k.second.end()) return k.first;
    return LlmFileKind::Other;
}

void LlmRun::cancel()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_cancelled = true;
    if (m_stop) m_stop();
}

void LlmRun::set_stopper(std::function<void()> stop)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_stop = std::move(stop);
    if (m_cancelled && m_stop) m_stop();
}

bool LlmRun::cancelled()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_cancelled;
}

std::vector<LlmAgentChoice> llm_agents()
{
    std::vector<LlmAgentChoice> all;
    for (const std::string& id : llm_cli_agent_ids()) all.push_back({id, llm_cli_agent(id)->label()});
    for (const auto& p : llm_api_providers()) all.push_back({p.first, p.second});
    return all;
}

std::string llm_agent_label(const std::string& id)
{
    const std::vector<LlmAgentChoice> all = llm_agents();
    for (const LlmAgentChoice& a : all)
        if (a.id == id) return a.label;
    return all.front().label;
}

const fs::path& LlmConversation::dir()
{
    std::call_once(m_made, [this]() {
        m_dir = fs::temp_directory_path() / fs::unique_path("orca-llm-%%%%-%%%%");
        fs::create_directories(m_dir);
        boost::system::error_code ec;
        fs::permissions(m_dir, fs::owner_all, ec);   // before anything is written into it
    });
    return m_dir;
}

fs::path LlmConversation::files_dir()
{
    const fs::path files = dir() / "files";
    fs::create_directories(files);
    return files;
}

bool LlmConversation::holds(const std::string& file) const
{
    boost::system::error_code ec;
    return !m_dir.empty() && fs::equivalent(fs::path(file).parent_path(), m_dir / "files", ec);
}

std::string LlmConversation::take(const std::string& file)
{
    const fs::path from(file);
    if (holds(file) || llm_file_kind(file) == LlmFileKind::Cad) return file;
    boost::system::error_code ec;
    boost::nowide::ifstream   in(file, std::ios::binary);
    if (!fs::is_regular_file(from, ec) || !in) throw std::runtime_error("the attachment cannot be read: " + file);
    fs::path to = files_dir() / from.filename();
    for (int n = 2; fs::exists(to); ++n)
        to = files_dir() / (from.stem().string() + "-" + std::to_string(n) + from.extension().string());
    boost::nowide::ofstream out(to.string(), std::ios::binary);
    if (in.peek() != std::char_traits<char>::eof()) out << in.rdbuf();   // an empty file would set failbit
    if (!out) throw std::runtime_error("the attachment cannot be copied: " + file);
    return to.string();
}

void LlmConversation::remove()
{
    if (llm_agent_is_api(m_agent)) llm_api_forget(session_id);
    session_id.clear();
    boost::system::error_code ec;
    if (!m_dir.empty()) fs::remove_all(m_dir, ec);   // a link in it (a CLI's sign-in) is removed, not what it points to
}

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
    const std::string home = home_dir();
    fs::path exe = llm_setting(*cfg, "llm_cli_path");
    if (exe.empty()) exe = bp::search_path(name);
    // A desktop launcher does not run the shell profile, so PATH often lacks where the installer put the CLI.
    if (exe.empty())
        for (const char* d : {"/.local/bin", "/.claude/local", "/.npm-global/bin", "/.bun/bin", "/.opencode/bin"})
            if (fs::exists(fs::path(home + d) / name)) { exe = fs::path(home + d) / name; break; }
    if (exe.empty() && fs::exists("/usr/local/bin/" + name)) exe = "/usr/local/bin/" + name;
    return (!exe.empty() && fs::exists(exe)) ? exe.string() : std::string();
}

std::shared_ptr<LlmAgentRun> llm_agent_start(const LlmTurnInput& input, std::shared_ptr<LlmConversation> conversation,
                                             std::function<void(const LlmEvent&)> on_event,
                                             std::function<void(bool, const std::string&)> done)
{
    if (g_busy.exchange(true)) { done(false, "an agent run is already in progress"); return nullptr; }

    // Everything read from Preferences is copied here: the worker must not touch app_config.
    const AppConfig&  cfg   = *wxGetApp().app_config;
    const std::string agent      = conversation->agent();
    const std::string session_id = conversation->session_id;
    const bool        api   = llm_agent_is_api(agent);
    const std::shared_ptr<LlmCliAgent> cli(api ? nullptr : llm_cli_agent(agent).release());
    const std::string api_url = llm_setting(cfg, "llm_api_url");
    const std::string api_key = api ? llm_api_key(agent) : std::string();   // keyring: UI thread
    LlmCliSettings    settings;
    settings.exe    = api ? std::string() : llm_agent_executable();
    settings.model  = llm_setting(cfg, "llm_model");
    settings.extra  = llm_setting(cfg, "llm_cli_args");
    settings.bridge = bridge_command();
    settings.home   = home_dir();
    std::string why_off;
    settings.endpoint = llm_mcp_endpoint(why_off);   // UI thread
    std::string problem;
    if (!api && !cli)                       problem = "unknown agent " + agent;
    else if (!api && settings.exe.empty())  problem = cli->label() + " was not found: install it so that `" + cli->id() + "` is on PATH, or set its path in the Assistant pane (Settings)";
    else if (!api)                          problem = cli->problem(settings);
    if (problem.empty() && settings.endpoint.url.empty()) problem = why_off;
    if (!problem.empty()) { g_busy = false; done(false, problem); return nullptr; }

    auto run = std::make_shared<LlmRun>();
    std::thread([=]() {
        bool        ok = false;
        std::string err;
        auto post = [](std::function<void()> f) { wxGetApp().CallAfter(std::move(f)); };
        const auto emit = [post, on_event, conversation](const LlmEvent& e) {
            post([on_event, conversation, e]() {
                if (e.kind == LlmEvent::Result && !e.session_id.empty()) conversation->session_id = e.session_id;
                on_event(e);
            });
        };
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
            err = llm_api_run(rq, emit, [run]() { return run->cancelled(); }, [run](std::function<void()> f) { run->set_stopper(std::move(f)); });
            ok = err.empty();
            g_busy = false;
            post([done, ok, err]() { done(ok, err); });
            return;
        }
        fs::path     errf;
        LlmCliLaunch launch;
        try {
            const fs::path dir = conversation->dir();
            errf = dir / "stderr.txt";
            LlmTurnInput given = input;
            for (std::string& f : given.files) f = conversation->take(f);
            cli->check_executable(settings);
            launch = cli->prepare(settings, given, session_id, dir);
            std::vector<std::string> args = launch.args;
            // Extra arguments go before the prompt where the CLI takes it last (Codex), else at the end.
            const std::vector<std::string> extra = split_args(settings.extra);
            if (launch.extra_before_prompt && !args.empty()) args.insert(args.end() - 1, extra.begin(), extra.end());
            else args.insert(args.end(), extra.begin(), extra.end());

            bp::ipstream    out;
            bp::environment env = boost::this_process::environment();
            for (const auto& kv : launch.env) env[kv.first] = kv.second;
            const fs::path exe = settings.exe, start = launch.start_dir;
            std::unique_ptr<bp::child> c;
            if (launch.stdin_file.empty())
                c = std::make_unique<bp::child>(exe, bp::args(args), bp::env = env, bp::start_dir = start, bp::std_out > out,
                                                bp::std_err > errf.string(), bp::std_in.close());
            else
                c = std::make_unique<bp::child>(exe, bp::args(args), bp::env = env, bp::start_dir = start, bp::std_out > out,
                                                bp::std_err > errf.string(), bp::std_in < launch.stdin_file.string());
            run->set_stopper([child = c.get()]() { if (child->running()) child->terminate(); });
            std::string line;
            while (std::getline(out, line)) cli->line(line, emit);
            c->wait();
            run->set_stopper({});
            cli->finish(run->cancelled(), emit);
            ok = cli->replied() && c->exit_code() == 0;
            if (run->cancelled()) err = "stopped";
            else if (!ok) {
                boost::nowide::ifstream in(errf.string());
                std::stringstream ss; ss << in.rdbuf();
                err = cli->failure(ss.str(), c->exit_code());
            }
        } catch (const std::exception& e) {
            err = e.what();
        }
        boost::system::error_code ec;
        for (const fs::path& p : launch.scratch) fs::remove_all(p, ec);
        if (!errf.empty()) fs::remove(errf, ec);
        g_busy = false;
        post([done, ok, err]() { done(ok, err); });
    }).detach();
    return run;
}

void llm_agent_run(const std::string& prompt, std::function<void(bool, const std::string&)> done)
{
    auto reply = std::make_shared<std::string>();
    LlmTurnInput input;
    input.text = prompt;
    llm_agent_start(input, std::make_shared<LlmConversation>(selected_agent(*wxGetApp().app_config)),
        [reply](const LlmEvent& e) { if (e.kind == LlmEvent::Result) *reply = e.text; },
        [reply, done](bool ok, const std::string& err) { done(ok, ok ? *reply : err); });
}

}} // namespace Slic3r::GUI
