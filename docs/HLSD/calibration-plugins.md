# Calibration plugins

Calibration plugins contribute desktop calibrations through the Python plugin
system. A plugin supplies defaults, validation, preparation and HTML content;
the host owns discovery, the dialog, execution and project operations. The
plugin capability implements the same `GUI::ProjectCalibration` workflow
interface as a built-in project calibration, alongside
`PluginCapabilityInterface`.

```text
Python calibration capability
    | pybind11 trampoline
    v
CalibrationPluginCapability : PluginCapabilityInterface, GUI::ProjectCalibration
    | prepare(params, host)
    v
CalibrationHost
    | marshal project operations to the UI thread
    v
Plater and existing calibration implementations
```

There is no calibration plan, recipe, resume mechanism or
calibration-specific print-time hook. A plugin may register other independent
capabilities, including a slicing-pipeline capability.

## Discovery and identity

The built-in calibrations are a fixed table; plugin calibrations enter the
`CalibrationRegistry` at runtime. The Calibration menu, session lookup and
activation therefore read one list, and the menu has no separate plugin path.
A plugin capability's ID is `plugin:<plugin-key>/<capability-name>`; its
provider is the plugin key. Renaming either part changes the ID.

`PluginManager` still owns every capability. The registry entry holds only the
descriptor and a small identity-resolving `ProjectCalibration` adapter, never
the Python capability object. The adapter stores the plugin key and capability
name and resolves the enabled capability through `PluginManager` on each call. The
capability's Python hooks acquire the GIL and hold a capability reference for
the call, so a registry entry cannot keep an unloaded plugin alive.

Loading, unloading, enabling and disabling a calibration capability reconcile
that plugin's entries: each enabled capability has exactly one entry, and a
disabled or unloaded one has none. The same reconciliation runs once when the
GUI plugin wiring starts, for capabilities that were already loaded. All
registry mutation happens on the UI thread; the registry's change notification
coalesces into the existing idle menu rebuild.

A plugin label is the plugin's own text. The registry copies it when it
registers the entry, and an entry that stays registered keeps that snapshot:
reconciliation adds and removes entries but does not refresh the label of an
entry whose ID already exists. The menu shows the label as UTF-8 verbatim,
without translation, and escapes `&` so a plugin label cannot become a
mnemonic. The provider also stores the host-localized tooltip
`Plugin calibration`, which the menu shows as literal text. Plugin entries form
one menu group after the built-ins, which keeps the separator between the two
sets. An entry with no ID is omitted; a callback failure is logged.

`find_calibration(id)` resolves a registered built-in or plugin calibration.
Mode-based lookups still see built-ins only, and plugin capabilities do not
claim a `CalibMode`. Plugin calibrations are not hosted printer pages or
built-in Speed Dial calibration actions. Printer-connected calibration
workflows remain separate.

## Python capability

A Python plugin subclasses `orca.calibration.CalibrationCapabilityBase` and
registers its class with `orca.register_capability`. The host materializes
the capability as part of normal plugin loading.

| Python hook | Purpose |
| --- | --- |
| `get_name()` | Stable capability name within the plugin. |
| `get_label()` | Label for the menu and dialog. |
| `get_default_params()` | Return an `orca.calibration.CalibParams`. |
| `check_params(params)` | Optional validation; return an error message or an empty string. |
| `get_ui()` | Return HTML for the host-owned dialog. |
| `prepare(params, host)` | Prepare the project through the run-scoped host. |

The C++ `prepare_plugin` virtual is exposed as Python `prepare`. Trampolines
acquire the Python GIL, establish the plugin audit context and hold a capability
reference during a call. A complete example is in
`sandboxes/calibration_plugin_example.py`.

## Parameters

`orca.calibration.CalibParams` binds the existing `Calib_Params` structure.
It contains filament and extruder IDs; start, end and step; print-number and
nozzle-resize options; input-shaping frequencies and shaper settings;
acceleration and speed lists; VFA layer height; flow-ratio options; and mode.
Python uses `flow_pass` because `pass` is a Python keyword.

HTML and automation submit parameters as a JSON object. The bridge overlays
the supplied fields on plugin defaults, converts them to `Calib_Params` and
calls the plugin's `check_params`. The converter rejects unknown keys,
incorrect types, non-finite numbers and unsupported mode or pattern spellings.
The parameter payload is limited to 1 MiB. This is a fixed field set, not an
arbitrary plugin-defined parameter schema.

Before a built-in preparation operation, the host also validates the actual
parameters against the selected printer, including slot and extruder bounds,
flow pass and the existing `check_calib_params()` rules. The printing extruder
is derived from the selected filament for those operations.

## Dialog and HTML messaging

`CalibrationPluginDialog` is a C++ `WebDialog`; the plugin does not construct
wxWidgets objects. The host displays the HTML returned by `get_ui()` and
injects the defaults:

```javascript
window.orcaCalibration = { api: 1, defaults: { /* CalibParams fields */ } };
```

The page supplies its own controls and requests preparation through the
shared `window.orca` bridge:

```javascript
window.orca.postMessage({
  type: "calibration.prepare",
  params: { start: 230, end: 190, step: 5 }
});
```

The host keeps the dialog open while preparation runs. On failure it displays
an error and sends `{type: "calibration.error", message: "..."}` to the page.
On success or cancellation it closes the dialog. Closing the window during a
run requests cancellation. Concurrent Prepare messages are ignored while a
run is active. HTML content is limited to 4 MiB.

Plugin dialogs are fresh for each activation; the `ProjectCalibration` cached
dialog slot is not used for them. The host owns the dialog and copies its HTML,
label and defaults before showing it. An open dialog does not hold preparation
admission: the plugin can be disabled or unloaded while the dialog remains
open. Prepare resolves the capability again and reports an error if it is
unavailable; if it has been reloaded, Prepare uses the current capability.
`window.orca` follows the shared WebDialog messaging and security model.

## Preparation and the host facade

Python receives `orca.calibration.CalibrationHost`, not a raw `GUI::Plater`
reference. The facade is scoped to a preparation and usable only on its
preparation thread. It expires after the run. It re-resolves the live Plater
on the UI thread rather than retaining a dereferenceable Plater pointer.

The facade exposes two routes:

1. Invoke one existing built-in preparation operation:
   `temperature`, `max_volumetric`, `pressure_advance`, `flow_ratio`,
   `retraction`, `cornering`, `input_shaping_frequency`,
   `input_shaping_damping` or `vfa`.
2. Call `new_project(name)`, then `add_model(path)`.

These routes cannot be combined in one run. The facade also exposes `error()`.
It does not provide arbitrary geometry construction, model editing,
per-object overrides or general print-setting changes.

Before mutations the host checks cancellation, Plater identity, project
revision and relevant preset state, and checks for conflicting work where
applicable. A prepared result requires project objects. There is no rollback:
if a project is replaced and a subsequent import or plugin callback fails, the
project may already have changed.

## Execution and lifecycle

Both entry points use the same preparation body:

```text
Calibration menu                    Automation
      |                                  |
host-owned HTML dialog          calibration_plugin_prepare
      |                                  |
 GUI worker thread                  MCP job thread
      +---------------+------------------+
                      v
                CalibrationRun
                      |
          plugin prepare(params, host)
                      |
          Plater operations on UI thread
```

The GUI starts a worker and posts its completion to the UI thread with a
dialog-lifetime guard. Automation uses its existing MCP job thread and does
not open the plugin dialog. Plater operations are marshalled to the UI thread;
the GIL is released while waiting. A run holds the Python runtime and
capability references while its Python and UI calls are active.

`PluginManager` admits one plugin calibration preparation at a time. While a
run holds admission, disabling its capability or unloading its plugin is
refused. Plugin package operations that require unloading it must wait for the
run to finish.

Cancellation is cooperative. Closing the dialog or cancelling an automation
job requests cancellation, which the host checks at operation boundaries. It
does not interrupt arbitrary Python code or a Plater operation already in
progress. At shutdown the active run is asked to cancel and its plugin is left
loaded rather than torn down beneath its callback. If Python does not return
promptly, interpreter finalization may be abandoned for process exit. A cloud
plugin with an active calibration can remain loaded during sign-out.

## File access

`add_model(path)` performs an audited read check in the plugin's audit context
before importing. Plugin permissions use the existing audit policy; this
policy is not an OS sandbox.

The calibration host refuses `.obj` imports because the native OBJ reader can
follow material and texture references that the host does not individually
audit. This includes self-contained OBJ files. It refuses `.3mf` and `.zip`
when prompts are skipped. These restrictions apply to the calibration host,
not normal user-initiated Orca import.

## Automation

`calibration_plugin_list` returns the registry's plugin calibrations, the same
set the menu shows, with provider, ID, label and defaults resolved through each
entry's adapter. `calibration_plugin_prepare` accepts the full ID and a
`parameters` object, or a capability name together with `provider`:

```json
{
  "id": "plugin:calibration_plugin_example/temperature_sweep_example",
  "parameters": { "start": 230, "end": 190, "step": 5 },
  "discard_changes": false
}
```

Preparation is a cancellable job and does not open the HTML dialog. It can
replace the project; unsaved changes require `discard_changes: true`, and
modified presets must be resolved first. Cancellation is reported as
cancelled, but does not undo mutations that already occurred.

## Source map

| Concern | Source |
| --- | --- |
| Shared interface and built-in registry | `src/slic3r/GUI/CalibrationInterface.hpp`, `CalibrationRegistry.{hpp,cpp}` |
| Capability and Python trampoline | `src/slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.{hpp,cpp}`, `CalibrationPluginCapabilityTrampoline.hpp` |
| Parameter conversion and validation | `src/slic3r/plugin/pluginTypes/calibration/CalibrationPluginParameters.{hpp,cpp}` |
| Registry adapter and lifecycle reconciliation | `src/slic3r/GUI/PluginCalibrationBridge.{hpp,cpp}` |
| Run coordinator | `src/slic3r/GUI/PluginCalibrationBridge.{hpp,cpp}` |
| Host-owned dialog | `src/slic3r/GUI/CalibrationPluginDialog.{hpp,cpp}` |
| Menu and lifecycle wiring | `src/slic3r/GUI/MainFrame.cpp`, `GUI_App.cpp` |
| Admission and plugin lifecycle | `src/slic3r/plugin/PluginManager.{hpp,cpp}` |
| Automation commands | `src/slic3r/GUI/Mcp/Tools/PlateTools.cpp` |
| Example | `sandboxes/calibration_plugin_example.py` |
