#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CommandCatalog.hpp"
#include "slic3r/GUI/NativeCommands.hpp"

#include <wx/secretstore.h>
#include <wx/string.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

using json = nlohmann::json;

const char* kService = "OrcaCAD LLM";

std::string clip(std::string s, size_t n)
{
    if (s.size() > n) { s.resize(n); s += "\n...[cut]"; }
    return s;
}

std::string base64(const std::string& in)
{
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    for (size_t i = 0; i < in.size(); i += 3) {
        const unsigned v = (unsigned char) in[i] << 16 | (i + 1 < in.size() ? (unsigned char) in[i + 1] << 8 : 0) | (i + 2 < in.size() ? (unsigned char) in[i + 2] : 0);
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += i + 1 < in.size() ? t[v >> 6 & 63] : '=';
        out += i + 2 < in.size() ? t[v & 63] : '=';
    }
    return out;
}

// Conversations live in memory, keyed by the session id handed back to the panel, until llm_api_forget().
std::mutex                  g_mutex;
std::map<std::string, json> g_sessions;   // provider-format message arrays
int                         g_next = 0;

// The last component of a path of either system: the paths are the user's, and a Windows one has no '/' for boost to split on here.
std::string base_name(const std::string& path)
{
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

std::string lower_extension(const std::string& path)
{
    const std::string name = base_name(path);
    const size_t      dot  = name.find_last_of('.');
    std::string       ext  = dot == std::string::npos ? std::string() : name.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return ext;
}

void emit_tool(const std::function<void(const LlmEvent&)>& emit, const std::string& name, const json& args)
{
    LlmEvent e;
    e.kind = LlmEvent::Tool;
    e.text     = llm_tool_text(name, args);
    e.commands = {llm_command_of(name, args)};
    emit(e);
}

void emit_text(const std::function<void(const LlmEvent&)>& emit, const std::string& t)
{
    if (t.empty()) return;
    LlmEvent e;
    e.kind = LlmEvent::Text;
    e.text = t;
    emit(e);
}

constexpr int kMaxSteps = 40;   // tool round-trips in one turn

// ---- providers ---------------------------------------------------------------------------------------------------------------------

struct ToolUse { std::string id, name; json args; };

struct ToolOutcome { std::string id, text; bool error = false; };

struct HttpCall { std::string url; std::vector<std::pair<std::string, std::string>> headers; std::string body; };

// What differs between providers: how a request is written, how a reply is read, and how the messages of the conversation look.
class LlmProvider
{
public:
    virtual ~LlmProvider() = default;
    virtual std::string default_url() const = 0;
    virtual std::string key_name() const = 0;   // the environment variable that holds the key, for the message
    virtual bool        needs_key() const { return true; }
    virtual json        user_message(const std::string& text, const LlmApiAttachments& att) const = 0;
    virtual HttpCall    request(const std::string& base, const LlmApiRequest& rq, const std::string& system, const json& msgs, const std::vector<LlmTool>& tools) const = 0;
    // Reads the reply, adds the assistant's message to `msgs`, and returns "" or why the reply cannot be used.
    virtual std::string reply(const std::string& raw, json& msgs, std::string& said, std::vector<ToolUse>& calls) const = 0;
    virtual void        add_results(json& msgs, const std::vector<ToolOutcome>& results) const = 0;
};

class AnthropicProvider final : public LlmProvider
{
public:
    std::string default_url() const override { return "https://api.anthropic.com"; }
    std::string key_name() const override { return "ANTHROPIC_API_KEY"; }

    json user_message(const std::string& text, const LlmApiAttachments& att) const override
    {
        json content = json::array();
        for (const auto& im : att.images) content.push_back({{"type", "image"}, {"source", {{"type", "base64"}, {"media_type", im.first}, {"data", im.second}}}});
        content.push_back({{"type", "text"}, {"text", text}});
        return {{"role", "user"}, {"content", content}};
    }

    HttpCall request(const std::string& base, const LlmApiRequest& rq, const std::string& system, const json& msgs, const std::vector<LlmTool>& tools) const override
    {
        json defs = json::array();
        for (const LlmTool& t : tools) defs.push_back({{"name", t.name}, {"description", t.description}, {"input_schema", t.schema}});
        return {base + "/v1/messages", {{"x-api-key", rq.key}, {"anthropic-version", "2023-06-01"}},
                json{{"model", rq.model}, {"max_tokens", 8192}, {"system", system}, {"tools", defs}, {"messages", msgs}}.dump()};
    }

    std::string reply(const std::string& raw, json& msgs, std::string& said, std::vector<ToolUse>& calls) const override
    {
        const json r = json::parse(raw, nullptr, false);
        if (r.is_discarded()) return "the provider sent an unreadable reply";
        const json content = r.value("content", json::array());
        msgs.push_back({{"role", "assistant"}, {"content", content}});
        for (const json& b : content) {
            if (b.value("type", "") == "text") said += b.value("text", "");
            else if (b.value("type", "") == "tool_use") calls.push_back({b.value("id", ""), b.value("name", ""), b.value("input", json::object())});
        }
        return {};
    }

    void add_results(json& msgs, const std::vector<ToolOutcome>& results) const override
    {
        json blocks = json::array();
        for (const ToolOutcome& o : results) blocks.push_back({{"type", "tool_result"}, {"tool_use_id", o.id}, {"content", o.text}, {"is_error", o.error}});
        msgs.push_back({{"role", "user"}, {"content", blocks}});
    }
};

// OpenAI chat completions, and any server that speaks them (Ollama's /v1 among them).
class OpenAiProvider final : public LlmProvider
{
public:
    explicit OpenAiProvider(bool ollama) : m_ollama(ollama) {}
    std::string default_url() const override { return m_ollama ? "http://localhost:11434/v1" : "https://api.openai.com/v1"; }
    std::string key_name() const override { return "OPENAI_API_KEY"; }
    bool        needs_key() const override { return !m_ollama; }

    json user_message(const std::string& text, const LlmApiAttachments& att) const override
    {
        if (att.images.empty()) return {{"role", "user"}, {"content", text}};
        json content = json::array({{{"type", "text"}, {"text", text}}});
        for (const auto& im : att.images) content.push_back({{"type", "image_url"}, {"image_url", {{"url", "data:" + im.first + ";base64," + im.second}}}});
        return {{"role", "user"}, {"content", content}};
    }

    HttpCall request(const std::string& base, const LlmApiRequest& rq, const std::string& system, const json& msgs, const std::vector<LlmTool>& tools) const override
    {
        json defs = json::array();
        for (const LlmTool& t : tools) defs.push_back({{"type", "function"}, {"function", {{"name", t.name}, {"description", t.description}, {"parameters", t.schema}}}});
        json all = json::array({{{"role", "system"}, {"content", system}}});
        for (const json& m : msgs) all.push_back(m);
        HttpCall call{base + "/chat/completions", {}, json{{"model", rq.model}, {"messages", all}, {"tools", defs}}.dump()};
        if (!rq.key.empty()) call.headers = {{"Authorization", "Bearer " + rq.key}};
        return call;
    }

    std::string reply(const std::string& raw, json& msgs, std::string& said, std::vector<ToolUse>& calls) const override
    {
        const json r = json::parse(raw, nullptr, false);
        if (r.is_discarded()) return "the provider sent an unreadable reply";
        if (!r.contains("choices") || r["choices"].empty()) return "the provider returned no answer: " + clip(raw, 300);
        const json m = r["choices"][0].value("message", json::object());
        json keep = {{"role", "assistant"}, {"content", m.contains("content") ? m["content"] : json("")}};
        if (m.contains("tool_calls") && m["tool_calls"].is_array() && !m["tool_calls"].empty()) keep["tool_calls"] = m["tool_calls"];
        msgs.push_back(keep);
        if (m.contains("content") && m["content"].is_string()) said = m["content"].get<std::string>();
        for (const json& tc : keep.value("tool_calls", json::array())) {
            const json fn = tc.value("function", json::object());
            json args = fn.contains("arguments") ? fn["arguments"] : json::object();
            if (args.is_string()) { args = json::parse(args.get<std::string>(), nullptr, false); if (args.is_discarded()) args = json::object(); }
            calls.push_back({tc.value("id", ""), fn.value("name", ""), args});
        }
        return {};
    }

    void add_results(json& msgs, const std::vector<ToolOutcome>& results) const override
    {
        for (const ToolOutcome& o : results) msgs.push_back({{"role", "tool"}, {"tool_call_id", o.id}, {"content", o.text}});
    }

private:
    bool m_ollama;
};

std::unique_ptr<LlmProvider> make_provider(const std::string& name)
{
    if (name == "anthropic") return std::make_unique<AnthropicProvider>();
    if (name == "openai" || name == "ollama") return std::make_unique<OpenAiProvider>(name == "ollama");
    return nullptr;
}

} // namespace

const std::vector<std::pair<std::string, std::string>>& llm_api_providers()
{
    static const std::vector<std::pair<std::string, std::string>> providers = {
        {"anthropic", "Anthropic API"}, {"openai", "OpenAI-compatible API"}, {"ollama", "Ollama (local)"}};
    return providers;
}

bool llm_agent_is_api(const std::string& a)
{
    const auto& all = llm_api_providers();
    return std::any_of(all.begin(), all.end(), [&](const auto& p) { return p.first == a; });
}

std::string llm_api_key(const std::string& provider)
{
    for (const char* v : {"ORCA_LLM_API_KEY", provider == "anthropic" ? "ANTHROPIC_API_KEY" : provider == "openai" ? "OPENAI_API_KEY" : "ORCA_LLM_UNSET"})
        if (const char* e = std::getenv(v); e && *e) return e;
    wxSecretStore store = wxSecretStore::GetDefault();
    wxString      user;
    wxSecretValue value;
    if (store.IsOk() && store.Load(wxString::FromUTF8(kService) + " " + provider, user, value)) return std::string(value.GetAsString().ToUTF8());
    return {};
}

bool llm_api_key_save(const std::string& provider, const std::string& key)
{
    wxSecretStore store = wxSecretStore::GetDefault();
    if (!store.IsOk()) return false;
    const wxString svc = wxString::FromUTF8(kService) + " " + provider;
    if (key.empty()) return store.Delete(svc);
    return store.Save(svc, wxString::FromUTF8("api-key"), wxSecretValue(wxString::FromUTF8(key)));
}

bool llm_api_key_present(const std::string& provider) { return !llm_api_key(provider).empty(); }

bool llm_api_forget(const std::string& session_id)
{
    std::lock_guard<std::mutex> lk(g_mutex);
    return g_sessions.erase(session_id) > 0;
}

// An API model has no Read tool: images become image blocks, text files are inlined, and CAD files stay as paths for design_import_step
// (the app reads those itself). Files are told apart by their name, and only the ones that are read are opened.
std::string llm_api_prompt(const LlmTurnInput& input, LlmApiAttachments& att)
{
    static const char* const image_ext[] = {".png", ".jpg", ".jpeg", ".gif", ".webp"};
    static const char* const text_ext[]  = {".txt", ".md", ".csv", ".json", ".yaml", ".yml", ".py", ".xml", ".log"};
    const auto               in          = [](const char* const* first, size_t n, const std::string& ext) { return std::find(first, first + n, ext) != first + n; };
    for (const std::string& path : input.files) {
        const std::string ext = lower_extension(path);
        const bool        img = in(image_ext, std::size(image_ext), ext);
        if (ext == ".pdf") { att.text += "\n\n--- " + base_name(path) + " ---\n(a PDF, which this agent cannot read)"; continue; }
        if (!img && !in(text_ext, std::size(text_ext), ext)) { att.cad.push_back(path); continue; }
        std::ifstream f(path, std::ios::binary);
        if (!f) continue;
        const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (img) {
            if (data.size() < 8u * 1024 * 1024)
                att.images.push_back({ext == ".png" ? "image/png" : ext == ".gif" ? "image/gif" : ext == ".webp" ? "image/webp" : "image/jpeg", base64(data)});
        } else
            att.text += "\n\n--- " + base_name(path) + " ---\n" + clip(data, 100000);
    }
    std::string head = input.text;
    if (!att.cad.empty()) {
        head += "\n\nCAD files to import with design_import_step (give it the path):";
        for (const std::string& p : att.cad) head += "\n- " + p;
    }
    // input.look_at_viewport is not honoured: window_screenshot answers with an image, which these providers' tool results do not carry here
    // (the pane does not offer the box for an API agent).
    return head + att.text;
}

std::string llm_api_run(const LlmApiRequest& rq, const std::function<void(const LlmEvent&)>& emit, const std::function<bool()>& cancelled,
                        const std::function<void(std::function<void()>)>& set_canceller)
{
    try {
        const std::unique_ptr<LlmProvider> provider = make_provider(rq.provider);
        if (!provider) return "unknown provider " + rq.provider;
        const CommandCatalog& catalog = rq.catalog != nullptr ? *rq.catalog : NativeCommands::instance();
        LlmMcpClient          mcp(rq.endpoint, catalog, set_canceller);
        const std::string     instructions = mcp.initialize();   // what the server tells every client; it follows our system text
        const std::vector<LlmTool> tools   = mcp.tools();
        const std::string          system  = rq.system + "\n\nThe app's MCP server says:\n" + instructions;
        std::string base = rq.url.empty() ? provider->default_url() : rq.url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (provider->needs_key() && rq.key.empty())
            return "no API key: set it in the Assistant pane (Settings), or in the " + provider->key_name() + " environment variable";
        if (rq.model.empty()) return "choose a model in the Assistant pane (Settings)";

        // Conversation so far
        std::string sid = rq.session_id;
        json        msgs = json::array();
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (auto it = g_sessions.find(sid); !sid.empty() && it != g_sessions.end()) msgs = it->second;
            else sid = "api-" + std::to_string(++g_next);
        }
        LlmApiAttachments att;
        const std::string text = llm_api_prompt(rq.input, att);
        msgs.push_back(provider->user_message(text, att));

        std::string final_text;
        std::string err;
        for (int step = 0; step < kMaxSteps; ++step) {
            if (cancelled()) return "stopped";
            const HttpCall    call  = provider->request(base, rq, system, msgs, tools);
            const std::string reply = rq.post ? rq.post(call.url, call.headers, call.body, err) : llm_http_post(call.url, call.headers, call.body, set_canceller, err);
            if (!err.empty()) return cancelled() ? "stopped" : err;
            std::vector<ToolUse> calls;
            std::string          said;
            if (std::string why = provider->reply(reply, msgs, said, calls); !why.empty()) return why;
            emit_text(emit, said);
            final_text = said;
            if (calls.empty()) break;

            std::vector<ToolOutcome> results;
            for (const ToolUse& c : calls) {
                if (cancelled()) return "stopped";
                emit_tool(emit, c.name, c.args);
                const auto out = mcp.call(c.name, c.args);
                results.push_back({c.id, out.first, out.second});
            }
            provider->add_results(msgs, results);
            if (step == kMaxSteps - 1) final_text += "\n(stopped after " + std::to_string(kMaxSteps) + " tool rounds)";
        }

        // Keep the conversation bounded: the oldest turns go first.
        while (msgs.size() > 60) msgs.erase(msgs.begin());
        auto starts_turn = [](const json& m) {
            if (m.value("role", "") != "user") return false;
            return m["content"].is_string() || (m["content"].is_array() && !m["content"].empty() && m["content"][0].value("type", "") != "tool_result");
        };
        while (!msgs.empty() && !starts_turn(msgs[0])) msgs.erase(msgs.begin());
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_sessions[sid] = msgs;
        }
        LlmEvent e;
        e.kind       = LlmEvent::Result;
        e.text       = final_text;
        e.session_id = sid;
        emit(e);
        return {};
    } catch (const std::exception& e) {
        return e.what();
    }
}

}} // namespace Slic3r::GUI
