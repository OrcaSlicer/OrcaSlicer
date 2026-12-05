#include "PlateEditingContext.hpp"

#include "PartPlate.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PlatePrintBatch.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"

#include <boost/log/trivial.hpp>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

bool PlateEditingContext::paused() const { return m_loading || m_port.loading_project(); }

void PlateEditingContext::flush()
{
    if (!m_plates.independent_setups() || paused()) return;
    const int index = m_plates.get_curr_plate_index();
    auto& setup = m_plates.get_curr_plate()->print_setup();
    auto& bundle = m_port.bundle();
    auto& process = m_plates.process();
    // While a process edit is written, the bundle shows its result rather than edits.
    if (setup.process.initialized() && !process.writing()) {
        const auto incoming = bundle.full_config_secure();
        const Preset* preset = incoming.has("print_settings_id") && setup.config.has("print_settings_id") &&
            incoming.opt_string("print_settings_id") != setup.config.opt_string("print_settings_id") ?
            bundle.prints.find_preset(incoming.opt_string("print_settings_id")) : nullptr;
        if (const auto resolved = process.record(index, incoming, preset ? &preset->config : nullptr)) {
            // As with a native preset switch, a conflict between the chosen preset and
            // these defaults is kept as chosen. It is logged rather than corrected.
            if (!resolved->errors.empty())
                BOOST_LOG_TRIVIAL(warning) << "Process preset " << preset->name << " conflicts with plate defaults at "
                                           << resolved->errors.begin()->first;
            bundle.prints.get_edited_preset().config.apply_only(resolved->config, plate_process_edit_keys());
            m_port.print_preset_resolved();
        }
    }
    setup.capture(bundle);
    keep_plate_tower_position(setup.config, index);
    // A project opened on another computer keeps the name of its intended printer.
    if (const auto name = m_port.printer_name(setup.destination)) setup.destination_name = *name;
}

const PlatePrintSetup& PlateEditingContext::setup(int index)
{
    if (index == m_plates.get_curr_plate_index()) flush();
    return m_plates.get_plate(index)->print_setup();
}

PlatePrintSetup PlateEditingContext::effective_setup(int index) const
{
    auto setup = m_plates.get_plate(index)->print_setup();
    if (m_plates.independent_setups() && index == m_plates.get_curr_plate_index() && !paused()) {
        setup.capture(m_port.bundle());
        keep_plate_tower_position(setup.config, index);
    }
    return setup;
}

const DynamicPrintConfig& PlateEditingContext::config(int index) const
{
    return !m_plates.independent_setups() || index == m_plates.get_curr_plate_index() ?
        m_port.applied_config() : m_plates.get_plate(index)->print_setup().config;
}

void PlateEditingContext::write_tower_positions(DynamicPrintConfig& config, int own) const
{
    if (!m_plates.independent_setups()) return;
    std::vector<std::optional<Vec2d>> positions;
    for (int i = 0; i < m_plates.get_plate_count(); ++i)
        positions.push_back(i == own ? plate_tower_position(config, i) :
                                       plate_tower_position(m_plates.get_plate(i)->print_setup().config, i));
    set_plate_tower_positions(config, positions);
}

void PlateEditingContext::adopt_tower_position(int index)
{
    auto& setup = m_plates.get_plate(index)->print_setup();
    if (!m_plates.independent_setups() || setup.empty()) return;
    auto& positions = m_port.bundle().project_config;
    if (const auto tower = plate_tower_position(positions, index)) set_plate_tower_position(setup.config, *tower);
    write_tower_positions(positions);
}

void PlateEditingContext::duplicate_setup(int source, int copy)
{
    auto duplicate = setup(source);
    keep_plate_tower_position(duplicate.config, source);
    m_plates.get_plate(copy)->print_setup() = std::move(duplicate);
    write_tower_positions(m_port.bundle().project_config);
}

std::vector<int> PlateEditingContext::assigned_plates(const std::string& destination) const
{
    std::vector<int> plates;
    for (int i = 0; i < m_plates.get_plate_count(); ++i)
        if (m_plates.get_plate(i)->print_setup().destination == destination) plates.push_back(i);
    return plates;
}

bool PlateEditingContext::accepts_filaments_from(const std::string& device_id) const
{
    if (!m_plates.independent_setups()) return true;
    const auto& destination = m_plates.get_curr_plate()->print_setup().destination;
    if (destination.empty()) return true;
    // Only the device ID is needed; the edited connection stays as it is.
    DynamicPrintConfig scratch;
    return PlateSendTarget{true, m_port.connect(destination, scratch)}.allows(device_id);
}

bool PlateEditingContext::enable()
{
    if (m_plates.independent_setups()) return false;
    m_plates.enable_independent_setups();
    flush();
    return true;
}

bool PlateEditingContext::prepare_switch(int index)
{
    if (!m_plates.independent_setups() || m_port.loading_project()) return true;
    if (index != m_plates.get_curr_plate_index() && !m_port.can_switch()) return false;
    flush();
    return true;
}

void PlateEditingContext::load(bool control)
{
    if (!m_plates.independent_setups() || m_loading) return;
    const int index = m_plates.get_curr_plate_index();
    const auto& setup = m_plates.get_plate(index)->print_setup();
    if (setup.empty()) return;
    m_port.begin_load();
    m_loading = true;
    try {
        setup.activate(m_port.bundle(), "Plate " + std::to_string(index + 1));
        write_tower_positions(m_port.bundle().project_config);
        show(control);
        m_port.end_load(setup);
    } catch (...) {
        m_loading = false;
        throw;
    }
    m_loading = false;
}

void PlateEditingContext::restore(const PlatePrintSetup& live)
{
    if (!m_plates.independent_setups()) return;
    const auto& restored = m_plates.get_curr_plate()->print_setup();
    if (restored.empty()) return;
    if (restored.config != live.config || restored.destination != live.destination) {
        load(restored.destination != live.destination);
        return;
    }
    // The jump rebuilt the bundle's tower arrays from its own record, which resets
    // entries when the plate count changed. The restored setups hold each plate's.
    write_tower_positions(m_port.bundle().project_config);
}

void PlateEditingContext::show(bool control)
{
    const auto& destination = m_plates.get_curr_plate()->print_setup().destination;
    m_port.show(destination, m_port.connect(destination, m_port.bundle().printers.get_edited_preset().config), control);
}

void PlateEditingContext::assign_destination(const std::string& destination, const std::string& name)
{
    auto& setup = m_plates.get_curr_plate()->print_setup();
    setup.destination = destination;
    setup.destination_name = name;
    show(true);
    flush();
}

void PlateEditingContext::clear_destination(bool control)
{
    auto& setup = m_plates.get_curr_plate()->print_setup();
    setup.destination.clear();
    setup.destination_name.clear();
    auto& printer = m_port.bundle().printers.get_edited_preset().config;
    for (const auto* key : {"print_host", "print_host_webui", "printhost_port", "printhost_apikey",
                            "printhost_user", "printhost_password", "printhost_cafile", "flashforge_serial_number"})
        printer.set_key_value(key, new ConfigOptionString());
    m_port.select_device("", control);
}

void PlateEditingContext::route()
{
    const auto& destination = m_plates.get_curr_plate()->print_setup().destination;
    m_port.select_device(m_port.connect(destination, m_port.bundle().printers.get_edited_preset().config), false);
}

} // namespace GUI
} // namespace Slic3r
