#ifndef slic3r_GUI_LlmApi_hpp_
#define slic3r_GUI_LlmApi_hpp_

// Direct-API backends for the Design tab assistant: Anthropic Messages, OpenAI-compatible chat completions (also Ollama's /v1), each a
// provider behind one interface. The app runs the tool loop itself against its own MCP endpoint (LlmMcp.hpp), whose Assistant scope holds
// every call to llm_call_refusal(): there is no shell, no file access of their own. Keys live in the OS keyring (or an environment
// variable). docs/HLSD/design-assistant.md

#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

// The API agents, as {id, label}.
const std::vector<std::pair<std::string, std::string>>& llm_api_providers();
bool llm_agent_is_api(const std::string& agent);

// Key for a provider: ORCA_LLM_API_KEY, the provider's usual variable (ANTHROPIC_API_KEY / OPENAI_API_KEY), then the OS keyring.
// UI thread only (the keyring may talk to a desktop service).
std::string llm_api_key(const std::string& provider);
bool        llm_api_key_save(const std::string& provider, const std::string& key);   // empty key removes it
bool        llm_api_key_present(const std::string& provider);

struct LlmApiRequest {
    std::string provider;     // anthropic | openai | ollama
    std::string url;          // base URL; empty = the provider's default
    std::string key;          // see llm_api_key
    std::string model;
    LlmMcpEndpoint endpoint;  // the app's MCP endpoint
    LlmTurnInput   input;     // what the user sent: there is no Read tool here, so the content of the files goes to the model
    std::string session_id;   // "" starts a conversation
    std::string system;
    // For tests; the app leaves them empty. The catalog the calls are checked against (default: the app's) and the provider's HTTP
    // (default: llm_http_post).
    const CommandCatalog* catalog = nullptr;
    std::function<std::string(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body,
                              std::string& err)>
                                              post;
};

// The attachments of a message as an API model takes them: images as data, text files as text, and everything else (CAD files, which the
// app reads itself) as the paths design_import_step is given.
struct LlmApiAttachments {
    std::vector<std::pair<std::string, std::string>> images;   // media type, base64
    std::string                                      text;     // the text files, each under its name
    std::vector<std::string>                         cad;      // paths, as the user picked them
};

// The text a model reads for `input`, with the attachments in `att`. A file is told apart by its name, so a path of another system
// (C:\...) is read the same as any other.
std::string llm_api_prompt(const LlmTurnInput& input, LlmApiAttachments& att);

// Runs one turn on the calling (worker) thread. `emit` may be called from it; the caller marshals to the UI. Returns "" on
// success, else the reason. `set_canceller` receives a function that aborts the request in flight.
std::string llm_api_run(const LlmApiRequest& req, const std::function<void(const LlmEvent&)>& emit, const std::function<bool()>& cancelled,
                        const std::function<void(std::function<void()>)>& set_canceller);

// Drops the messages kept for a conversation. Returns whether there were any.
bool llm_api_forget(const std::string& session_id);

}} // namespace Slic3r::GUI

#endif
