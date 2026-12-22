# Calibration system

The calibration registry identifies calibrations by stable namespaced
identifiers and providers, independently of their translated names.
`CalibrationBuiltins` registers nine desktop project calibrations, two
printer-connected wizard pages and two device dialogs. Runtime providers use
the same registry and workflow interfaces. Entries can also be registered and
removed at runtime: Python plugin calibrations enter the registry as they load
and leave it as they unload or are disabled. Desktop project entries feed the
Calibration menu and automation; hosted printer entries appear as pages in
`CalibrationPanel`.

Each registration carries exactly one workflow: `ProjectCalibration`,
`PrinterCalibration` or `DeviceCalibration`. All three extend the common
`Slic3r::GUI::Calibration` identity interface. The host determines where and
how a workflow is presented. Duplicate identifiers are rejected.

## Registration and change notification

`CalibrationRegistry` owns its entries and their metadata, including whether
labels are translation keys or literal provider text. Registration order
determines desktop menu order and hosted page order. `find()` returns a
shared registration handle; `entries()`, `hosted_pages()` and
`device_dialogs()` return ordered snapshots of handles. `hosted_pages()`
contains built-in and plugin hosted pages; mode-based lookup and
`device_dialogs()` remain built-in only. Removing an entry prevents subsequent
lookups from finding it without invalidating retained handles. Registering the
same identifier again creates a distinct registration. A snapshot remains valid
across reentrant registry changes.

`subscribe()` returns a move-only `CalibrationSubscription` that unsubscribes
when destroyed. The registry calls the callback after each successful add or
remove, on the mutating thread. A subscriber removed during notification is
not called later in that notification; a callback already running may finish.
A refused registration changes nothing and notifies no one. The application
registers, removes and notifies on the UI
thread, so the registry has no lock. `MainFrame` subscribes when it builds the
Calibration menu. A change schedules one idle refresh, which rebuilds that menu
from a fresh snapshot and is coalesced across several changes. The refresh is
deferred because a change can arrive from a Calibration menu event handler, and
destroying the menu inside its own dispatch is unsafe. The pending refresh is
dropped with the frame, and a closing guard covers destruction already under
way.

## Desktop calibrations

`ProjectCalibration` provides supported modes, defaults, parameter checks,
preparation and UI activation. Each built-in owns its preparation logic and
selects its dialog. A shared built-in base supplies identity, mode matching,
library defaults and dialog lifetime management.

The Calibration menu, native commands and automation use the registered
project workflows. A dialog retains its selected registration for defaults,
validation and preparation. `CalibMode` identifies the test performed, not
the registration that owns the invocation. Multiple providers may support
the same mode without redirecting an open dialog, even when its registration
is removed or replaced.

Temperature, max flowrate, pressure advance, flow ratio, retraction and VFA
reuse cached dialogs. Cornering and the two input shaping tests create fresh
dialogs. Cached dialogs belong to a particular registration, not just its
identifier. Removed registrations' hidden dialogs are retired on the deferred
registry refresh; an open modal dialog is retired after dispatch returns.

Dialogs retain their input handling and pass settings through `Calib_Params`.
Preparation replaces the project with the test, including its prompts and
preset changes, and sets calibration parameters on the active plate's print
for background slicing. The shared read routes `calibration_default_params()`
and `check_calibration_params()` delegate to the registered calibration for the
mode, falling back to the library rules when no entry owns it. The shared
flow-ratio default is linear (YOLO), `is_linear = true`. `Plater` supplies
shared operations such as filament selection, horizontal cutting and
pressure-advance pattern G-code regeneration. Flow-rate calibration state lives
on the plater and is cleared with the rest of the calibration state.

Calibration geometry, settings and print-time behavior remain in their
existing implementations. `Calib_Params` and `CalibMode` carry runtime
parameters into `Print`, and `GCode.cpp` implements mode-specific behavior.
Assets live under `resources/calib/`.

## Printer-connected workflows

Printer-connected pressure advance and flow-rate calibrations have separate
registry entries from their desktop counterparts. `PrinterCalibration` extends
the common identity interface with a factory for a hosted `CalibrationWizard`.
The built-in wizards retain their printer selection, polling, job, result and
preset workflows. Communication stays behind the printer-agent boundary.

Hosted pages also include plugin printer calibration entries. Their
host-owned `PrinterCalibrationPluginWizard` presents a persistent,
self-contained HTML page bound to a sanitized snapshot of the selected printer.
Its v1 surface is read-only printer state and plugin message callbacks; it has
no native calibration state, printer jobs, result saving or preset
write-back. See [Calibration plugins](calibration-plugins.md) for the page
contract and scope.

CalibrationPanel reads the hosted entries when it is built and creates each
wizard page through its registered workflow, using the registered panel label.
It subscribes to registry changes and reconciles hosted pages after the initial
staged build, without rebuilding surviving wizards. It matches pages by their
registration handles, so removing and re-registering the same ID creates a new
page. Removed pages are detached and retained until the panel is destroyed.
Built-in hosted calibrations implement `PrinterCalibration` and their own
wizard; plugin printer capabilities register a `PrinterCalibration` entry
whose adapter creates the host-owned page. The panel does not require a new
page count or a calibration-specific construction switch. A built-in wizard
that sends a calibration print passes its `job_target_id()` in `CalibInfo`, so
completion and errors return to the originating wizard even if tabs change.

## Device dialogs

`DeviceCalibration` provides dialog construction, machine updates and
presentation. `device_dialogs()` enumerates registered device workflows.
`StatusPanel` routes its existing hardware calibration button and AMS
extrusion-calibration event through `activate_calibration_session()` using
their fixed registration identifiers and the shared `activate_device`
callback. It maintains independent cached dialogs for those actions.
Device registration does not create a control, a Calibration menu item or
a hosted wizard page.

The device Calibration button activates the hardware calibration workflow.
Its `CalibrationDialog` presents the printer's supported calibration steps
as options of one workflow and monitors their progress. Machine commands
remain behind the printer-agent boundary.

The AMS extrusion-calibration event handler activates the dynamic flow
workflow. `StatusPanel` supplies the selected AMS, tray, filament identity
and popup position. `ExtrusionCalibration::Popup()` initializes the
filament choices and calibration steps before displaying the dialog.
Periodic machine updates refresh progress without repeating that
initialization.

Each cached window is associated with its originating registration.
`StatusPanel` holds a weak window reference and routes updates through the
retained provider. Removing a registration does not redirect an active
dialog to its replacement. Obsolete windows are retired outside their
active modal dispatch, and a window retains its registration through
deferred wxWidgets destruction.

## Extension boundary

Runtime providers register and remove entries through the same registry as
the built-ins. They implement the workflow interface appropriate to their
host and may supply their own UI. The registry provides discovery and
dispatch, not a separate plugin workflow or plugin loader. The object and its
lifetime remain its owner's responsibility. Registry removal does not wait for
active dispatches, background work or deferred window destruction, so providers
must keep any required code and resources available until those operations and
any provider-owned dialogs have finished destruction, including wxWidgets
deferred deletion. A shared entry or workflow object does not by itself keep a
provider's code loaded. A modal dialog must not be destroyed while its event
handlers or modal dispatch are active.

Plugins reach the registry through `PluginCalibrationBridge`. For each enabled
`CalibrationPluginCapability` it registers a desktop `ProjectCalibration` entry
with a literal, non-translated label, its own menu group and a `Fresh` session
lifetime. For each enabled `PrinterCalibrationPluginCapability` it registers a
hosted `PrinterCalibration` entry with a literal `panel_label`, empty menu
metadata and a `Fresh` session lifetime. Both are described in
[Calibration plugins](calibration-plugins.md). Each adapter stores only the
plugin key, capability name and captured capability instance id (the printer
adapter also a per-registration token), and resolves that exact enabled
capability through `PluginManager` on each call; the registry never owns the
Python object, and a retained handle or hosted page never redirects to a
same-named reload. Plugin and capability load, unload, enable and disable
notifications reconcile the plugin's entries, and the same reconciliation runs
once at GUI startup for capabilities that were already loaded. The registry's
change subscription rebuilds the Calibration menu and reconciles hosted pages,
so the menu, panel and automation have no separate discovery path. Hosted pages
are open to plugin printer capabilities; device dialogs remain built-in only
and no plugin device facet exists. A plugin capability and its lifetime remain
the `PluginManager`'s responsibility; the registry itself does not provide
plugin unload synchronization.

Short-lived capability hook leases protect plugin metadata, defaults,
validation, HTML and printer `on_message` hooks from teardown, and an active
preparation holds admission so its capability cannot be disabled or its plugin
unloaded. A hosted printer page holds no capability reference, lease or
admission while idle: loading its HTML and dispatching a message acquire the
hook lease for the exact registration and instance, and with no hook active the
plugin may be disabled or unloaded while the panel retains the page. The host
owns the wxWidgets dialog and the scoped `CalibrationHost` for desktop
preparations; the menu dialog, automation and registry `prepare` share one
preparation coordinator with `Calib_Params`. See
[Calibration plugins](calibration-plugins.md) for identity and replacement,
dialog and page lifetime, the host facade, teardown and automation details.

Preparation does not require a calibration-specific slicing or print-time hook.
A plugin may independently provide other capabilities, such as a slicing
pipeline capability, when those are needed.

The calibration guide remains an external link outside the registry.
