#pragma once

#include "SelectionClipboard.hpp"
#include "SelectionClipboardFilaments.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Slic3r {

class ClipboardBackend;
class PresetBundle;

enum class SelectionClipboardKind { Objects, Parts, ObjectSettings, PartSettings, RangeSettings, HeightRanges };

struct SelectionClipboardOffer
{
    SelectionClipboardKind kind;
    std::string id;
    std::string build_commit;

    bool matches_build(std::string_view current) const
    {
        return !build_commit.empty() && build_commit != "0000000" && build_commit == current;
    }

    bool operator==(const SelectionClipboardOffer& other) const { return kind == other.kind && id == other.id && build_commit == other.build_commit; }
};

struct SelectionClipboardSnapshot
{
    SelectionClipboard selection;
    std::vector<ClipboardFilament> filaments;
};

struct SelectionClipboardEntry
{
    SelectionClipboardOffer offer;
    std::shared_ptr<const SelectionClipboardSnapshot> snapshot;
};

std::string encode_clipboard_filaments(const std::vector<ClipboardFilament>& filaments);
std::optional<std::vector<ClipboardFilament>> decode_clipboard_filaments(std::string_view bytes);
std::vector<ClipboardFilament> clipboard_project_filaments(const PresetBundle& bundle);

std::optional<SelectionClipboardEntry> make_selection_snapshot(SelectionClipboard selection, const PresetBundle& bundle, std::string_view build_commit);
std::string encode_selection_offer(const SelectionClipboardOffer& offer);
std::optional<SelectionClipboardOffer> decode_selection_offer(std::string_view text);
std::optional<std::string> encode_selection_payload(const SelectionClipboardOffer& offer, const SelectionClipboardSnapshot& snapshot);
std::shared_ptr<const SelectionClipboardSnapshot> decode_selection_payload(const SelectionClipboardOffer& offer, std::string_view payload);

std::optional<SelectionClipboardEntry> publish_selection_clipboard(ClipboardBackend& backend, SelectionClipboard selection,
                                                                    const PresetBundle& bundle, std::string_view build_commit);
std::optional<SelectionClipboardOffer> read_selection_clipboard_offer(ClipboardBackend& backend);
std::shared_ptr<const SelectionClipboardSnapshot> read_selection_clipboard(ClipboardBackend& backend, const SelectionClipboardOffer& offer,
                                                                          std::string_view build_commit);

inline constexpr char table_clipboard_tag[] = "ORCA_TABLE_CELL_1";
inline constexpr std::size_t table_cell_limit = 64U * 1024U;

// Decoded fields refer to the supplied payload bytes.
struct TableClipboardCell
{
    std::string_view key;
    std::string_view filaments;
    std::string_view value;
};

std::optional<std::string> encode_table_clipboard_cell(const TableClipboardCell& cell);
std::optional<TableClipboardCell> decode_table_clipboard_cell(std::string_view data);

} // namespace Slic3r
