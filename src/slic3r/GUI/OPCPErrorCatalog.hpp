#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace Slic3r::OPCP {

// Canonical eight-digit, uppercase hexadecimal key for a dialog code.
// Example: 0x80004002 -> "80004002".
std::string dialog_code_key(uint32_t code);

// Canonical sixteen-digit, uppercase hexadecimal key for an HMS attr/code pair.
// All 32 bits of `attr` are kept, including its reserved byte, so lookup is
// exact: the catalogue stores and matches the key as written and does not treat
// the reserved byte as a field it must validate.
// Example: (0x86000000, 0x00030001) -> "8600000000030001".
std::string hms_code_key(uint32_t attr, uint32_t code);

// Where a catalogue document came from. The bundled English resource records
// the OPCP repository and revision it was copied from so a later update can
// compare against the right source.
struct CatalogSource
{
    std::string repository;
    std::string revision;
    std::string chapter;
};

// The OPCP error catalogue: exact-key English messages for dialog codes and
// HMS keys. It does not choose a locale, fetch anything, or format display
// text; callers decide the fallback message and how to present the code.
//
// The bundled resource is resources/opcp/opcp_errors_en.json. To update it,
// copy the reviewed English messages from the OPCP chapter named in
// `source.chapter` at the commit in `source.revision`, keep the keys canonical,
// and bump SCHEMA_VERSION if the document shape changes. Record the new source
// revision in the same change.
//
// Document shape (schema_version 1):
// {
//   "schema_version": 1,
//   "locale": "en",
//   "source": {
//     "repository": "OPCP",
//     "revision": "<commit>",
//     "chapter": "opcp/14-error-identifiers.md"
//   },
//   "dialog": [
//     {"key": "80004002", "message": "The printer service does not support the command."}
//   ],
//   "hms": [
//     {"key": "8600000000030001", "message": "..."}
//   ]
// }
//
// Keys are exact, not patterns or masks: eight hexadecimal digits for a dialog
// code and sixteen for an HMS key. Validation is structural and all-or-nothing.
// parse() and load() return nullopt if the document has the wrong schema
// version, a wrong key width or character, a duplicate key, or an empty
// message. The catalogue does not interpret the protocol meaning of a key: a
// zero dialog code and the HMS reserved byte are stored and looked up as
// written, and the caller decides what those values mean. A failed replacement
// therefore leaves the caller's last valid catalogue usable.
class ErrorCatalog
{
public:
    static constexpr int SCHEMA_VERSION = 1;

    // Parse an already loaded JSON document.
    // On failure returns nullopt and, when `error` is not null, stores a reason.
    static std::optional<ErrorCatalog> parse(const nlohmann::json& document, std::string* error = nullptr);

    // Read and parse a local JSON document. This is the injectable source
    // boundary: a future source can supply the same document shape, or fail
    // without replacing the caller's current catalogue.
    static std::optional<ErrorCatalog> load(const std::string& path, std::string* error = nullptr);

    // Load the catalogue bundled under resources/opcp/opcp_errors_en.json.
    static std::optional<ErrorCatalog> load_bundled(std::string* error = nullptr);

    // The path used by load_bundled(). It follows resources_dir(), so it works
    // in both the build tree and an installed application.
    static std::string bundled_path();

    // Exact lookups. nullopt means the catalogue has no entry for this code
    // (including a code the protocol intentionally leaves uncatalogued, such as
    // module 88). A zero code is not special-cased here; the caller decides what
    // it means. The caller shows its own generic message with the complete code;
    // absence is not itself an error.
    std::optional<std::string> dialog_message(uint32_t code) const;
    std::optional<std::string> hms_message(uint32_t attr, uint32_t code) const;

    // True when neither the dialog nor the HMS section has an entry.
    bool empty() const;

    const std::string&    locale() const { return m_locale; }
    const CatalogSource&  source() const { return m_source; }

private:
    std::string                                  m_locale;
    CatalogSource                                m_source;
    std::unordered_map<std::string, std::string> m_dialog_messages;
    std::unordered_map<std::string, std::string> m_hms_messages;
};

} // namespace Slic3r::OPCP
