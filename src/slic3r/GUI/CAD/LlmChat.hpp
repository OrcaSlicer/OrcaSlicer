#ifndef slic3r_GUI_LlmChat_hpp_
#define slic3r_GUI_LlmChat_hpp_

// The Assistant's chat as it is kept in a project (Model::cad_chat). A project may come from anyone, so reading is bounded and
// never fails: what is not understood is left out. Lines are only shown; nothing read here is sent to an agent, and no agent
// session is stored. docs/HLSD/design-assistant.md

#include "slic3r/GUI/CAD/LlmRender.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

struct LlmChat
{
    bool                 save = true;   // false: the user keeps this project's chat out of its file
    std::vector<LlmLine> lines;
};

// Limits of a saved chat, the same when writing and when reading. The newest lines are the ones kept.
constexpr std::size_t kLlmChatMaxLines    = 2000;
constexpr std::size_t kLlmChatMaxText     = 200 * 1024;   // bytes of text, all lines together
constexpr std::size_t kLlmChatMaxNewlines = 4000;         // bounds what a table can make the page grow to

// "" when there is nothing to keep.
std::string llm_chat_to_json(const LlmChat& chat);
LlmChat     llm_chat_from_json(const std::string& json);

}} // namespace Slic3r::GUI

#endif
