# Calibration plugins

Calibration plugins contribute desktop project calibrations and hosted printer
calibration pages through the Python plugin system. Both capability kinds
share `PluginCapabilityType::Calibration` (`"calibration"`) and the
`PluginCapabilityInterface`; one plugin may register desktop and printer
classes under distinct capability names. A plugin has no calibration plan,
recipe, resume mechanism or calibration-specific print-time hook, and may
register other independent capabilities, including a slicing-pipeline
capability.

A desktop calibration capability implements the same `GUI::ProjectCalibration`
workflow interface as a built-in project calibration, alongside
`PluginCapabilityInterface`. The plugin supplies defaults, validation,
preparation and HTML content; the host owns discovery, the dialog, execution
and project operations.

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

A printer calibration capability implements `PrinterCalibrationCapabilityBase`,
a sibling of the desktop base with no project preparation, parameter or dialog
contract. The host owns a persistent `CalibrationPanel` tab containing a
self-contained HTML page, feeds the page a sanitized snapshot of the selected
printer, and forwards page messages to the plugin's `on_message` hook.

```text
PrinterCalibrationPluginCapability : PluginCapabilityInterface
    | load_printer_calibration_ui() / dispatch_printer_calibration_message()
    v
PrinterCalibrationPluginWizard (host-owned CalibrationPanel page)
    | window.orcaPrinterCalibration snapshot + window.orca messages
    v
Plugin get_ui() HTML and on_message(message, printer)
```

## Discovery and identity

The built-in calibrations are a fixed table; plugin calibrations enter the
`CalibrationRegistry` at runtime. The Calibration menu, `CalibrationPanel`,
session lookup and activation therefore read one registry, with no separate
plugin path. A plugin capability's ID is
`plugin:<plugin-key>/<capability-name>`; its provider is the plugin key.
Renaming either part changes the ID.

`PluginManager` still owns every capability. The registry entry holds only the
descriptor and a small identity-resolving workflow adapter, never the Python
capability object. A desktop entry holds a `ProjectCalibration` adapter; a
printer entry holds a `PrinterCalibration` adapter and no project or device
facet. Both adapters store the plugin key, capability name and the non-owning
instance id of the materialized capability they were registered for; the
printer adapter also stores a registration token unique to that registry
entry. Each adapter resolves the exact enabled capability through
`PluginManager` on each call. The metadata, defaults, validation, HTML and
message hooks acquire the GIL and hold a short-lived capability-hook lease and
capability reference for the call, so a registry entry neither keeps an
unloaded plugin alive nor resolves a same-named replacement.

Loading, unloading, enabling and disabling a calibration capability reconcile
that plugin's entries: each enabled capability has exactly one entry of its
kind, and a disabled or unloaded one has none. Reconciliation also replaces an
entry whose capability instance or workflow facet changed and removes entries
for unloaded or disabled capabilities. The same reconciliation runs once when
the GUI plugin wiring starts, for capabilities that were already loaded. A
still-current registration is left untouched, so reconciliation does not
re-add entries or notify subscribers needlessly. All registry mutation happens
on the UI thread: a call from another thread is marshalled to the GUI thread
while the application is alive, and skipped when there is no GUI application.
The registry's change notification drives the existing idle menu rebuild and
hosted-page reconciliation.

A plugin registration has exactly one workflow facet. A desktop entry is a
`ProjectCalibration` entry with its identity-only adapter; it requires a label
and uses `translate_metadata = false`, its own `menu_group` (`plugin`), and
explicit `CalibrationSessionLifetime::Fresh` lifetime. A printer entry is a
`PrinterCalibration` entry with its identity-only adapter; it uses a literal
`panel_label`, `translate_metadata = false`, a `Fresh` session lifetime, and
empty `menu_label`, `tooltip`, `menubar_tooltip`, `submenu` and `menu_group`.
The registry rejects an entry with a missing id or provider, a desktop entry
without a label, a printer entry with a non-empty `menu_label` or missing
`panel_label`, more or fewer than one workflow facet, or an identity that
disagrees with its facet.

A plugin label is the plugin's own text, falling back to the capability name
when `get_label()` returns an empty string. The registry copies it when it
registers the entry, and an entry that stays registered keeps that snapshot: a
new capability instance is registered as a new entry. The menu shows a desktop
label as UTF-8 verbatim, without translation, and escapes `&` so a plugin label
cannot become a mnemonic. A printer label is copied to `panel_label` and the
panel shows it verbatim, without translation. The desktop provider also stores
the host-localized tooltip `Plugin calibration`, which the menu shows as
literal text. Desktop plugin entries form one menu group after the built-ins,
which keeps the separator between the two sets. An entry with no ID is omitted;
a callback failure is logged.

`find_calibration(id)` resolves a registered desktop `ProjectCalibration`
entry, built-in or plugin. Mode-based lookups (`find(mode)`), the
mode-keyed calibration helpers and `device_dialogs()` remain built-in only.
Plugin capabilities do not claim a `CalibMode` and no plugin device facet
exists. `hosted_pages()` returns the built-in printer pages followed by
registered plugin printer entries, and `find_calibration_session(id)` routes a
printer entry to `HostedPage` activation. Plugin printer entries are hosted
pages only: they never appear in the Calibration menu, mode lookup, desktop
calibration listing or device dialogs. Desktop plugin entries are not hosted
pages.

### Retained handles and replacement

Removing an entry does not invalidate a retained handle, an active session,
dialog, preparation or hosted page, and does not redirect any of them to a
same-ID replacement. Each registration captures the capability instance id it
was created for; a printer registration also captures its unique registration
token. Resolution, dialog activation and preparation admission verify the exact
enabled capability instance under `PluginManager`'s lock. Printer UI loading
and printer message dispatch first verify the current registry entry and
registration identity, including the printer registration token, then verify
the exact enabled capability instance under `PluginManager`'s lock while
acquiring the capability hook lease.

A reload materializes a new capability with a new instance id, and
reconciliation registers it as a distinct entry with a new handle and, for a
printer page, a new registration token. Retained old handles keep the old
identity: a desktop adapter yields neutral defaults and a failed validation
instead of the replacement's data, and dialog or preparation attempts fail
with the shared unavailability error. A retained printer page's UI load and
message dispatch fail with the unavailability or registration-changed error
instead of redirecting to the replacement. New lookups, menu entries, hosted
pages and automation calls see the replacement.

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

A printer calibration plugin subclasses
`orca.calibration.PrinterCalibrationCapabilityBase`, a sibling of the desktop
base that shares its capability type but has no project preparation, parameter
or dialog contract. It inherits the common capability hooks, including config
and `get_name()`.

| Python hook | Purpose |
| --- | --- |
| `get_name()` | Inherited stable capability name within the plugin. |
| `get_label()` | Required label for the Calibration panel tab; an empty string falls back to the capability name. |
| `get_ui()` | Required self-contained HTML for the host-owned page, at most 1 MiB; called when the page first needs its document. |
| `on_message(message, printer)` | Optional message callback; receives a JSON-compatible message and the sanitized printer snapshot and returns a JSON-compatible response. The default returns `None`. |

`on_message` runs on the UI thread, deferred off the WebView script-message
callback stack, and returns `None` as a null response. Messages and responses
are limited to 1 MiB. Message validation bounds nesting depth, rejects
non-finite numbers and enforces the size before Python runs. A plugin response
uses strict JSON conversion: unsupported Python types, non-string dictionary
keys and non-finite floats are rejected, and an oversized response fails with
the size error.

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
per-attempt started, prepared and startup-error state. Desktop dialog HTML
content is limited to 4 MiB; printer calibration pages use the smaller limit
described below.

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

## Printer calibration pages

A printer calibration plugin capability registers a hosted `PrinterCalibration`
entry that appears as a persistent tab in `CalibrationPanel`, after the built-in
hosted pages. The host owns the wizard and its single HTML page
(`PrinterCalibrationPluginWizard` with `CalibrationWizardPage`); the plugin
supplies only the page HTML and message callback. The page does not restore
built-in calibration state into the machine. Its `update`,
`on_device_connected` and print-error hooks only refresh the sanitized snapshot
or do nothing, and theme, rescale and retirement handling are guarded so an
idle or retired page never touches missing native step controls or a disposed
browser.

The page builds its web view lazily on its first visible activation. An idle
page holds no Python capability reference, hook lease or preparation admission,
so the plugin can be disabled or unloaded while the tab exists. Disposal after
both retirement and hiding is deferred and guarded by the page's lifetime.
A page whose plugin is disabled, unloaded or replaced still opens as a
non-null host wizard and displays a clear error document. The panel retains a
page whose registration is removed or retired until the panel is destroyed
rather than destroying it during a registry change.

Only a visible page receives printer updates, and only when its snapshot
changed. Delivery is deferred and deduplicated. On a WebView reload, including
Edge restoring the existing HTML document without calling `page_html()`, the
page discards its delivered snapshot state and pushes the current printer
snapshot again; the registration identity is unchanged. A page message is
dispatched on a deferred UI turn; the rendered document URL, shutdown and
retirement are checked before dispatch, shutdown and retirement are checked
again before reply delivery, and message dispatch re-verifies the current
registry entry, plugin key, capability name and registration token, then the
exact enabled instance under `PluginManager`'s lock while acquiring the hook
lease and runtime lease before calling Python. A page whose plugin entry was
removed, retired or replaced by a plugin reload rejects the work without
redirecting to a replacement. Loading the page HTML acquires the hook lease
the same way, so an active hook blocks disabling or unloading the capability.

### HTML, bridge and isolation

The page HTML is self-contained and limited to 1 MiB from `get_ui()`. The host
injects its trusted CSP and bridge preamble before plugin executable or
resource content. The final document is limited to 2 MiB minus 1 byte, leaving
headroom under WebView2's `NavigateToString` limit. The injected CSP allows
only inline scripts and styles plus `data:`/`blob:` images and media and
`data:` fonts, and forbids network connections, frames, workers, objects,
forms and base URLs. New windows are vetoed. Navigation is allowed only to the
hosted bootstrap URI, the content-base URI, an empty URL or `about:blank`;
fragments are stripped before comparison, file URLs are decoded exactly once,
and invalid UTF-8, malformed escapes, encoded NUL and non-file schemes are
rejected.

The preamble scanner injects inside a real `<head>`, or after a real `<html>`
start tag, otherwise as early as safely possible. It skips leading whitespace
and a UTF-8 BOM, simple well-formed comments and a simple leading
`<!DOCTYPE html>` (only that simple doctype form keeps precedence). Malformed
or ambiguous comments, tags, attributes, declarations or doctypes, and any
plugin-controlled content before the insertion point, stop scanning and place
the CSP and bridge before that content so they still take precedence. The
bridge publishes the snapshot and a callback hook:

```javascript
window.orcaPrinterCalibration = { api: 1, printer: { /* sanitized snapshot */ } };
window.orcaPrinterCalibration.onPrinter(function (printer) { /* ... */ });
```

`onPrinter(callback)` registers a callback and immediately calls it with the
current snapshot. The page sends messages through the shared bridge:

```javascript
window.orca.postMessage({
  type: "printer_calibration.message",
  data: { /* JSON-compatible message */ }
});
```

The host replies through `window.orca.onMessage` with
`{type: "printer_calibration.response", data: <json>}` on success or
`{type: "printer_calibration.error", message: <string>}` on refusal, and
pushes visible printer changes as
`{type: "printer_calibration.printer", printer: <snapshot>}`. The injected
handler updates `window.orcaPrinterCalibration.printer` and calls the
`onPrinter` callbacks. The shared WebPanel raw script-message envelope is
limited to 1 MiB plus 64 KiB of headroom before parsing; message payloads are
limited to 1 MiB, and responses are limited to 1 MiB. Malformed messages
(non-object data, wrong or missing type, missing data) produce an error reply.

### Printer snapshot

The sanitized snapshot contains only these keys:

```text
connected, online, ready, busy, agent, model_id, connection, state, stage,
progress, layer, total_layers,
temperatures { nozzles [{ current, target }], bed { current, target },
               chamber { current, target } },
support { pa_calibration, flow_calibration, auto_recovery_step_loss,
          motor_noise_calibration, layer_num, ams, multi_extruder }
```

An absent printer yields the empty defaults: false booleans, empty strings,
zero counters, no nozzles and null temperature values. A selected printer that
is disconnected (`connected` false) can still report cached metadata, readings,
stage/progress/layer values, temperatures and support flags from its last
state. `support.ams` follows `MachineObject::HasAms()`. The snapshot omits the
printer name, serial, device ID, address, credentials, current filename, raw
agent JSON and all live pointers, and is passed to Python as a copy. It is also
the only printer state the page receives; there is no other printer-object
bridge.

### Scope

The printer calibration plugin surface exposes a hosted HTML page, read-only
sanitized live printer state and plugin message interaction through
`on_message` only. It does not expose physical printer commands, calibration
jobs, `CalibrationUtils` or print-worker uploads, result saving, or preset and
history write-back. Desktop project calibration
behavior, plugin unload rules and automation are unchanged, as are the shared
registry, interface, panel, `MainFrame`, built-in and `GUI_App` architectures.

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

`calibration_plugin_list` returns the registry's desktop project plugin
calibrations from the same snapshot the menu uses, with provider, ID, label and
defaults resolved through each entry's adapter. It runs as a listed,
`read_only`, non-inline Inspect job with an empty argument schema,
`open_world = true`, `idempotent = false`, `journal = false` and no operations,
because each entry invokes plugin Python metadata callbacks. A registry row may
remain listed with neutral defaults after its plugin has gone away until
reconciliation removes it. Hosted printer calibration entries are skipped
safely.

`calibration_plugin_prepare` accepts the full ID and a `parameters` object, or
a capability name together with `provider`:

```json
{
  "id": "plugin:calibration_plugin_example/temperature_sweep_example",
  "parameters": { "start": 230, "end": 190, "step": 5 },
  "discard_changes": false
}
```

For a new call it resolves the currently registered project entry and rejects a
capability that is enabled in `PluginManager` but not registered in the
registry, and refuses a hosted printer calibration entry as not a plugin
calibration. A supplied `provider` must match the ID's provider (a `plugin:`
prefix is accepted). Parameters are overlaid on the entry's defaults from
`calibration_plugin_list`, with unknown fields rejected, and preparation uses
the current defaults, validation and outcome handling. The command sets
`open_world = true`; a replay flags both plugin calibration commands as
`RunsProgram` because they invoke plugin Python, and preparation also as
`ChangesPresets` and `ReplacesProject`. Both commands cover desktop project
calibrations only; hosted printer calibration pages have no automation
commands or physical printer actions.

Preparation is a cancellable job and does not open the HTML dialog. It can
replace the project; unsaved changes require `discard_changes: true`, and
modified presets must be resolved first. Cancellation is reported as
cancelled, but does not undo mutations that already occurred.

## Source map

| Concern | Source |
| --- | --- |
| Shared interface, built-in registry and hosted pages | `src/slic3r/GUI/CalibrationInterface.hpp`, `CalibrationRegistry.{hpp,cpp}`, `CalibrationPanel.cpp` |
| Desktop and printer capability bases and Python trampolines | `src/slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.{hpp,cpp}`, `CalibrationPluginCapabilityTrampoline.hpp` |
| Capability instance identity | `src/slic3r/plugin/PythonPluginInterface.hpp` |
| Parameter conversion and validation | `src/slic3r/plugin/pluginTypes/calibration/CalibrationPluginParameters.{hpp,cpp}` |
| Registry adapters, registration token, reconciliation and message dispatch | `src/slic3r/GUI/PluginCalibrationBridge.{hpp,cpp}` |
| Host-owned desktop dialog | `src/slic3r/GUI/CalibrationPluginDialog.{hpp,cpp}` |
| Host-owned printer page, HTML preamble scanner and navigation rule | `src/slic3r/GUI/PrinterCalibrationPluginWizard.{hpp,cpp}` |
| Shared WebPanel script-message envelope bound | `src/slic3r/GUI/WebPanel.{hpp,cpp}` |
| Strict bounded JSON response conversion | `src/slic3r/plugin/PluginJsonPy.hpp` |
| Menu, panel and lifecycle wiring | `src/slic3r/GUI/MainFrame.cpp`, `CalibrationPanel.cpp`, `GUI_App.cpp` |
| Admission, capability hook leases and plugin lifecycle | `src/slic3r/plugin/PluginManager.{hpp,cpp}` |
| GIL-aware UI marshalling | `src/slic3r/plugin/host/PluginHostUi.cpp` |
| Automation commands and replay flags | `src/slic3r/GUI/Mcp/Tools/PlateTools.cpp`, `src/slic3r/GUI/Mcp/Tools/CatalogTools.cpp`, `src/slic3r/GUI/Mcp/McpReplaySummary.cpp` |
| Tests | `tests/slic3rutils/test_calibration_plugin_capability.cpp`, `tests/slic3rutils/calibration_plugin_test_utils.hpp`, `tests/slic3rutils/test_mcp_config.cpp` |
| Example | `sandboxes/calibration_plugin_example.py` |
