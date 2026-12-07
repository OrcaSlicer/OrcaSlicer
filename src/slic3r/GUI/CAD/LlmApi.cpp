#include <boost/filesystem/path.hpp>
#include <cctype>
#include <exception>
#include <functional>
#include <ios>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include <wx/string.h>
#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmApi.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/NativeCommands.hpp"

#include <wx/secretstore.h>
#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace Slic3r { namespace GUI {

namespace {

namespace fs = boost::filesystem;
using json   = nlohmann::json;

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

// Conversations live in memory, keyed by the session id handed back to the panel.
std::mutex                 g_mutex;
std::map<std::string, json> g_sessions;   // provider-format message arrays
int                        g_next = 0;

struct Attachments { std::vector<std::pair<std::string, std::string>> images; /* mime, base64 */ std::string text; std::string cad; };

// The panel appends "Attached files...: \n- path" to the prompt for the CLI agents. Here there is no Read tool, so images become
// image blocks, text files are inlined, and CAD files stay as paths for design_import_step (the app reads those itself).
std::string split_attachments(const std::string& prompt, Attachments& att)
{
    const size_t m = prompt.find("\n\nAttached files.");
    if (m == std::string::npos) return prompt;
    std::string head = prompt.substr(0, m);
    std::istringstream in(prompt.substr(m));
    std::string        line, tail;
    while (std::getline(in, line)) {
        if (line.rfind("- /", 0) != 0) {
            if (line.rfind("First look at", 0) == 0) tail += "\n\n" + line;
            continue;
        }
        const fs::path p = line.substr(2);
        std::string    ext = p.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        std::ifstream f(p.string(), std::ios::binary);
        if (!f) continue;
        std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" || ext == ".webp") {
            if (data.size() < 8u * 1024 * 1024)
                att.images.push_back({ext == ".png" ? "image/png" : ext == ".gif" ? "image/gif" : ext == ".webp" ? "image/webp" : "image/jpeg", base64(data)});
        } else if (ext == ".txt" || ext == ".md" || ext == ".csv" || ext == ".json" || ext == ".yaml" || ext == ".yml" || ext == ".py" || ext == ".xml" || ext == ".log") {
            att.text += "\n\n--- " + p.filename().string() + " ---\n" + clip(data, 100000);
        } else {
            att.cad += "\n- " + p.string();
        }
    }
    if (!att.cad.empty()) head += "\n\nCAD files to import with design_import_step (give it the path):" + att.cad;
    return head + att.text + tail;
}

void emit_tool(const std::function<void(const LlmEvent&)>& emit, const std::string& name, const json& args)
{
    LlmEvent e;
    e.kind = LlmEvent::Tool;
    e.text = llm_tool_text(name, args);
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

} // namespace

bool llm_agent_is_api(const std::string& a) { return a == "anthropic" || a == "openai" || a == "ollama"; }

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

std::string llm_api_run(const LlmApiRequest& rq, const std::function<void(const LlmEvent&)>& emit, const std::function<bool()>& cancelled,
                        const std::function<void(std::function<void()>)>& set_canceller)
{
    try {
        const CommandCatalog& catalog = rq.catalog != nullptr ? *rq.catalog : NativeCommands::instance();
        LlmMcpClient          mcp(rq.endpoint, catalog, set_canceller);
        const std::string     instructions = mcp.initialize();   // what the server tells every client; it follows our system text
        const std::vector<LlmTool> tools   = mcp.tools();
        const std::string          system  = rq.system + "\n\nThe app's MCP server says:\n" + instructions;
        const bool anthropic = rq.provider == "anthropic";
        std::string base = rq.url;
        if (base.empty()) base = anthropic ? "https://api.anthropic.com" : rq.provider == "ollama" ? "http://localhost:11434/v1" : "https://api.openai.com/v1";
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (rq.provider != "ollama" && rq.key.empty())
            return std::string("no API key: set it in the Assistant pane (Settings), or in the ") + (anthropic ? "ANTHROPIC_API_KEY" : "OPENAI_API_KEY") + " environment variable";
        if (rq.model.empty()) return "choose a model in the Assistant pane (Settings)";

        // Conversation so far
        std::string sid = rq.session_id;
        json        msgs = json::array();
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (auto it = g_sessions.find(sid); !sid.empty() && it != g_sessions.end()) msgs = it->second;
            else sid = "api-" + std::to_string(++g_next);
        }
        Attachments att;
        const std::string text = split_attachments(rq.prompt, att);
        if (anthropic) {
            json content = json::array();
            for (const auto& im : att.images) content.push_back({{"type", "image"}, {"source", {{"type", "base64"}, {"media_type", im.first}, {"data", im.second}}}});
            content.push_back({{"type", "text"}, {"text", text}});
            msgs.push_back({{"role", "user"}, {"content", content}});
        } else if (att.images.empty()) {
            msgs.push_back({{"role", "user"}, {"content", text}});
        } else {
            json content = json::array({{{"type", "text"}, {"text", text}}});
            for (const auto& im : att.images) content.push_back({{"type", "image_url"}, {"image_url", {{"url", "data:" + im.first + ";base64," + im.second}}}});
            msgs.push_back({{"role", "user"}, {"content", content}});
        }

        json tool_defs = json::array();
        for (const LlmTool& t : tools)
            tool_defs.push_back(anthropic ? json{{"name", t.name}, {"description", t.description}, {"input_schema", t.schema}}
                                          : json{{"type", "function"}, {"function", {{"name", t.name}, {"description", t.description}, {"parameters", t.schema}}}});

        std::string final_text;
        std::string err;
        for (int step = 0; step < kMaxSteps; ++step) {
            if (cancelled()) return "stopped";
            json body;
            std::vector<std::pair<std::string, std::string>> hdr;
            std::string url;
            if (anthropic) {
                body = {{"model", rq.model}, {"max_tokens", 8192}, {"system", system}, {"tools", tool_defs}, {"messages", msgs}};
                hdr  = {{"x-api-key", rq.key}, {"anthropic-version", "2023-06-01"}};
                url  = base + "/v1/messages";
            } else {
                json all = json::array({{{"role", "system"}, {"content", system}}});
                for (const json& m : msgs) all.push_back(m);
                body = {{"model", rq.model}, {"messages", all}, {"tools", tool_defs}};
                if (!rq.key.empty()) hdr = {{"Authorization", "Bearer " + rq.key}};
                url = base + "/chat/completions";
            }
            const std::string reply = rq.post ? rq.post(url, hdr, body.dump(), err) : llm_http_post(url, hdr, body.dump(), set_canceller, err);
            if (!err.empty()) return cancelled() ? "stopped" : err;
            const json r = json::parse(reply, nullptr, false);
            if (r.is_discarded()) return "the provider sent an unreadable reply";

            std::vector<std::pair<std::string, json>> calls;   // id, {name,args}
            std::string said;
            if (anthropic) {
                const json content = r.value("content", json::array());
                msgs.push_back({{"role", "assistant"}, {"content", content}});
                for (const json& b : content) {
                    if (b.value("type", "") == "text") said += b.value("text", "");
                    else if (b.value("type", "") == "tool_use") calls.push_back({b.value("id", ""), json{{"name", b.value("name", "")}, {"args", b.value("input", json::object())}}});
                }
            } else {
                if (!r.contains("choices") || r["choices"].empty()) return "the provider returned no answer: " + clip(reply, 300);
                const json m = r["choices"][0].value("message", json::object());
                json keep = {{"role", "assistant"}, {"content", m.contains("content") ? m["content"] : json("")}};
                if (m.contains("tool_calls") && m["tool_calls"].is_array() && !m["tool_calls"].empty()) keep["tool_calls"] = m["tool_calls"];
                msgs.push_back(keep);
                if (m.contains("content") && m["content"].is_string()) said = m["content"].get<std::string>();
                for (const json& tc : keep.value("tool_calls", json::array())) {
                    const json fn = tc.value("function", json::object());
                    json args = fn.contains("arguments") ? fn["arguments"] : json::object();
                    if (args.is_string()) { args = json::parse(args.get<std::string>(), nullptr, false); if (args.is_discarded()) args = json::object(); }
                    calls.push_back({tc.value("id", ""), json{{"name", fn.value("name", "")}, {"args", args}}});
                }
            }
            emit_text(emit, said);
            final_text = said;
            if (calls.empty()) break;

            json results = json::array();
            for (const auto& c : calls) {
                if (cancelled()) return "stopped";
                const std::string name = c.second["name"];
                emit_tool(emit, name, c.second["args"]);
                const auto out = mcp.call(name, c.second["args"]);
                if (anthropic) results.push_back({{"type", "tool_result"}, {"tool_use_id", c.first}, {"content", out.first}, {"is_error", out.second}});
                else msgs.push_back({{"role", "tool"}, {"tool_call_id", c.first}, {"content", out.first}});
            }
            if (anthropic) msgs.push_back({{"role", "user"}, {"content", results}});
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
