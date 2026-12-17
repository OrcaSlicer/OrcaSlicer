#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace Slic3r {

// Normal (non-capture) logs may record incoming printer payloads, but the free-form diagnostic
// text in them must not be copied into those logs: a status report can carry firmware fault text
// in `message`, and a command reply can carry it in `reason`. Mask those values wherever they
// occur so the protocol shape, codes and identifiers remain visible while the text does not.
//
// This is deliberately separate from PrinterCommLogger's redaction, which is compiled only into
// capture builds and follows the capture policy for printer text.
inline void redact_diagnostic_text_in_place(nlohmann::json& node)
{
    if (node.is_array()) {
        for (auto& child : node)
            redact_diagnostic_text_in_place(child);
        return;
    }
    if (!node.is_object())
        return;

    for (auto it = node.begin(); it != node.end(); ++it) {
        if (it.key() == "message" || it.key() == "reason")
            it.value() = "<redacted>";
        else
            redact_diagnostic_text_in_place(it.value());
    }
}

// A parsed payload with its diagnostic text masked. Invalid UTF-8 is replaced rather than
// throwing from a log statement.
inline std::string redact_diagnostic_text(nlohmann::json payload)
{
    redact_diagnostic_text_in_place(payload);
    return payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// A payload that was not parsed as a JSON object or array is reduced to its size: its text is
// not inspected, so nothing in it can be known to be safe to log.
inline std::string redact_diagnostic_text(const std::string& payload)
{
    const nlohmann::json parsed = nlohmann::json::parse(payload, nullptr, false);
    if (parsed.is_discarded() || (!parsed.is_object() && !parsed.is_array()))
        return "<unparsed payload: " + std::to_string(payload.size()) + " bytes>";
    return redact_diagnostic_text(parsed);
}

} // namespace Slic3r
