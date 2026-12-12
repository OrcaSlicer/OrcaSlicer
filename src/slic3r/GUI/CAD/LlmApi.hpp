#ifndef slic3r_GUI_LlmApi_hpp_
#define slic3r_GUI_LlmApi_hpp_

// Direct-API backends for the Design tab assistant: Anthropic Messages, OpenAI-compatible chat completions (also Ollama's /v1).
// The app runs the tool loop itself against its own MCP endpoint (LlmMcp.hpp), so these providers can only ever call what llm_call_refusal()
// lets through: there is no shell, no file access of their own. Keys live in the OS keyring (or an environment variable).
// docs/HLSD/design-assistant.md

#include "slic3r/GUI/CAD/LlmAgent.hpp"
#include "slic3r/GUI/CAD/LlmMcp.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

bool llm_agent_is_api(const std::string& agent);   // "anthropic" | "openai" | "ollama"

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
    std::string prompt;
    std::string session_id;   // "" starts a conversation
    std::string system;
    // For tests; the app leaves them empty. The catalog the calls are checked against (default: the app's) and the provider's HTTP
    // (default: llm_http_post).
    const CommandCatalog* catalog = nullptr;
    std::function<std::string(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body,
                              std::string& err)>
                                              post;
};

// Runs one turn on the calling (worker) thread. `emit` may be called from it; the caller marshals to the UI. Returns "" on
// success, else the reason. `set_canceller` receives a function that aborts the request in flight.
std::string llm_api_run(const LlmApiRequest& req, const std::function<void(const LlmEvent&)>& emit, const std::function<bool()>& cancelled,
                        const std::function<void(std::function<void()>)>& set_canceller);

}} // namespace Slic3r::GUI

#endif
