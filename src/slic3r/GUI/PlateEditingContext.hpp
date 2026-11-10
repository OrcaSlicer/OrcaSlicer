#pragma once

#include "libslic3r/PlatePrintSetup.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Slic3r {
class DynamicPrintConfig;
class PresetBundle;
namespace GUI {
class PartPlateList;

// The workspace's side of plate editing: its preset bundle, the states in which
// the bundle does not belong to the active plate, printer routing on this
// computer and the controls that show a changed setup. Plater implements it.
class PlateEditingPort
{
public:
    virtual ~PlateEditingPort() = default;
    virtual PresetBundle& bundle() = 0;
    // The settings the scene shows for the active plate.
    virtual const DynamicPrintConfig& applied_config() const = 0;
    // A loading project's bundle does not hold a plate's setup yet.
    virtual bool loading_project() const = 0;
    // Whether another plate may become active, after applying pending background work.
    virtual bool can_switch() = 0;
    // A process preset switch was resolved into the edited print preset.
    virtual void print_preset_resolved() = 0;
    // Applies the destination's locally saved connection to `printer` and returns
    // its device ID, which is empty when this computer cannot reach it.
    virtual std::string connect(const std::string& destination, DynamicPrintConfig& printer) = 0;
    // The saved printer's local name; nothing when the printer is missing here.
    virtual std::optional<std::string> printer_name(const std::string& destination) const = 0;
    // The printer choice shows `device_id`; `control` also selects it for device
    // control, or selects no device when this computer cannot select that one.
    virtual void select_device(const std::string& device_id, bool control) = 0;
    // The bundle holds a changed setup for `destination`: preset controls, the device
    // record and the printer choice follow, then the config is applied.
    virtual void show(const std::string& destination, const std::string& device_id, bool control) = 0;
    // Around loading a stored setup. `end_load` still runs while it is loading.
    virtual void begin_load() = 0;
    virtual void end_load(const PlatePrintSetup& setup) = 0;
};

// In an independent project the preset bundle is the live editing context of the
// active plate: it holds that plate's setup, including unsaved edits, while every
// other plate's setup is stored on the plate. This class owns that binding.
// Reads store the bundle first, a switch stores the outgoing plate before loading
// the incoming one, and a setup written elsewhere is loaded back. A plate's stored
// destination is its printer; the printer choice, device selection and edited
// connection follow it and never change it by themselves. Shared-setup projects
// keep Orca's single bundle, so storing and loading do nothing for them.
class PlateEditingContext
{
public:
    PlateEditingContext(PartPlateList& plates, PlateEditingPort& port) : m_plates(plates), m_port(port) {}

    // Stores the bundle into the active plate. The project's process settings
    // record a process preset switch or the plate's own edits.
    void flush();
    // A plate's setup, storing the bundle first when it is the active plate.
    const PlatePrintSetup& setup(int index);
    // A plate's setup as it stands, without storing anything: the active plate's
    // bundle settings, or the stored setup of any other plate.
    PlatePrintSetup effective_setup(int index) const;
    // The settings the scene shows for a plate, without storing or copying them.
    const DynamicPrintConfig& config(int index) const;
    // Writes every plate's own prime tower position at its index into `config`, the
    // form Print, upstream code and ordinary Orca projects read. Each plate's setup
    // keeps only its own position, so store the active plate first. The plate at
    // `own` instead keeps the position `config` already gives it, as a background
    // slice does with the setup it captured. Shared-setup projects keep the
    // positions they have.
    void write_tower_positions(DynamicPrintConfig& config, int own = -1) const;
    // A plate was added at `index` with a copied setup. Its own tower is the
    // position the bundle gives that index, not its source plate's.
    void adopt_tower_position(int index);
    // The plate added at `copy` duplicates the plate at `source`: it takes that
    // plate's setup and tower position along with its objects.
    void duplicate_setup(int source, int copy);
    // Plates targeting `destination`, in plate order.
    std::vector<int> assigned_plates(const std::string& destination) const;
    // Whether the filaments loaded on `device_id` may fill the active plate. A plate
    // with a printer accepts only that printer's device on this computer, as its
    // send is pinned, since the device selection can still name another printer.
    // A plate without one, or a shared-setup project, accepts any selected device.
    bool accepts_filaments_from(const std::string& device_id) const;
    // The bundle that holds the active plate's setup.
    PresetBundle& bundle() { return m_port.bundle(); }

    // Converts a shared-setup project; each plate starts from the shared settings.
    // False when the project already has independent setups.
    bool enable();
    // Stores the active plate before `index` becomes active; false while the
    // active slice must finish first.
    bool prepare_switch(int index);
    // Loads the active plate's stored setup into the bundle, after a switch or
    // after the setup was written elsewhere. `control` also selects its device.
    void load(bool control = true);
    // Undo or redo replaced the stored setups while the bundle kept `live`. The
    // device selection follows only a changed destination, as a switch would.
    // Every plate's tower position is rewritten from the restored setups even
    // when the active plate's setup is unchanged.
    void restore(const PlatePrintSetup& live);
    // The bundle is receiving a stored setup; its changes are not edits.
    bool loading() const { return m_loading; }
    // Bundle changes are not the active plate's edits while a setup or the project loads.
    bool paused() const;

    // The bundle holds the printer for `destination`, which the active plate now
    // targets. Its connection, printer choice and device selection follow.
    void assign_destination(const std::string& destination, const std::string& name);
    // The active plate targets no printer; its connection and printer choice are
    // cleared. `control` also clears the device selection.
    void clear_destination(bool control);
    // The connection and printer choice follow the active plate's destination
    // again, after its saved printer changed.
    void route();

private:
    // The bundle's printer now belongs to the active destination.
    void show(bool control);

    PartPlateList& m_plates;
    PlateEditingPort& m_port;
    bool m_loading {false};
};

} // namespace GUI
} // namespace Slic3r
