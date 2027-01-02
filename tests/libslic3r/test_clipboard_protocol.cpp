#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/Clipboard/Core/ClipboardProtocol.hpp"
#include "slic3r/GUI/Clipboard/Core/ClipboardSession.hpp"
#include "slic3r/GUI/Clipboard/Core/ClipboardTransfer.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboard.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboardFilaments.hpp"
#include "slic3r/GUI/Clipboard/Platform/SelectionClipboardTransportInternal.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

using namespace Slic3r;
using namespace std::string_view_literals;

namespace {

constexpr auto build = "abcdef1234"sv;
constexpr auto id = "01234567-89ab-4cde-8123-456789abcdef"sv;
constexpr auto catalog = R"([["Generic PLA","PLA","#00FF00",false,[],"",false,"","",false]])"sv;

SelectionClipboardOffer settings_offer(std::string_view uuid = id)
{
    return {SelectionClipboardKind::ObjectSettings, std::string(uuid), std::string(build)};
}

std::string fixture_payload()
{
    auto result = std::string(id);
    result += catalog;
    result += '\n';
    ClipboardProcessSettings settings{ClipboardProcessSettings::Level::Object, {}};
    settings.config.set_key_value("wall_loops", new ConfigOptionInt(7));
    result += encode_selection_clipboard(settings).value();
    return result;
}

class MemoryClipboard final : public ClipboardBackend
{
public:
    bool publish(std::string metadata, CachedClipboardPayload writer) override
    {
        ++publications;
        if (reject_publish)
            return false;
        current_metadata = std::move(metadata);
        current_writer = std::move(writer);
        return true;
    }

    std::optional<std::string> read_metadata() override { return current_metadata; }

    std::optional<std::string> read_payload() override
    {
        ++payload_reads;
        const auto bytes = current_writer ? current_writer() : nullptr;
        return bytes ? std::optional<std::string>(*bytes) : std::nullopt;
    }

    bool reject_publish = false;
    int publications = 0;
    int payload_reads = 0;
    std::optional<std::string> current_metadata;
    CachedClipboardPayload current_writer;
};

} // namespace

TEST_CASE("Selection clipboard uses v1 metadata and a v1 selection payload", "[ClipboardProtocol]")
{
    const auto offer = settings_offer();
    const auto metadata = "ORCA_SELECTION_12" + offer.id + ":" + offer.build_commit;
    CHECK(encode_selection_offer(offer) == metadata);
    CHECK(decode_selection_offer(metadata) == offer);
    const auto legacy = decode_selection_offer("ORCA_SELECTION_12" + offer.id);
    REQUIRE(legacy);
    CHECK_FALSE(legacy->matches_build(build));
    CHECK_FALSE(settings_offer().matches_build("123abcd"));
    CHECK_FALSE(decode_selection_offer(metadata + "x"));
    CHECK_FALSE(decode_selection_offer("ORCA_SELECTION_16" + offer.id));

    const auto payload = fixture_payload();
    CHECK(payload.substr(id.size() + catalog.size() + 1, 8) == "ORCASLC\x01"sv);
    const auto snapshot = decode_selection_payload(offer, payload);
    REQUIRE(snapshot);
    const auto& settings = std::get<ClipboardProcessSettings>(snapshot->selection);
    CHECK(settings.source == ClipboardProcessSettings::Level::Object);
    CHECK(settings.config.opt_int("wall_loops") == 7);
    REQUIRE(snapshot->filaments.size() == 1);
    CHECK(snapshot->filaments[0].preset == "Generic PLA");
    CHECK(snapshot->filaments[0].type == "PLA");
    CHECK(snapshot->filaments[0].colour == "#00FF00");
    CHECK(encode_clipboard_filaments(snapshot->filaments) == catalog);
    CHECK(encode_selection_payload(offer, *snapshot) == payload);
    CHECK_FALSE(decode_selection_payload(settings_offer("11234567-89ab-4cde-8123-456789abcdef"), payload));
    CHECK_FALSE(decode_selection_payload({SelectionClipboardKind::PartSettings, offer.id, offer.build_commit}, payload));
    CHECK_FALSE(decode_selection_payload(offer, payload + "x"));
}

TEST_CASE("Core generates unique offer IDs and captures the source filament catalog", "[ClipboardProtocol]")
{
    PresetBundle bundle;
    ClipboardProcessSettings settings{ClipboardProcessSettings::Level::Object, {}};
    CHECK_FALSE(make_selection_snapshot({}, bundle, build));
    const auto entry = make_selection_snapshot(settings, bundle, build);
    const auto second = make_selection_snapshot(settings, bundle, build);
    REQUIRE(entry);
    REQUIRE(second);
    REQUIRE(entry->snapshot);
    CHECK(entry->offer.id.size() == id.size());
    CHECK(entry->offer.id != second->offer.id);
    CHECK(entry->offer.kind == SelectionClipboardKind::ObjectSettings);
    CHECK(entry->snapshot->filaments == clipboard_project_filaments(bundle));
    CHECK(decode_selection_offer(encode_selection_offer(entry->offer)) == entry->offer);
}

TEST_CASE("Table clipboard cells retain their column and two delimiters", "[ClipboardProtocol]")
{
    CHECK(table_clipboard_tag == "ORCA_TABLE_CELL_1"sv);
    CHECK(encode_table_clipboard_cell({"wall_loops", "", "8"}) == "wall_loops\n\n8");
    const auto cell = decode_table_clipboard_cell("name\n\nLine one\nLine two");
    REQUIRE(cell);
    CHECK(cell->key == "name");
    CHECK(cell->filaments.empty());
    CHECK(cell->value == "Line one\nLine two");
    const auto filament_cell = decode_table_clipboard_cell("extruder\n[]\n1");
    REQUIRE(filament_cell);
    CHECK(filament_cell->filaments == "[]");
    CHECK(filament_cell->value == "1");
    CHECK_FALSE(decode_table_clipboard_cell("wall_loops\n8"));
    const std::string too_long(table_cell_limit, 'x');
    CHECK_FALSE(encode_table_clipboard_cell({"name", "", too_long}));
    CHECK_FALSE(decode_table_clipboard_cell("name\n\n" + too_long));
}

TEST_CASE("Native clipboard format names are preserved independently of the build platform", "[ClipboardProtocol]")
{
    constexpr auto mime = GUI::clipboard_format_names(GUI::ClipboardFormatFamily::Mime);
    constexpr auto mac = GUI::clipboard_format_names(GUI::ClipboardFormatFamily::Pasteboard);
    CHECK(mime.metadata == "application/x-orcaslicer-selection-metadata"sv);
    CHECK(mime.payload == "application/x-orcaslicer-selection-payload"sv);
    CHECK(mac.metadata == "com.orcaslicer.selection-metadata"sv);
    CHECK(mac.payload == "com.orcaslicer.selection-payload"sv);
}

TEST_CASE("Clipboard session distinguishes published and received snapshots", "[ClipboardProtocol]")
{
    ClipboardSession session;
    const auto offer = settings_offer();
    const auto other = settings_offer("11234567-89ab-4cde-8123-456789abcdef");
    const auto snapshot = decode_selection_payload(offer, fixture_payload());
    REQUIRE(snapshot);
    session.set_received({offer, snapshot});
    session.observe(offer);
    CHECK(session.find_received(offer) == snapshot);
    CHECK_FALSE(session.find_published(offer));

    session.observe(std::nullopt);
    CHECK_FALSE(session.find_received(offer));
    session.set_received({offer, snapshot});
    session.set_published({other, snapshot});
    CHECK_FALSE(session.find_received(offer));
    CHECK(session.find_published(other) == snapshot);
    CHECK_FALSE(session.find_published({SelectionClipboardKind::Parts, other.id, other.build_commit}));
    session.observe(std::nullopt);
    CHECK(session.find_published(other) == snapshot);
}

TEST_CASE("Native requests reuse the same deferred clipboard bytes", "[ClipboardProtocol]")
{
    int calls = 0;
    auto payload = cache_clipboard_payload([&]() -> std::optional<std::string> { ++calls; return "bytes"; });
    CHECK(calls == 0);
    const auto data = payload();
    REQUIRE(data);
    CHECK(*data == "bytes");
    CHECK(payload() == data);
    CHECK(calls == 1);

    auto bad = cache_clipboard_payload([&]() -> std::optional<std::string> {
        ++calls;
        throw std::runtime_error("generation failed");
    });
    CHECK_FALSE(bad());
    CHECK_FALSE(bad());
    CHECK(calls == 2);
}

TEST_CASE("Core publishes and reads selection offers through a clipboard backend", "[ClipboardProtocol]")
{
    MemoryClipboard backend;
    PresetBundle bundle;
    ClipboardProcessSettings settings{ClipboardProcessSettings::Level::Object, {}};
    settings.config.set_key_value("wall_loops", new ConfigOptionInt(7));

    CHECK_FALSE(read_selection_clipboard_offer(backend));
    CHECK_FALSE(publish_selection_clipboard(backend, {}, bundle, build));
    CHECK(backend.publications == 0);

    const auto entry = publish_selection_clipboard(backend, settings, bundle, build);
    REQUIRE(entry);
    CHECK(backend.publications == 1);
    CHECK(backend.current_metadata == encode_selection_offer(entry->offer));
    const auto offer = read_selection_clipboard_offer(backend);
    REQUIRE(offer);
    CHECK(*offer == entry->offer);
    CHECK(backend.payload_reads == 0);

    CHECK_FALSE(read_selection_clipboard(backend, *offer, "123abcd"));
    CHECK(backend.payload_reads == 0);
    const auto received = read_selection_clipboard(backend, *offer, build);
    REQUIRE(received);
    CHECK(std::get<ClipboardProcessSettings>(received->selection).config.opt_int("wall_loops") == 7);
    CHECK(received->filaments == entry->snapshot->filaments);
    CHECK(backend.payload_reads == 1);
    CHECK(backend.current_writer() == backend.current_writer());

    backend.reject_publish = true;
    CHECK_FALSE(publish_selection_clipboard(backend, settings, bundle, build));
    CHECK(read_selection_clipboard_offer(backend) == *offer);
    backend.reject_publish = false;
    const auto replacement = publish_selection_clipboard(backend, settings, bundle, build);
    REQUIRE(replacement);
    CHECK_FALSE(read_selection_clipboard(backend, *offer, build));
    CHECK(read_selection_clipboard_offer(backend) == replacement->offer);
    CHECK(read_selection_clipboard(backend, replacement->offer, build));

    backend.current_writer = {};
    CHECK_FALSE(read_selection_clipboard(backend, replacement->offer, build));
    backend.current_metadata = "external text";
    CHECK_FALSE(read_selection_clipboard_offer(backend));
}

TEST_CASE("Core validates publication and presents a cached provider to the backend", "[ClipboardProtocol]")
{
    MemoryClipboard backend;
    int calls = 0;
    const auto producer = [&]() -> std::optional<std::string> { ++calls; return "wall_loops\n\n8"; };
    CHECK_FALSE(publish_clipboard_transfer(backend, "", producer));
    CHECK_FALSE(publish_clipboard_transfer(backend, std::string(clipboard_metadata_limit + 1, 'x'), producer));
    CHECK_FALSE(publish_clipboard_transfer(backend, table_clipboard_tag, {}));
    CHECK(backend.publications == 0);
    REQUIRE(publish_clipboard_transfer(backend, table_clipboard_tag, producer));
    CHECK(backend.read_metadata() == table_clipboard_tag);
    CHECK(calls == 0);
    CHECK(backend.read_payload() == "wall_loops\n\n8");
    CHECK(backend.read_payload() == "wall_loops\n\n8");
    CHECK(calls == 1);
}
