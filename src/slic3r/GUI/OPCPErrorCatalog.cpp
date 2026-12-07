#include "OPCPErrorCatalog.hpp"

#include "libslic3r/Utils.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace Slic3r::OPCP {
namespace {

constexpr std::size_t DIALOG_KEY_WIDTH = 8;
constexpr std::size_t HMS_KEY_WIDTH    = 16;

bool is_upper_hex(std::string_view text)
{
    if (text.empty())
        return false;
    for (const char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')))
            return false;
    }
    return true;
}

bool is_key(std::string_view key, std::size_t width)
{
    return key.size() == width && is_upper_hex(key);
}

void set_error(std::string* error, std::string message)
{
    if (error != nullptr)
        *error = std::move(message);
}

bool read_string(const nlohmann::json& object, const char* name, std::string& value, std::string& reason)
{
    const auto it = object.find(name);
    if (it == object.end() || !it->is_string()) {
        reason = std::string("\"") + name + "\" must be a string";
        return false;
    }
    value = it->get<std::string>();
    if (value.empty()) {
        reason = std::string("\"") + name + "\" must not be empty";
        return false;
    }
    return true;
}

bool read_optional_string(const nlohmann::json& object, const char* name, std::string& value, std::string& reason)
{
    const auto it = object.find(name);
    if (it == object.end())
        return true;
    if (!it->is_string()) {
        reason = std::string("\"") + name + "\" must be a string";
        return false;
    }
    value = it->get<std::string>();
    return true;
}

bool parse_entries(const nlohmann::json& document, const char* section, std::size_t key_width, bool hms,
                   std::unordered_map<std::string, std::string>& entries, std::string& reason)
{
    const auto section_it = document.find(section);
    if (section_it == document.end() || !section_it->is_array()) {
        reason = std::string("catalogue: \"") + section + "\" must be an array";
        return false;
    }

    const auto& array = *section_it;
    for (std::size_t i = 0; i < array.size(); ++i) {
        const auto& item = array[i];
        const auto  where = std::string(section) + "[" + std::to_string(i) + "]";
        if (!item.is_object()) {
            reason = "catalogue: " + where + " must be an object";
            return false;
        }

        std::string key;
        std::string message;
        if (!read_string(item, "key", key, reason) || !read_string(item, "message", message, reason)) {
            reason = "catalogue: " + where + ": " + reason;
            return false;
        }

        if (!is_key(key, key_width)) {
            reason = "catalogue: " + where + " has an invalid key \"" + key + "\": expected " + std::to_string(key_width) +
                     " uppercase hexadecimal digits";
            return false;
        }
        if (!hms && key == "00000000") {
            reason = "catalogue: " + where + " uses 00000000, which means no error";
            return false;
        }
        if (hms && key.compare(6, 2, "00") != 0) {
            reason = "catalogue: " + where + " has a nonzero reserved byte in key \"" + key + "\"";
            return false;
        }

        if (!entries.emplace(key, message).second) {
            reason = "catalogue: " + where + " duplicates key \"" + key + "\"";
            return false;
        }
    }
    return true;
}

} // namespace

std::string dialog_code_key(uint32_t code)
{
    char buffer[DIALOG_KEY_WIDTH + 1];
    std::snprintf(buffer, sizeof(buffer), "%08X", static_cast<unsigned>(code));
    return std::string(buffer);
}

std::string hms_code_key(uint32_t attr, uint32_t code)
{
    char buffer[HMS_KEY_WIDTH + 1];
    std::snprintf(buffer, sizeof(buffer), "%08X%08X", static_cast<unsigned>(attr), static_cast<unsigned>(code));
    return std::string(buffer);
}

std::optional<ErrorCatalog> ErrorCatalog::parse(const nlohmann::json& document, std::string* error)
{
    if (error != nullptr)
        error->clear();

    try {
        if (!document.is_object()) {
            set_error(error, "catalogue: the document must be an object");
            return std::nullopt;
        }

        const auto version_it = document.find("schema_version");
        if (version_it == document.end() || !version_it->is_number_integer()) {
            set_error(error, "catalogue: \"schema_version\" must be an integer");
            return std::nullopt;
        }
        if (version_it->get<int>() != SCHEMA_VERSION) {
            set_error(error, "catalogue: unsupported schema_version " + version_it->dump());
            return std::nullopt;
        }

        ErrorCatalog catalog;
        std::string reason;

        if (!read_string(document, "locale", catalog.m_locale, reason)) {
            set_error(error, "catalogue: " + reason);
            return std::nullopt;
        }

        const auto source_it = document.find("source");
        if (source_it == document.end() || !source_it->is_object()) {
            set_error(error, "catalogue: \"source\" must be an object");
            return std::nullopt;
        }
        if (!read_string(*source_it, "revision", catalog.m_source.revision, reason) ||
            !read_optional_string(*source_it, "repository", catalog.m_source.repository, reason) ||
            !read_optional_string(*source_it, "chapter", catalog.m_source.chapter, reason)) {
            set_error(error, "catalogue: " + reason);
            return std::nullopt;
        }

        if (!parse_entries(document, "dialog", DIALOG_KEY_WIDTH, false, catalog.m_dialog_messages, reason) ||
            !parse_entries(document, "hms", HMS_KEY_WIDTH, true, catalog.m_hms_messages, reason)) {
            set_error(error, reason);
            return std::nullopt;
        }

        return catalog;
    } catch (const std::exception& exception) {
        set_error(error, std::string("catalogue: ") + exception.what());
        return std::nullopt;
    }
}

std::optional<ErrorCatalog> ErrorCatalog::load(const std::string& path, std::string* error)
{
    std::ifstream stream(path);
    if (!stream) {
        set_error(error, "catalogue: cannot open \"" + path + "\"");
        return std::nullopt;
    }

    const nlohmann::json document = nlohmann::json::parse(stream, nullptr, false);
    if (document.is_discarded()) {
        set_error(error, "catalogue: invalid JSON in \"" + path + "\"");
        return std::nullopt;
    }

    return parse(document, error);
}

std::optional<ErrorCatalog> ErrorCatalog::load_bundled(std::string* error)
{
    return load(bundled_path(), error);
}

std::string ErrorCatalog::bundled_path()
{
    return Slic3r::resources_dir() + "/opcp/opcp_errors_en.json";
}

std::optional<std::string> ErrorCatalog::dialog_message(uint32_t code) const
{
    const auto it = m_dialog_messages.find(dialog_code_key(code));
    if (it == m_dialog_messages.end())
        return std::nullopt;
    return it->second;
}

std::optional<std::string> ErrorCatalog::hms_message(uint32_t attr, uint32_t code) const
{
    const auto it = m_hms_messages.find(hms_code_key(attr, code));
    if (it == m_hms_messages.end())
        return std::nullopt;
    return it->second;
}

bool ErrorCatalog::empty() const
{
    return m_dialog_messages.empty() && m_hms_messages.empty();
}

} // namespace Slic3r::OPCP
