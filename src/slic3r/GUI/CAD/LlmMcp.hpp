#ifndef slic3r_GUI_LlmMcp_hpp_
#define slic3r_GUI_LlmMcp_hpp_

// What the Design tab's Assistant uses of the app's own MCP endpoint: where it is, a client that speaks to it over HTTP with the
// install's token, and the one check on a model's call. docs/HLSD/design-assistant.md

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

class CommandCatalog;

// POSTs a JSON body and returns the reply's body. On failure `err` is set ("HTTP <status>: <message>"). `set_canceller` receives a
// function that aborts the request in flight. Called on a worker thread.
std::string llm_http_post(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body,
                          const std::function<void(std::function<void()>)>& set_canceller, std::string& err);

struct LlmMcpEndpoint
{
    std::string url;     // http://127.0.0.1:<port>/mcp; empty when the app does not serve
    std::string token;   // the bearer token the endpoint wants of the Assistant: its own, which the endpoint holds to llm_call_refusal()
};

// The running app's endpoint. When it is not serving the url is empty and `why` says what to do. UI thread.
LlmMcpEndpoint llm_mcp_endpoint(std::string& why);

struct LlmTool
{
    std::string    name;
    std::string    description;
    nlohmann::json schema;
};

// "" when a model's call may be sent, else why not. The model is given only tool_list, tool_describe and tool_call; through
// tool_call it may run a Design command, or a command that only reads (window_screenshot, app_state). It never starts a print, runs a
// script or replaces a file (a call that sets `overwrite` is refused). Decided from the catalog, not from names written here.
std::string llm_call_refusal(const CommandCatalog& catalog, const std::string& name, const nlohmann::json& args);

// What the Assistant may read of a result: every value that belongs to a secret key (a password, API key or token, as is_secret_key() says) is
// replaced by "(hidden)". The model sends everything it reads to its provider, and a prompt injection can ask for it.
void llm_mask_secrets(nlohmann::json& data);

// The command a call runs: `tool` of a tool_call, else the name itself. What the panel shows and the turn counts.
std::string llm_command_of(const std::string& name, const nlohmann::json& args);

// One line for a call, "command  {arguments}": for a tool_call the command it runs and its own arguments, clipped. What the panel
// lists as the agent works.
std::string llm_tool_text(const std::string& name, const nlohmann::json& args);

// A client of the app's MCP endpoint, for one turn. Every call is a JSON-RPC POST with the token; it holds no state of its own.
class LlmMcpClient
{
public:
    LlmMcpClient(LlmMcpEndpoint endpoint, const CommandCatalog& catalog, std::function<void(std::function<void()>)> set_canceller);

    // The initialize handshake, which names this client in the app's activity log. Returns the server's instructions.
    // Throws std::runtime_error with a message fit for the user.
    std::string initialize();
    // tool_list, tool_describe and tool_call as tools/list gives them. Throws as initialize() does.
    std::vector<LlmTool> tools();
    // tools/call for a model's call: the text for the model and whether the call failed. A call llm_call_refusal() refuses is not sent.
    std::pair<std::string, bool> call(const std::string& name, const nlohmann::json& args);

private:
    nlohmann::json rpc(const std::string& method, const nlohmann::json& params);

    LlmMcpEndpoint                             m_endpoint;
    const CommandCatalog&                      m_catalog;
    std::function<void(std::function<void()>)> m_set_canceller;
    int                                        m_id = 0;
};

}} // namespace Slic3r::GUI

#endif
