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
the Python capability object. The adapter stores the plugin key, capability
name and the non-owning instance id of the materialized capability it was
registered for, and resolves that exact enabled capability through
`PluginManager` on each call. The metadata, defaults, validation and HTML hooks
acquire the GIL and hold a short-lived capability-hook lease and capability
reference for the call, so a registry entry neither keeps an unloaded plugin
alive nor resolves a same-named replacement.

Loading, unloading, enabling and disabling a calibration capability reconcile
that plugin's entries: each enabled capability has exactly one entry, and a
disabled or unloaded one has none. Reconciliation also replaces an entry whose
capability instance changed and removes entries for unloaded or disabled
capabilities. The same reconciliation runs once when the GUI plugin wiring
starts, for capabilities that were already loaded. A still-current registration is left
untouched, so reconciliation does not re-add entries or notify subscribers
needlessly. All registry mutation happens on the UI thread: a call from another
thread is marshalled to the GUI thread while the application is alive, and
skipped when there is no GUI application. The registry's change notification
coalesces into the existing idle menu rebuild.

A plugin registration is a desktop `ProjectCalibration` entry with exactly one
facet: its identity-only adapter. The registry rejects an entry with a missing
id or provider, a desktop entry without a label, more or fewer than one
workflow facet, or an identity that disagrees with its facet. Plugin
registrations use `translate_metadata = false`, their own `menu_group`
(`plugin`), and explicit `CalibrationSessionLifetime::Fresh` lifetime.

A plugin label is the plugin's own text, falling back to the capability name
when `get_label()` returns an empty string. The registry copies it when it
registers the entry, and an entry that stays registered keeps that snapshot: a
new capability instance is registered as a new entry. The menu shows the label
as UTF-8 verbatim, without translation, and escapes `&` so a plugin label
cannot become a mnemonic. The provider also stores the host-localized tooltip
`Plugin calibration`, which the menu shows as literal text. Plugin entries form
one menu group after the built-ins, which keeps the separator between the two
sets. An entry with no ID is omitted; a callback failure is logged.

`find_calibration(id)` resolves a registered built-in or plugin calibration.
Mode-based lookups (`find(mode)`), hosted printer pages (`hosted_pages()`) and
`device_dialogs()` remain built-in only. Plugin capabilities do not claim a
`CalibMode`, are not hosted pages and are not device dialogs. Printer-connected
calibration workflows remain separate.

### Retained handles and replacement

Removing an entry does not invalidate a retained handle, an active session,
dialog or preparation, and does not redirect any of them to a same-ID
replacement. Each registration captures the capability instance id it was
created for; resolution, dialog activation and preparation admission verify
that exact instance atomically under `PluginManager`'s lock.

A reload materializes a new capability with a new instance id, and
reconciliation registers it as a distinct entry with a new handle. Retained
old handles keep the old identity: the adapter yields neutral defaults and a
failed validation instead of the replacement's data, and dialog or preparation
attempts fail with the shared unavailability error. New lookups, menu entries
and automation calls see the replacement.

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

The shared flow-ratio default is the linear (YOLO) test: `CalibParams()` starts
with `is_linear = true`, as does the flow-ratio dialog. An explicit
`is_linear = false` is preserved through plugin defaults, JSON overlay and
`CalibrationHost::flow_ratio` into built-in preparation. Python exposes the
flow pass as the validated `flow_pass` property (1 or 2); the raw `.pass`
binding is removed. JSON uses `pass` with the same 1 or 2 validation, and a
JSON `flow_pass` key is unknown and rejected.

HTML and automation submit parameters as a JSON object. The bridge overlays
the supplied fields on plugin defaults, converts them to `Calib_Params` and
calls the plugin's `check_params`. The converter rejects unknown keys,
incorrect types, non-finite numbers and unsupported mode or pattern spellings.
The parameter payload is limited to 1 MiB. This is a fixed field set, not an
arbitrary plugin-defined parameter schema.

Before a built-in preparation operation, the host also validates the actual
parameters against the selected printer, including slot and extruder bounds,
flow pass and the registered calibration check for the mode
(`GUI::check_calibration_params`), falling back to the library rule when no
entry owns the mode. Built-in defaults, checks and preparation keep their
existing behavior. The printing extruder is derived from the selected filament
for those operations.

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
run is active. A new Prepare attempt after a finished attempt resets its
per-attempt started, prepared and startup-error state. HTML content is limited
to 4 MiB.

Plugin dialogs are fresh for each activation; the `ProjectCalibration` cached
dialog slot is ignored. The host owns the dialog and copies its HTML, label
and defaults before showing it. Modal error reporting is deferred to the next
UI turn and re-checks the dialog's lifetime token, because a failed Prepare can
run on the stack of a WebView script-message callback. An open dialog does not
hold preparation admission: the plugin can be disabled or unloaded while the
dialog remains open. Preparation re-resolves the exact capability instance
captured when the dialog opened and reports the unavailability error if it has
been unloaded, disabled or reloaded; a same-named replacement is never used.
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

The menu dialog, `calibration_plugin_prepare` and the registry's
`ProjectCalibration::prepare` share one preparation coordinator:

```text
Calibration menu          Automation              ProjectCalibration::prepare
      |                        |                             |
host-owned HTML dialog  calibration_plugin_prepare     calling thread
      |                        |                             |
 GUI worker thread        MCP job thread                   |
      +------------------------+-----------------------------+
                               v
                         CalibrationRun
  admission, defaults overlay, 1 MiB limit, check_params,
  runtime/GIL leases, UI marshalling, cancellation checks
                               |
                    plugin prepare(params, host)
                               |
                    Plater operations on UI thread
```

Each run captures the exact capability instance at admission, applies the
plugin defaults and the caller's JSON overlay within the 1 MiB limit, validates
with `check_params`, holds the Python runtime and capability references, and
marshals every Plater operation to the UI thread. Cancellation is checked
before defaults, after defaults, after the JSON overlay, after the parameter
check and immediately before calling `prepare`. The
`CalibrationPrepareOutcome` (`Cancelled`, `Failed`, `Prepared`) is propagated
directly; declining a project-replacement prompt is `Cancelled`, not `Failed`.

The GUI starts a worker and posts completion to the UI thread with a
dialog-lifetime guard. Automation uses its existing MCP job thread and does not
open the plugin dialog. The registry `prepare` path runs synchronously on its
calling thread; that thread becomes the `CalibrationHost` owner thread, and its
Plater access is still marshalled to the UI thread. `PluginHostUi`'s UI
marshaller releases the GIL across a UI wait only when the caller holds it, so
a native C++ caller does not release a lock it does not own.

`PluginManager` admits one plugin calibration preparation at a time. While a
run holds admission, disabling its capability or unloading its plugin is
refused. Plugin package operations that require unloading it must wait for the
run to finish.

Metadata, defaults, validation and HTML hooks hold a short-lived
`CapabilityHookLease`, acquired under the manager lock with the exact capability
instance check; no Python runs while that lock is held. While a lease is held,
ordinary disable and unload are refused, and a single-plugin unload is refused
even during shutdown. Bulk teardown skips plugins with an active hook or an
active preparation, requesting cancellation of the run; cloud sign-out leaves a
plugin with an active calibration or hook loaded. An active preparation's
admission and cooperative cancellation stay in force until Python and every
claimed UI call return.

Cancellation is cooperative. Closing the dialog, cancelling an automation job
or a shutdown request sets cancellation, which the host checks at operation
boundaries. It does not interrupt arbitrary Python code or a Plater operation
already in progress. If Python does not return promptly, interpreter
finalization may be abandoned for process exit.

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

`calibration_plugin_list` returns the registry's plugin calibrations from the
same snapshot the menu uses, with provider, ID, label and defaults resolved
through each entry's adapter. It runs as a listed, `read_only`, non-inline
Inspect job with an empty argument schema, `open_world = true`,
`idempotent = false`, `journal = false` and no operations, because each entry
invokes plugin Python metadata callbacks. A registry row may remain listed with
neutral defaults after its plugin has gone away until reconciliation removes
it.

`calibration_plugin_prepare` accepts the full ID and a `parameters` object, or
a capability name together with `provider`:

```json
{
  "id": "plugin:calibration_plugin_example/temperature_sweep_example",
  "parameters": { "start": 230, "end": 190, "step": 5 },
  "discard_changes": false
}
```

For a new call it resolves the currently registered entry and rejects a
capability that is enabled in `PluginManager` but not registered in the
registry. A supplied `provider` must match the ID's provider (a `plugin:`
prefix is accepted). Parameters are overlaid on the entry's defaults from
`calibration_plugin_list`, with unknown fields rejected, and preparation uses
the current defaults, validation and outcome handling. The command sets
`open_world = true`; a replay flags both plugin calibration commands as
`RunsProgram` because they invoke plugin Python, and preparation also as
`ChangesPresets` and `ReplacesProject`.

Preparation is a cancellable job and does not open the HTML dialog. It can
replace the project; unsaved changes require `discard_changes: true`, and
modified presets must be resolved first. Cancellation is reported as
cancelled, but does not undo mutations that already occurred.

## Source map

| Concern | Source |
| --- | --- |
| Shared interface and built-in registry | `src/slic3r/GUI/CalibrationInterface.hpp`, `CalibrationRegistry.{hpp,cpp}` |
| Capability and Python trampoline | `src/slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.{hpp,cpp}`, `CalibrationPluginCapabilityTrampoline.hpp` |
| Capability instance identity | `src/slic3r/plugin/PythonPluginInterface.hpp` |
| Parameter conversion and validation | `src/slic3r/plugin/pluginTypes/calibration/CalibrationPluginParameters.{hpp,cpp}` |
| Registry adapter, reconciliation and run coordinator | `src/slic3r/GUI/PluginCalibrationBridge.{hpp,cpp}` |
| Host-owned dialog | `src/slic3r/GUI/CalibrationPluginDialog.{hpp,cpp}` |
| Menu and lifecycle wiring | `src/slic3r/GUI/MainFrame.cpp`, `GUI_App.cpp` |
| Admission, capability hook leases and plugin lifecycle | `src/slic3r/plugin/PluginManager.{hpp,cpp}` |
| GIL-aware UI marshalling | `src/slic3r/plugin/host/PluginHostUi.cpp` |
| Automation commands and replay flags | `src/slic3r/GUI/Mcp/Tools/PlateTools.cpp`, `CatalogTools.cpp`, `McpReplaySummary.cpp` |
| Example | `sandboxes/calibration_plugin_example.py` |
