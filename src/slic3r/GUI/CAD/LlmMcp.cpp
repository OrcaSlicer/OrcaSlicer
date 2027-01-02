#include "slic3r/GUI/CAD/LlmMcp.hpp"
#include "slic3r/GUI/CommandCatalog.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Mcp/McpEndpoint.hpp"
#include "slic3r/GUI/Mcp/ModalTracker.hpp"
#include "slic3r/Utils/Http.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

using json = nlohmann::json;

const char* const kOffered[] = {"tool_list", "tool_describe", "tool_call"};

std::string clip(std::string s, size_t n)
{
    if (s.size() > n) { s.resize(n); s += "\n...[cut]"; }
    return s;
}

} // namespace

std::string llm_http_post(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body,
                          const std::function<void(std::function<void()>)>& set_canceller, std::string& err)
{
    Http http = Http::post(url);
    for (const auto& h : headers) http.header(h.first, h.second);
    http.header("Content-Type", "application/json");
    http.set_post_body(body).timeout_connect(20).timeout_max(600);
    auto prom = std::make_shared<std::promise<std::pair<bool, std::string>>>();
    auto fut  = prom->get_future();
    http.on_complete([prom](std::string b, unsigned) { prom->set_value({true, std::move(b)}); })
        .on_error([prom](std::string b, std::string e, unsigned status) {
            // Providers put the useful sentence in the body ({"error":{"message":...}}).
            const json j = json::parse(b, nullptr, false);
            std::string msg;
            if (j.is_object() && j.contains("error")) msg = j["error"].is_object() ? j["error"].value("message", j["error"].dump()) : j["error"].dump();
            prom->set_value({false, "HTTP " + std::to_string(status) + ": " + (msg.empty() ? e : msg)});
        });
    Http::Ptr running = http.perform();
    set_canceller([running]() { running->cancel(); });
    auto r = fut.get();
    set_canceller({});
    if (!r.first) err = r.second;
    return r.second;
}

LlmMcpEndpoint llm_mcp_endpoint(std::string& why)
{
    const Mcp::McpEndpoint* e = wxGetApp().mcp_endpoint();
    if (e == nullptr || !e->serving()) {
        why = "the app's MCP server is off: switch it on in Preferences (MCP)";
        return {};
    }
    return {"http://127.0.0.1:" + std::to_string(e->port()) + "/mcp", e->assistant_token()};
}

std::string llm_command_of(const std::string& name, const json& args)
{
    if (name == "tool_call" && args.is_object() && args.contains("tool") && args["tool"].is_string()) return args["tool"].get<std::string>();
    return name;
}

std::string llm_call_refusal(const CommandCatalog& catalog, const std::string& name, const json& args)
{
    if (std::find(std::begin(kOffered), std::end(kOffered), name) == std::end(kOffered))
        return "No tool " + name + ": use tool_list, tool_describe and tool_call (tool_call runs any command by name).";
    if (name != "tool_call") return {};
    const std::string inner = llm_command_of(name, args);
    if (inner == "tool_call") return "tool_call calls another command, not itself.";
    // The log can hold a print host's address with its password in it, in any shape; it only reads, so nothing else would stop it.
    if (inner == "app_log") return "app_log is not available to the Assistant: the log can hold a print host's address with its password.";
    // A command the catalog does not know is the app's to refuse, with its suggestions; only a known one can be out of bounds.
    const std::shared_ptr<const NativeCommand> def = catalog.lookup(inner);
    if (def && def->group != kDesignGroup && !def->read_only)
        return inner + " is outside the Design tab and changes things: the Assistant may run Design commands and commands that only read.";
    // Replacing a file is a write whichever group the command is in: design_export_step and window_screenshot take `overwrite` and would
    // otherwise replace any file the user can. A command that is asked to replace anything is refused; one that makes a new file is not.
    if (args.is_object() && args.contains("args") && args["args"].is_object()) {
        const json& inner_args = args["args"];
        const auto  replaces   = inner_args.find("overwrite");
        if ((replaces != inner_args.end() && !(replaces->is_boolean() && !replaces->get<bool>()) && !replaces->is_null()) ||
            inner_args.value("on_conflict", json("")) == "overwrite")
            return inner + " is asked to overwrite a file: the Assistant never replaces a file.";
    }
    return {};
}

namespace {

// Every text under a setting's value, without the credentials an address in it carries (print_host: user:password@host).
void redact_addresses(const std::string& key, json& value)
{
    if (value.is_string()) value = Mcp::redact_setting_value(key, value.get<std::string>());
    else if (value.is_structured())
        for (json& v : value) redact_addresses(key, v);
}

} // namespace

void llm_mask_secrets(json& data)
{
    if (data.is_array()) {
        for (json& v : data) llm_mask_secrets(v);
        return;
    }
    if (!data.is_object()) return;
    // An item of a settings read ({key, value, ...}) whose key is a secret: everything it carries besides what names it is the secret.
    const bool item = data.contains("key") && data["key"].is_string() && Mcp::is_secret_key(data["key"].get<std::string>());
    for (auto it = data.begin(); it != data.end(); ++it) {
        json& v = it.value();
        if (v.is_null()) continue;   // nothing set, nothing to hide
        const std::string& name   = it.key();
        const bool         names  = name == "key" || name == "type" || name == "label" || name == "category" || name == "where" || name == "meta";
        if (Mcp::is_secret_key(name) || (item && !names)) v = "(hidden)";
        else if (data.contains("key") && data["key"].is_string() && !names) redact_addresses(data["key"].get<std::string>(), v);
        else if (v.is_string()) redact_addresses(name, v);
        else llm_mask_secrets(v);
    }
}

std::string llm_tool_text(const std::string& name, const json& args)
{
    const bool inner = name == "tool_call" && args.is_object() && args.contains("tool");
    return llm_command_of(name, args) + "  " + clip((inner ? args.value("args", json::object()) : args).dump(), 200);
}

LlmMcpClient::LlmMcpClient(LlmMcpEndpoint endpoint, const CommandCatalog& catalog, std::function<void(std::function<void()>)> set_canceller)
    : m_endpoint(std::move(endpoint)), m_catalog(catalog), m_set_canceller(std::move(set_canceller))
{}

json LlmMcpClient::rpc(const std::string& method, const json& params)
{
    const json        body = {{"jsonrpc", "2.0"}, {"id", ++m_id}, {"method", method}, {"params", params}};
    std::string       err;
    const std::string reply = llm_http_post(m_endpoint.url, {{"Authorization", "Bearer " + m_endpoint.token}}, body.dump(), m_set_canceller, err);
    if (!err.empty()) throw std::runtime_error("the app's MCP endpoint did not answer (" + err + ")");
    json r = json::parse(reply, nullptr, false);
    if (!r.is_object()) throw std::runtime_error("the app's MCP endpoint sent an unreadable reply");
    return r;
}

std::string LlmMcpClient::initialize()
{
    const json r = rpc("initialize", {{"protocolVersion", "2025-06-18"}, {"capabilities", json::object()},
                                      {"clientInfo", {{"name", "Orca-CAD Assistant"}, {"version", "1"}}}});
    if (!r.contains("result")) throw std::runtime_error("the app's MCP endpoint refused the handshake: " + clip(r.dump(), 300));
    return r["result"].value("instructions", "");
}

std::vector<LlmTool> LlmMcpClient::tools()
{
    const json           r = rpc("tools/list", json::object());
    std::vector<LlmTool> out;
    if (r.contains("result"))
        for (const json& t : r["result"].value("tools", json::array()))
            if (const std::string n = t.value("name", ""); std::find(std::begin(kOffered), std::end(kOffered), n) != std::end(kOffered))
                out.push_back({n, t.value("description", ""), t.value("inputSchema", json::object())});
    if (out.size() != std::size(kOffered)) throw std::runtime_error("the app's MCP endpoint does not list tool_list, tool_describe and tool_call");
    return out;
}

std::pair<std::string, bool> LlmMcpClient::call(const std::string& name, const json& args)
{
    if (std::string why = llm_call_refusal(m_catalog, name, args); !why.empty()) return {why, true};
    try {
        const json r = rpc("tools/call", {{"name", name}, {"arguments", args.is_object() ? args : json::object()}});
        if (r.contains("error")) return {clip(r["error"].dump(), 30000), true};
        const json  res = r.value("result", json::object());
        std::string text;
        for (const json& block : res.value("content", json::array())) {
            if (!text.empty()) text += "\n";
            text += block.value("type", "") == "text" ? block.value("text", "") : "[" + block.value("type", "a block") + ": this agent is given text only]";
        }
        return {clip(text, 30000), res.value("isError", false)};
    } catch (const std::exception& e) {
        return {e.what(), true};
    }
}

}} // namespace Slic3r::GUI
