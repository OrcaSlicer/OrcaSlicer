#include "SelectionClipboardCodec.hpp"

#include "Config.hpp"
#include "PrintConfig.hpp"
#include "SelectionClipboard.hpp"
#include "Slicing.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace Slic3r {
namespace {

constexpr std::string_view signature = "ORCASLC\x01";
constexpr uint32_t max_string = 16U * 1024U * 1024U;
constexpr uint32_t max_keys = 4096;
constexpr uint32_t max_ranges = 65536;
constexpr size_t max_bytes = 256U * 1024U * 1024U;

enum class Kind : uint8_t { Settings = 1, HeightRanges = 2 };

class InvalidClipboard : public std::runtime_error {
public:
    InvalidClipboard() : std::runtime_error("Invalid selection clipboard data") {}
};

class Writer
{
public:
    void byte(uint8_t value)
    {
        if (bytes.size() == max_bytes)
            throw InvalidClipboard();
        bytes.push_back(static_cast<char>(value));
    }

    template<class UInt> void integer(UInt value)
    {
        for (size_t i = 0; i < sizeof(UInt); ++i)
            byte(static_cast<uint8_t>(value >> (8 * i)));
    }

    void number(double value)
    {
        static_assert(sizeof(double) == sizeof(uint64_t) && std::numeric_limits<double>::is_iec559);
        uint64_t bits;
        if (!std::isfinite(value))
            throw InvalidClipboard();
        std::memcpy(&bits, &value, sizeof(bits));
        integer(bits);
    }

    void string(std::string_view value)
    {
        if (value.size() > max_string || value.size() + sizeof(uint32_t) > max_bytes - bytes.size())
            throw InvalidClipboard();
        integer(static_cast<uint32_t>(value.size()));
        bytes.append(value);
    }

    void count(size_t size, uint32_t max)
    {
        if (size > max)
            throw InvalidClipboard();
        integer(static_cast<uint32_t>(size));
    }

    std::string bytes{signature};
};

class Reader
{
public:
    explicit Reader(std::string_view data) : m_data(data) {}

    uint8_t byte()
    {
        if (m_data.empty())
            throw InvalidClipboard();
        const auto value = static_cast<uint8_t>(m_data.front());
        m_data.remove_prefix(1);
        return value;
    }

    template<class UInt> UInt integer()
    {
        UInt value = 0;
        for (size_t i = 0; i < sizeof(UInt); ++i)
            value |= static_cast<UInt>(byte()) << (8 * i);
        return value;
    }

    double number()
    {
        const auto bits = integer<uint64_t>();
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        if (!std::isfinite(value))
            throw InvalidClipboard();
        return value;
    }

    uint32_t count(uint32_t max, size_t item_minimum)
    {
        const auto n = integer<uint32_t>();
        if (n > max || n > m_data.size() / item_minimum)
            throw InvalidClipboard();
        return n;
    }

    std::string string()
    {
        const auto size = count(max_string, 1);
        std::string value(m_data.substr(0, size));
        m_data.remove_prefix(size);
        return value;
    }

    bool empty() const { return m_data.empty(); }

private:
    std::string_view m_data;
};

void write_config(Writer& out, const DynamicPrintConfig& config)
{
    const auto keys = config.keys();
    out.count(keys.size(), max_keys);
    for (const auto& key : keys) {
        out.string(key);
        out.string(config.option(key)->serialize());
    }
}

DynamicPrintConfig read_config(Reader& in)
{
    DynamicPrintConfig config;
    const uint32_t count = in.count(max_keys, 2 * sizeof(uint32_t));
    for (uint32_t i = 0; i < count; ++i) {
        const std::string key = in.string();
        const std::string value = in.string();
        if (config.has(key))
            throw InvalidClipboard();
        ConfigOption* option = config.option(key, true);
        if (option == nullptr || !option->deserialize(value))
            throw InvalidClipboard();
    }
    return config;
}

void write_ranges(Writer& out, const t_layer_config_ranges& ranges)
{
    out.count(ranges.size(), max_ranges);
    for (const auto& [range, config] : ranges) {
        if (range.first < 0 || range.second <= range.first)
            throw InvalidClipboard();
        out.number(range.first);
        out.number(range.second);
        write_config(out, config.get());
    }
}

ClipboardHeightRanges read_ranges(Reader& in)
{
    ClipboardHeightRanges ranges;
    const uint32_t count = in.count(max_ranges, 2 * sizeof(uint64_t) + sizeof(uint32_t));
    for (uint32_t i = 0; i < count; ++i) {
        const auto first = in.number();
        const auto last = in.number();
        if (first < 0 || last <= first)
            throw InvalidClipboard();
        auto config = read_config(in);
        auto [it, inserted] = ranges.ranges.try_emplace({first, last});
        if (!inserted)
            throw InvalidClipboard();
        it->second.assign_config(std::move(config));
    }
    return ranges;
}

} // namespace

std::optional<std::string> encode_selection_clipboard(const SelectionClipboard& selection)
{
    try {
        Writer out;
        if (const auto* settings = std::get_if<ClipboardProcessSettings>(&selection)) {
            out.byte(static_cast<uint8_t>(Kind::Settings));
            out.byte(static_cast<uint8_t>(settings->source));
            write_config(out, settings->config);
        } else if (const auto* ranges = std::get_if<ClipboardHeightRanges>(&selection)) {
            out.byte(static_cast<uint8_t>(Kind::HeightRanges));
            write_ranges(out, ranges->ranges);
        } else {
            return std::nullopt;
        }
        return std::move(out.bytes);
    } catch (const InvalidClipboard&) {
        return std::nullopt;
    }
}

std::optional<SelectionClipboard> decode_selection_clipboard(std::string_view bytes)
{
    if (bytes.size() < signature.size() || bytes.size() > max_bytes || bytes.substr(0, signature.size()) != signature)
        return std::nullopt;
    try {
        Reader in(bytes.substr(signature.size()));
        SelectionClipboard result;
        switch (static_cast<Kind>(in.byte())) {
        case Kind::Settings: {
            const auto source = in.byte();
            if (source > static_cast<uint8_t>(ClipboardProcessSettings::Level::HeightRange))
                return std::nullopt;
            result = ClipboardProcessSettings{static_cast<ClipboardProcessSettings::Level>(source), read_config(in)};
            break;
        }
        case Kind::HeightRanges:
            result = read_ranges(in);
            break;
        default:
            return std::nullopt;
        }
        return in.empty() ? std::optional<SelectionClipboard>(std::move(result)) : std::nullopt;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace Slic3r
