#pragma once

#include <cctype>
#include <string>

#include <nlohmann/json.hpp>

namespace Slic3r {

// Normal (non-capture) logs may record incoming printer payloads, but the free-form diagnostic
// text in them must not be copied into those logs: a status report can carry firmware fault text
// in `message`, and a command reply can carry it in `reason`. Credentials such as
// `system.get_access_code`'s `access_code` are masked as well. Mask those values wherever they
// occur so the protocol shape, codes and identifiers remain visible while the text does not.
//
// This is deliberately separate from PrinterCommLogger's redaction, which is compiled only into
// capture builds and follows the capture policy for printer text.
inline bool is_diagnostic_secret_key(const std::string& key)
{
    static const char* const kSecretKeys[] = {
        "access_code", "user_access_code", "dev_access_code", "passwd", "password", "pwd",
        "ticket", "token", "access_token", "refresh_token", "auth_token", "authkey", "auth_key",
        "secret", "sec_link", "license", "auth_code", "code_verifier", "id_token", "provider_token",
        "provider_refresh_token", "client_secret", "api_key", "apikey", "credential"};
    std::string lower = key;
    for (char& c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* secret : kSecretKeys)
        if (lower == secret)
            return true;
    return false;
}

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
        if (it.key() == "message" || it.key() == "reason" || is_diagnostic_secret_key(it.key()))
            it.value() = "<redacted>";
        else
            redact_diagnostic_text_in_place(it.value());
    }
}

// A field value logged outside the object that names its key: the same key-based masking is
// applied so a sensitive key or nested diagnostic value is not copied into an ordinary log.
inline std::string redact_diagnostic_field_value(const std::string& key, const nlohmann::json& value)
{
    nlohmann::json wrapper = nlohmann::json::object();
    wrapper[key]           = value;
    redact_diagnostic_text_in_place(wrapper);
    return wrapper.at(key).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// A single free-text diagnostic value logged outside a payload structure (a reply reason or a
// refusal notice): masked when non-empty so printer-supplied text never reaches a normal log.
inline std::string redact_diagnostic_field(const std::string& value)
{
    if (value.empty())
        return value;
    nlohmann::json wrapped = {{"message", value}};
    redact_diagnostic_text_in_place(wrapped);
    return wrapped.at("message").get<std::string>();
}

// A parsed payload with its diagnostic text masked. Invalid UTF-8 is replaced rather than
// throwing from a log statement.
inline std::string redact_diagnostic_text(nlohmann::json payload)
{
    if (payload.is_string())
        return "<redacted>";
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
