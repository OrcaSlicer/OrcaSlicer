#include "DevConsole.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {
// The last millisecond of the year 9999, the latest a date can show.
constexpr std::int64_t LATEST_TIME = 253402300799999;

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::string string_field(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// An entry is plain text: of the control characters only its line breaks and tabs mean anything.
std::string plain_text(std::string text)
{
    std::replace_if(text.begin(), text.end(), [](unsigned char c) { return (c < 0x20 && c != '\n' && c != '\t') || c == 0x7F; }, ' ');
    return text;
}

std::int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// One item of a report's `console` list, or nothing when it has no usable time or text.
std::optional<DevConsoleEntry> read_entry(const nlohmann::json& item)
{
    if (!item.is_object())
        return std::nullopt;
    const auto time_it = item.find("t");
    const auto text_it = item.find("txt");
    if (time_it == item.end() || !time_it->is_number_integer() || text_it == item.end() || !text_it->is_string())
        return std::nullopt;

    DevConsoleEntry entry;
    entry.time = time_it->get<std::int64_t>();
    if (entry.time < 0 || entry.time > LATEST_TIME)
        return std::nullopt;
    entry.text              = plain_text(text_it->get<std::string>());
    const std::string level = string_field(item, "lvl");
    entry.level = level == "error" ? DevConsoleEntry::Level::Error : level == "warning" ? DevConsoleEntry::Level::Warning : DevConsoleEntry::Level::Info;
    const std::string source = string_field(item, "src");
    entry.origin             = source == "client"  ? DevConsoleEntry::Origin::Client :
                               source == "service" ? DevConsoleEntry::Origin::Service :
                                                     DevConsoleEntry::Origin::Firmware;
    return entry;
}

// Whether a line starts with B:, C:, T: or T<number>: and has the temperature right after it.
bool is_temperature_line(std::string_view line)
{
    if (line.empty())
        return false;
    std::size_t at = 1;
    if (line[0] == 'T')
        while (at < line.size() && is_digit(line[at]))
            ++at;
    else if (line[0] != 'B' && line[0] != 'C')
        return false;
    if (at >= line.size() || line[at] != ':')
        return false;
    ++at;
    if (at < line.size() && line[at] == '-')
        ++at;
    return at < line.size() && is_digit(line[at]);
}
} // namespace

bool DevConsoleEntry::is_temperature_report() const
{
    if (is_command() || level != Level::Info)
        return false;
    // An answer that only starts with a temperature is no report.
    std::string_view rest = text;
    for (;;) {
        const std::size_t end = rest.find('\n');
        if (!is_temperature_line(rest.substr(0, end)))
            return false;
        if (end == std::string_view::npos)
            return true;
        rest.remove_prefix(end + 1);
    }
}

std::size_t DevConsoleEntry::line_count() const { return 1 + std::count(text.begin(), text.end(), '\n'); }

bool DevConsoleEntry::operator==(const DevConsoleEntry& other) const
{
    return time == other.time && origin == other.origin && level == other.level && text == other.text;
}

void DevConsole::read_report(const nlohmann::json& console, bool full_snapshot)
{
    if (!console.is_array())
        return;
    std::vector<DevConsoleEntry> list;
    for (const nlohmann::json& item : console)
        if (std::optional<DevConsoleEntry> entry = read_entry(item))
            list.push_back(std::move(*entry));

    // A full snapshot has the latest entries in their order, so those after the newest one that the log has are new.
    auto entry = list.begin();
    if (full_snapshot)
        entry = std::find_if(list.rbegin(), list.rend(), [this](const DevConsoleEntry& listed) {
                    return std::find(m_entries.rbegin(), m_entries.rend(), listed) != m_entries.rend();
                }).base();

    for (; entry != list.end(); ++entry) {
        // A command sent from here is in the log already. Of equal ones the latest is taken: one that was lost on its
        // way is never listed, and would take the time of the next.
        const auto sent = std::find_if(m_entries.rbegin(), m_entries.rend(), [&entry](const DevConsoleEntry& own) {
            return entry->is_command() && own.request && own.text == entry->text;
        });
        if (sent != m_entries.rend())
            *sent = std::move(*entry);
        else
            append(std::move(*entry));
    }
}

void DevConsole::clear()
{
    m_visible_from = m_total;
}

void DevConsole::add_sent(int request, std::string text)
{
    append({DevConsoleEntry::Origin::Sent, DevConsoleEntry::Level::Info, now_ms(), plain_text(std::move(text)), request});
}

void DevConsole::add_failure(int request, std::string text)
{
    for (DevConsoleEntry& entry : m_entries)
        if (entry.request == request)
            entry.request.reset();
    append({DevConsoleEntry::Origin::Notice, DevConsoleEntry::Level::Error, now_ms(), std::move(text)});
}

void DevConsole::append(DevConsoleEntry entry)
{
    m_lines += entry.line_count();
    m_entries.push_back(std::move(entry));
    ++m_total;
    while (m_lines - m_entries.front().line_count() >= MAX_LINES) {
        m_lines -= m_entries.front().line_count();
        m_entries.pop_front();
    }
}

} // namespace Slic3r
