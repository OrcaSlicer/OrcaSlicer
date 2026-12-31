#ifndef slic3r_OrcaCloudPrintError_hpp_
#define slic3r_OrcaCloudPrintError_hpp_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Slic3r {

// A refused Orca Cloud print job travels through OnUpdateStatusFn's
// PrintingStageERROR callback. Vendors also use that stage with their own signed
// codes, so the Cloud marks its callback payload and keeps the callback's numeric
// `code` at zero. The full unsigned OPCP value lives in the marked text, which avoids
// any implementation-defined conversion from uint32_t to int.
//
// Format, emitted by encode() and accepted only in exactly this shape:
//     orca-cloud-opcp:v1:code=<8 uppercase hex>;status=<1-3 decimal digits>[;name=<is_name()>]
// `name` is the Cloud's code word, such as PRINT_JOB_REPLACED. A payload with neither an error code
// nor an HTTP status is not a refusal.
namespace OrcaCloudPrintError {

inline constexpr const char* MARKER = "orca-cloud-opcp:v1:";

struct Payload
{
    uint32_t    code        = 0;
    unsigned    http_status = 0;
    std::string name;
};

// Whether `text` has the form of the Cloud's code words: 1 to 64 upper-case letters, digits and
// underscores.
inline bool is_name(std::string_view text)
{
    if (text.empty() || text.size() > 64)
        return false;
    for (const char c : text)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    return true;
}

inline std::string encode(uint32_t code, unsigned http_status, const std::string& name = {})
{
    char code_text[9];
    std::snprintf(code_text, sizeof(code_text), "%08X", static_cast<unsigned>(code));
    return std::string(MARKER) + "code=" + code_text + ";status=" + std::to_string(http_status) +
           (is_name(name) ? ";name=" + name : std::string());
}

// Strictly parses a marked payload. Anything that is not exactly the emitted format,
// including another agent's error text, yields nullopt.
inline std::optional<Payload> parse(std::string_view info)
{
    constexpr std::string_view marker = MARKER;
    if (info.size() < marker.size() || info.substr(0, marker.size()) != marker)
        return std::nullopt;
    info.remove_prefix(marker.size());

    constexpr std::string_view code_key = "code=";
    if (info.size() < code_key.size() || info.substr(0, code_key.size()) != code_key)
        return std::nullopt;
    info.remove_prefix(code_key.size());

    if (info.size() < 8)
        return std::nullopt;
    uint32_t code = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        const char c = info[i];
        uint32_t   digit = 0;
        if (c >= '0' && c <= '9')
            digit = static_cast<uint32_t>(c - '0');
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<uint32_t>(c - 'A' + 10);
        else
            return std::nullopt;
        code = (code << 4) | digit;
    }
    info.remove_prefix(8);

    constexpr std::string_view status_key = ";status=";
    if (info.size() < status_key.size() || info.substr(0, status_key.size()) != status_key)
        return std::nullopt;
    info.remove_prefix(status_key.size());

    std::string                name;
    constexpr std::string_view name_key = ";name=";
    if (const auto name_at = info.find(name_key); name_at != std::string_view::npos) {
        if (!is_name(info.substr(name_at + name_key.size())))
            return std::nullopt;
        name = std::string(info.substr(name_at + name_key.size()));
        info = info.substr(0, name_at);
    }

    if (info.empty() || info.size() > 3)
        return std::nullopt;
    if (info.size() > 1 && info.front() == '0')
        return std::nullopt; // canonical decimal, as encode() emits
    unsigned http_status = 0;
    for (const char c : info) {
        if (c < '0' || c > '9')
            return std::nullopt;
        http_status = http_status * 10 + static_cast<unsigned>(c - '0');
    }
    if (http_status > 999)
        return std::nullopt;

    if (code == 0 && http_status == 0)
        return std::nullopt;
    return Payload{code, http_status, std::move(name)};
}

} // namespace OrcaCloudPrintError

} // namespace Slic3r

#endif // slic3r_OrcaCloudPrintError_hpp_
