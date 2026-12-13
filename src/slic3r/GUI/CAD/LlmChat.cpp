#include "slic3r/GUI/CAD/LlmChat.hpp"
#include "slic3r/GUI/CAD/LlmRender.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

using nlohmann::json;

constexpr std::size_t kMaxJson = 2 * 1024 * 1024;

const char* kind_name(LlmLineKind kind)
{
    switch (kind) {
    case LlmLineKind::User: return "user";
    case LlmLineKind::Reply: return "reply";
    case LlmLineKind::Tool: return "tool";
    case LlmLineKind::Error: break;   // not saved: an agent's error text can hold local paths
    }
    return nullptr;
}

// The newest lines that fit the limits, in their order. A line too large by itself is left out, not the ones before it.
std::vector<LlmLine> newest_that_fit(const std::vector<LlmLine>& lines)
{
    std::vector<LlmLine> kept;
    std::size_t          text = 0, newlines = 0;
    for (auto it = lines.rbegin(); it != lines.rend() && kept.size() < kLlmChatMaxLines; ++it) {
        if (it->transient || it->text.empty() || !kind_name(it->kind)) continue;
        const std::size_t n = std::size_t(std::count(it->text.begin(), it->text.end(), '\n'));
        if (it->text.size() > kLlmChatMaxText || n > kLlmChatMaxNewlines) continue;
        if (text + it->text.size() > kLlmChatMaxText || newlines + n > kLlmChatMaxNewlines) break;
        text += it->text.size();
        newlines += n;
        kept.push_back(*it);
    }
    std::reverse(kept.begin(), kept.end());
    return kept;
}

} // namespace

std::string llm_chat_to_json(const LlmChat& chat)
{
    json doc = {{"version", 1}};
    if (!chat.save) {
        doc["save"] = false;
    } else {
        json lines = json::array();
        for (const LlmLine& line : newest_that_fit(chat.lines)) {
            json entry = {{"kind", kind_name(line.kind)}, {"text", line.text}};
            if (line.dim) entry["dim"] = true;
            lines.push_back(std::move(entry));
        }
        if (lines.empty()) return {};
        doc["lines"] = std::move(lines);
    }
    return doc.dump(-1, ' ', false, json::error_handler_t::replace);
}

LlmChat llm_chat_from_json(const std::string& text)
{
    if (text.empty() || text.size() > kMaxJson) return {};
    const json doc = json::parse(text, nullptr, false);
    if (!doc.is_object()) return {};
    const auto version = doc.find("version");
    if (version == doc.end() || !version->is_number_integer() || *version != 1) return {};

    LlmChat    chat;
    const auto save = doc.find("save");
    if (save != doc.end() && save->is_boolean() && !save->get<bool>()) {
        chat.save = false;
        return chat;
    }
    const auto lines = doc.find("lines");
    if (lines == doc.end() || !lines->is_array()) return chat;
    for (const json& entry : *lines) {
        if (!entry.is_object()) continue;
        const auto kind = entry.find("kind"), body = entry.find("text"), dim = entry.find("dim");
        if (kind == entry.end() || !kind->is_string() || body == entry.end() || !body->is_string()) continue;
        LlmLine line;
        if (*kind == "user") line.kind = LlmLineKind::User;
        else if (*kind == "reply") line.kind = LlmLineKind::Reply;
        else if (*kind == "tool") line.kind = LlmLineKind::Tool;
        else continue;
        line.text = body->get<std::string>();
        line.dim  = dim != entry.end() && dim->is_boolean() && dim->get<bool>();
        chat.lines.push_back(std::move(line));
    }
    chat.lines = newest_that_fit(chat.lines);
    return chat;
}

}} // namespace Slic3r::GUI
