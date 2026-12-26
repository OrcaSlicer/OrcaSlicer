#ifndef slic3r_GUI_LlmRender_hpp_
#define slic3r_GUI_LlmRender_hpp_

// The Assistant pane's chat as one HTML page. Nothing here needs a window, so the page can be checked without one. What the model
// writes is untrusted: markdown is rendered without raw HTML, and the page carries a policy that lets it load nothing.
// docs/HLSD/design-assistant.md

#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

// What a line of the chat is, which says how it is drawn.
enum class LlmLineKind { User, Reply, Tool, Error };

struct LlmLine
{
    std::string text;
    LlmLineKind kind = LlmLineKind::Reply;
    bool        dim  = false;   // Tool: a command that only reads, or a raw call, drawn lighter
    bool        transient = false;   // shown, never saved with the project: a raw call, a note of the pane's own
};

// Markdown of a reply as HTML, with raw HTML in it escaped (MD_FLAG_NOHTML). A link that is not http(s) or mailto goes nowhere.
std::string llm_markdown_html(const std::string& md);

// The policy of the page: no script, no network, only inline style and data: images.
extern const char* const kLlmPagePolicy;

// The whole page. `fg` and `bg` are CSS colours; `user_label` is what a user line starts with.
std::string llm_chat_page(const std::vector<LlmLine>& lines, const std::string& fg, const std::string& bg, const std::string& user_label);

}} // namespace Slic3r::GUI

#endif
