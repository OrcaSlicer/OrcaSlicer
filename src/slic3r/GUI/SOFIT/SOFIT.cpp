
#include "SOFIT.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include <wx/msgdlg.h>
#include <wx/defs.h>
#include <wx/event.h>
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Tab.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "libslic3r/PresetBundle.hpp"
#include <libslic3r/Config.hpp>
#include "libslic3r/Print.hpp"
#include <boost/log/trivial.hpp>

#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/GCode/GCodeProcessor.hpp"
#include <tuple>
#include <algorithm>
#include <set>
#include <vector>
#include <cmath>
#include <fstream>
#include <system_error>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <ios>
#include <map>
#include <string>
#include <utility>

namespace Slic3r::GUI::SOFIT {

bool confirm_preset_replacement(const std::string& printer, int slot,
                                const std::string& previous, const std::string& next,
                                wxWindow* parent)
{
    if (next.empty() || next == previous)
        return true;
    Inventory inventory;
    const auto key = slot_key(slot);
    if (!inventory.load()) {
        wxMessageBox(_L("Could not load filament inventory. No filament was changed."),
                     _L("Filament Inventory"), wxOK | wxICON_ERROR, parent);
        return false;
    }
    if (!inventory.get(printer, key).active())
        return true;
    if (wxMessageBox(_L("Changing this filament will permanently erase its inventory data. Continue?"),
                     _L("Change tracked filament"),
                     wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, parent) != wxYES)
        return false;
    if (!inventory.clear(printer, key)) {
        wxMessageBox(_L("Could not save filament inventory. No filament was changed."),
                     _L("Filament Inventory"), wxOK | wxICON_ERROR, parent);
        return false;
    }
    return true;
}


namespace {

namespace fs = boost::filesystem;
using json = nlohmann::json;
std::uint64_t inventory_revision = 0;
using ProjectionKey = std::tuple<std::string, std::string, int>;
struct Projection { std::uint64_t result_id; double remaining; };
std::map<ProjectionKey, Projection> committed_projections;
struct CombinedProjection {
    std::vector<std::uint64_t> result_ids;
    std::map<std::string, double> remaining;
};
std::map<std::string, CombinedProjection> combined_projections;

fs::path inventory_path()
{
    return fs::path(Slic3r::data_dir()) / "sofit" / "inventory_slots.json";
}

bool valid_grams(double grams)
{
    return std::isfinite(grams) && grams >= 0.0;
}

} // anonymous namespace

std::uint64_t revision() { return inventory_revision; }

bool committed_projection(const std::string& printer, const std::string& filament,
                          int plate_index, std::uint64_t result_id, double& remaining)
{
    const auto it = committed_projections.find({printer, filament, plate_index});
    if (it == committed_projections.end() || it->second.result_id != result_id)
        return false;
    remaining = it->second.remaining;
    return true;
}

InventoryRecord Inventory::get(
    const std::string& printer,
    const std::string& filament) const
{
    auto printer_it = m_records.find(printer);
    if (printer_it == m_records.end())
        return {};

    auto filament_it = printer_it->second.find(filament);
    if (filament_it == printer_it->second.end())
        return {};

    return filament_it->second;
}

bool Inventory::load()
{
    const fs::path path = inventory_path();

    if (!fs::exists(path)) {
        m_records.clear();
        return true;
    }

    try {
        std::ifstream input(path.string());
        if (!input)
            return false;

        json root;
        input >> root;

        if (!root.is_object() ||
            root.value("version", 0) != 1 ||
            !root.contains("printers") ||
            !root["printers"].is_object())
            return false;

        decltype(m_records) loaded;

        for (auto printer_it = root["printers"].begin();
             printer_it != root["printers"].end(); ++printer_it) {

            if (!printer_it.value().is_object())
                return false;

            for (auto filament_it = printer_it.value().begin();
                 filament_it != printer_it.value().end(); ++filament_it) {

                const json& record = filament_it.value();

                if (!record.is_object())
                    return false;

                double starting = record.at("starting").get<double>();
                double used = record.at("used").get<double>();

                if (!valid_grams(starting) || !valid_grams(used))
                    return false;

                loaded[printer_it.key()][filament_it.key()] =
                    {starting, used};
            }
        }

        m_records = std::move(loaded);
        return true;
    }
    catch (const std::exception&) {
        return false;
    }
}

bool Inventory::save() const
{
    const fs::path path = inventory_path();
    const fs::path temp = path.string() + ".tmp";

    try {
        fs::create_directories(path.parent_path());

        json root;
        root["version"] = 1;
        root["printers"] = json::object();

        for (const auto& [printer, filaments] : m_records) {
            for (const auto& [filament, record] : filaments) {
                root["printers"][printer][filament] = {
                    {"starting", record.starting},
                    {"used", record.used}
                };
            }
        }

        {
            std::ofstream output(temp.string(),
                                 std::ios::binary | std::ios::trunc);
            if (!output)
                return false;

            output << root.dump(2) << '\n';
            output.flush();

            if (!output.good())
                return false;

            output.close();
            if (output.fail())
                return false;
        }

        fs::rename(temp, path);
        ++inventory_revision;
        return true;
    }
    catch (const std::exception&) {
        return false;
    }
}

bool Inventory::set_starting(
    const std::string& printer,
    const std::string& filament,
    double grams)
{
    // Refresh the on-disk state before modifying it; other SOFIT views may have changed it.
    if (!load()) return false;

    if (printer.empty() || filament.empty() || !valid_grams(grams))
        return false;

    auto previous = m_records;

    // Every Starting commit begins a new spool.
    m_records[printer][filament] = {grams, 0.0};

    if (save())
        return true;

    m_records = std::move(previous);
    return false;
}

bool Inventory::set_used(
    const std::string& printer,
    const std::string& filament,
    double grams)
{
    // Refresh the on-disk state before modifying it; other SOFIT views may have changed it.
    if (!load()) return false;

    if (printer.empty() || filament.empty() || !valid_grams(grams))
        return false;

    auto previous = m_records;

    auto printer_it = m_records.find(printer);
    if (printer_it == m_records.end())
        return false;

    auto filament_it = printer_it->second.find(filament);
    if (filament_it == printer_it->second.end() ||
        !filament_it->second.active())
        return false;

    filament_it->second.used = grams;

    if (save())
        return true;

    m_records = std::move(previous);
    return false;
}

bool Inventory::deduct(
    const std::string& printer,
    const std::string& filament,
    double grams)
{
    // Refresh the on-disk state before modifying it; other SOFIT views may have changed it.
    if (!load()) return false;

    if (printer.empty() || filament.empty() || !valid_grams(grams))
        return false;

    auto previous = m_records;

    auto printer_it = m_records.find(printer);
    if (printer_it == m_records.end())
        return false;

    auto filament_it = printer_it->second.find(filament);
    if (filament_it == printer_it->second.end() ||
        !filament_it->second.active())
        return false;

    filament_it->second.used += grams;

    if (!std::isfinite(filament_it->second.used)) {
        m_records = std::move(previous);
        return false;
    }

    if (save())
        return true;

    m_records = std::move(previous);
    return false;
}

bool Inventory::deduct_slots(const std::string& printer,
                            const std::map<std::string, double>& grams,
                            std::map<std::string, double>& projections)
{
    projections.clear();
    if (printer.empty() || !load()) return false;
    auto previous = m_records;
    std::map<std::string, double> pending;
    for (const auto& [slot, weight] : grams) {
        if (slot.empty() || !valid_grams(weight)) {
            m_records = std::move(previous);
            return false;
        }
        const auto record = get(printer, slot);
        if (!record.active() || weight == 0.0) continue;
        const double used = record.used + weight;
        if (!std::isfinite(used)) {
            m_records = std::move(previous);
            return false;
        }
        m_records[printer][slot].used = used;
        pending[slot] = record.current() - weight;
    }
    if (pending.empty()) return true;
    if (!save()) {
        m_records = std::move(previous);
        return false;
    }
    projections = std::move(pending);
    return true;
}

bool Inventory::clear(
    const std::string& printer,
    const std::string& filament)
{
    // Refresh the on-disk state before modifying it; other SOFIT views may have changed it.
    if (!load()) return false;

    auto printer_it = m_records.find(printer);
    if (printer_it == m_records.end())
        return true;

    auto filament_it = printer_it->second.find(filament);
    if (filament_it == printer_it->second.end())
        return true;

    auto previous = m_records;

    printer_it->second.erase(filament_it);

    if (printer_it->second.empty())
        m_records.erase(printer_it);

    if (save())
        return true;

    m_records = std::move(previous);
    return false;
}

bool Inventory::remove_slot(const std::string& printer, int slot, int physical_count)
{
    if (printer.empty() || slot < 0 || slot >= physical_count || !load()) return false;
    auto it = m_records.find(printer);
    if (it != m_records.end()) {
        auto previous = m_records;
        auto& records = it->second;
        bool changed = records.erase(slot_key(slot)) != 0;
        for (int i = slot + 1; i < physical_count; ++i) {
            auto next = records.find(slot_key(i));
            if (next == records.end()) continue;
            const auto record = next->second;
            records.erase(next);
            records[slot_key(i - 1)] = record;
            changed = true;
        }
        if (records.empty()) m_records.erase(it);
        if (changed && !save()) {
            m_records = std::move(previous);
            return false;
        }
    }
    // Cached projections refer to the old slot numbering.
    for (auto pos = committed_projections.begin(); pos != committed_projections.end();) {
        if (std::get<0>(pos->first) == printer) pos = committed_projections.erase(pos);
        else ++pos;
    }
    combined_projections.erase(printer);
    return true;
}

bool Inventory::reset_all()
{
    // Refresh the on-disk state before modifying it; other SOFIT views may have changed it.
    if (!load()) return false;

    auto previous = m_records;
    m_records.clear();

    if (save())
        return true;

    m_records = std::move(previous);
    return false;
}

namespace {
template<class Result>
bool collect_plate_usage(const Result& result, const PresetBundle* bundle,
                         std::map<std::string, double>& grams)
{
    const auto& stats = result.print_statistics;
    std::map<size_t, double> volumes;
    const auto accumulate = [&volumes](const auto& entries) {
        for (const auto& [slot, volume] : entries) {
            if (!valid_grams(volume)) return false;
            volumes[slot] += volume;
        }
        return true;
    };
    if (!accumulate(stats.model_volumes_per_extruder) ||
        !accumulate(stats.support_volumes_per_extruder) ||
        !accumulate(stats.flush_per_filament) ||
        !accumulate(stats.wipe_tower_volumes_per_extruder)) return false;

    for (const auto& [slot, volume] : volumes) {
        if (volume == 0.0) continue;
        if (slot >= result.filament_densities.size() || slot >= bundle->filament_presets.size()) {
            BOOST_LOG_TRIVIAL(error) << "SOFIT: invalid filament slot in slice statistics";
            return false;
        }
        const double density = result.filament_densities[slot];
        const double weight = volume * density * 0.001;
        if (!std::isfinite(density) || density <= 0.0 || !valid_grams(weight)) return false;
        grams[slot_key(static_cast<int>(slot))] = weight;
    }
    return true;
}
} // namespace

std::map<std::string, double> all_plates_projection(const std::vector<const GCodeProcessorResult*>& results)
{
    const auto* bundle = wxGetApp().preset_bundle;
    if (!bundle || results.empty()) return {};
    const auto& printer = bundle->printers.get_selected_preset().name;
    std::vector<std::uint64_t> ids;
    std::map<std::string, double> totals;
    for (const auto* result : results) {
        if (!result) return {};
        ids.push_back(static_cast<std::uint64_t>(result->id));
        std::map<std::string, double> grams;
        if (!collect_plate_usage(*result, bundle, grams)) return {};
        for (const auto& [slot, weight] : grams) totals[slot] += weight;
    }
    std::sort(ids.begin(), ids.end());
    static Inventory inventory;
    static std::uint64_t checked_revision = 0;
    static bool loaded = false;
    if (!loaded || checked_revision != revision()) {
        loaded = inventory.load();
        checked_revision = revision();
    }
    if (!loaded) return {};
    const auto cached = combined_projections.find(printer);
    std::map<std::string, double> remaining;
    for (const auto& [slot, weight] : totals) {
        const auto record = inventory.get(printer, slot);
        if (!record.active()) continue;
        double value = record.current() - weight;
        if (cached != combined_projections.end() && cached->second.result_ids == ids) {
            const auto previous = cached->second.remaining.find(slot);
            if (previous != cached->second.remaining.end()) value = previous->second;
        }
        if (std::isfinite(value)) remaining[slot] = value;
    }
    return remaining;
}

void deduct_committed_plates(Plater* plater, const std::vector<int>& plate_indices)
{
    if (!plater || plater->printer_technology() != ptFFF) return;
    auto* bundle = wxGetApp().preset_bundle;
    if (!bundle) return;
    auto& plates = plater->get_partplate_list();
    struct PlateUsage { int index; std::uint64_t result_id; std::map<std::string, double> grams; };
    std::vector<PlateUsage> usage;
    std::map<std::string, double> totals;
    std::set<int> seen;
    for (int index : plate_indices) {
        if (index < 0 || index >= plates.get_plate_count()) return;
        if (!seen.insert(index).second) continue;
        auto* plate = plates.get_plate(index);
        if (!plate || !plate->is_slice_result_valid() || !plate->get_slice_result()) return;
        const auto& result = *plate->get_slice_result();
        PlateUsage item{index, static_cast<std::uint64_t>(result.id), {}};
        if (!collect_plate_usage(result, bundle, item.grams)) return;
        for (const auto& [slot, grams] : item.grams) totals[slot] += grams;
        usage.push_back(std::move(item));
    }
    const std::string printer = bundle->printers.get_selected_preset().name;
    Inventory inventory;
    std::map<std::string, double> projections;
    if (!inventory.deduct_slots(printer, totals, projections)) {
        BOOST_LOG_TRIVIAL(error) << "SOFIT: failed to save slot deductions";
        wxMessageBox(_L("Could not record filament usage. The print, send or export operation has already been requested. Check and correct your filament inventory manually."),
                     _L("Filament Inventory"), wxOK | wxICON_ERROR);
        return;
    }
    if (projections.empty()) return;
    // Preserve the first combined projection for an unchanged set of slices.
    std::vector<std::uint64_t> ids;
    for (const auto& item : usage) ids.push_back(item.result_id);
    std::sort(ids.begin(), ids.end());
    auto& combined = combined_projections[printer];
    if (combined.result_ids != ids && (ids.size() > 1 || combined.result_ids.size() <= 1))
        combined = {std::move(ids), projections};
    for (const auto& item : usage) {
        for (const auto& [slot, grams] : item.grams) {
            const auto projection = projections.find(slot);
            if (projection == projections.end()) continue;
            const ProjectionKey key{printer, slot, item.index};
            const auto previous = committed_projections.find(key);
            if (previous == committed_projections.end() || previous->second.result_id != item.result_id)
                committed_projections[key] = {item.result_id, projection->second + totals.at(slot) - grams};
        }
    }
    if (auto* tab = dynamic_cast<TabFilament*>(wxGetApp().get_tab(Preset::TYPE_FILAMENT)))
        tab->refresh_sofit_inventory();
    if (auto* canvas = plater->get_preview_canvas3D())
        canvas->request_extra_frame();
}

void deduct_committed_plate(Plater* plater, int plate_index)
{
    deduct_committed_plates(plater, {plate_index});
}

void deduct_committed_all_plates(Plater* plater)
{
    if (!plater) return;
    auto& plates = plater->get_partplate_list();
    std::vector<int> indices;
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        auto* plate = plates.get_plate(i);
        if (!plate) return;
        if (plate->has_printable_instances()) indices.push_back(i);
    }
    deduct_committed_plates(plater, indices);
}

} // namespace Slic3r::GUI::SOFIT
