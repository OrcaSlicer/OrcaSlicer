#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>

namespace Slic3r {

// One entry of an OPCP printer's console: what was printed or sent in one go, one line or several.
struct DevConsoleEntry
{
    enum class Origin {
        Firmware, // printed by the printer's firmware
        Service,  // printed by the printer's own service
        Client,   // a command the printer's console lists, sent by this app or another client
        Sent,     // a command this app sent and the printer has not listed
        Notice,   // this app's word on a command it sent: a refusal, or that it did not go out
    };
    enum class Level { Info, Warning, Error };

    Origin       origin = Origin::Firmware;
    Level        level  = Level::Info;
    std::int64_t time   = 0; // UTC milliseconds: the printer's clock for a listed entry, this computer's for the others
    std::string  text;       // with "\n" between its lines
    // The request that sent a Sent entry, for as long as the printer may still list it.
    std::optional<int> request = std::nullopt;

    bool        is_command() const { return origin == Origin::Client || origin == Origin::Sent; }
    std::size_t line_count() const;
    // Whether the printer printed this entry to report temperatures and nothing else, as it does every
    // second while it heats and in answer to M105: "B:24.5 /0.0 T0:25.4 /0.0".
    bool is_temperature_report() const;

    // Whether both are the same entry of the printer's list. An entry has no id there.
    bool operator==(const DevConsoleEntry& other) const;
};

// The console of an OPCP printer (OPCP 04, Console output): what its firmware and service print and the commands
// its clients send. Entries are only ever added at the end. A command this app sends stands in it at once and
// becomes the printer's entry, in the same place, when the printer lists it; a printer need not.
class DevConsole
{
public:
    // The log keeps the latest entries that make up this many lines, each of them whole.
    static constexpr std::size_t MAX_LINES = 2000;

    // Takes the `console` list of a status report, the oldest entry first. All of a diff's entries are new; a full
    // snapshot also repeats some that the log has. What is no console entry is left out.
    void read_report(const nlohmann::json& console, bool full_snapshot);

    // Hides the entries added so far from views without dropping them, so a repeated full snapshot still
    // matches them and later entries show. It does not touch the printer's console.
    void clear();
    // The number of the first entry that views show.
    std::size_t visible_from() const { return m_visible_from; }

    // Adds the script that `request` sends to the printer, without a line break at its end.
    void add_sent(int request, std::string text);
    // Adds why the script of `request` did not reach the firmware, so the printer will not list it.
    void add_failure(int request, std::string text);

    const std::deque<DevConsoleEntry>& entries() const { return m_entries; }

    // How many entries were ever added, the dropped ones included, so a view can tell which it has yet to show.
    std::size_t total() const { return m_total; }

private:
    void append(DevConsoleEntry entry);

    std::deque<DevConsoleEntry> m_entries;
    std::size_t                 m_lines = 0; // of m_entries
    std::size_t                 m_total = 0;
    std::size_t                 m_visible_from = 0;
};

} // namespace Slic3r
