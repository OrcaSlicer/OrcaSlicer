# Calibration system

The calibration registry identifies calibrations by stable namespaced
identifiers and providers, independently of their translated names.
`CalibrationBuiltins` registers nine desktop project calibrations, two
printer-connected wizard pages and two device dialogs. Runtime providers use
the same registry and workflow interfaces.

Each registration carries exactly one workflow: `ProjectCalibration`,
`PrinterCalibration` or `DeviceCalibration`. All three extend the common
`Slic3r::GUI::Calibration` identity interface. The host determines where and
how a workflow is presented. Duplicate identifiers are rejected.

## Registration and change notification

`CalibrationRegistry` owns its entries and their metadata, including whether
labels are translation keys or literal provider text. Registration order
determines desktop menu order and hosted page order. `find()` returns a
shared registration handle; `entries()`, `hosted_pages()` and
`device_dialogs()` return ordered snapshots of handles. Removing a registration
by handle prevents later lookups from finding that layer without invalidating
retained handles; removing by identifier clears the identifier's whole
registration group, while retained handles stay valid. Registering the same
identifier again creates a distinct registration. Replacements stack per
identifier: `replace()` atomically pushes a new registration layer onto the
identifier's group and returns the installed handle, while the newest layer is
the visible entry and older layers remain registered. Removing the newest layer
by its handle reveals the previous layer, including a built-in; removing a
hidden layer leaves the visible entry unchanged. `remove(id)` removes all
registrations for the identifier. A snapshot remains valid across reentrant
registry changes.

`subscribe()` returns a move-only `CalibrationSubscription` that unsubscribes
when destroyed. The registry calls the callback after each successful add,
replace or remove, on the mutating thread. A subscriber removed during
notification is not called later in that notification; a callback already
running may finish. A refused registration changes nothing and notifies no one.
The application registers, replaces, removes and notifies on the UI
thread, so the registry has no lock. `MainFrame` subscribes when it builds the
Calibration menu. A change schedules one idle refresh, which rebuilds that menu
from a fresh snapshot and is coalesced across several changes. The refresh is
deferred because a change can arrive from a Calibration menu event handler, and
destroying the menu inside its own dispatch is unsafe. The pending refresh is
dropped with the frame, and a closing guard covers destruction already under
way.

## Desktop calibrations

`ProjectCalibration` provides preparation and UI activation. Preparation returns
`Ops::Outcome<Ops::Done>`, refusing with the reason the project was not prepared.
Each built-in owns its preparation logic and selects its dialog. A shared built-in
base supplies identity and dialog lifetime management. Dialog defaults and
parameter checks come from `calib_default_params()` and `check_calib_params()`.

The Calibration menu, native commands and automation use the registered
project workflows. Dialogs and MCP validate parameters through those library
rules before preparation, and a dialog retains its selected registration for
preparation. `CalibMode` identifies the test performed, not the registration
that owns the invocation. Multiple providers may register calibrations for the
same test without redirecting an open dialog, even when a registration is
removed or replaced.

Temperature, max flowrate, pressure advance, flow ratio, retraction and VFA
reuse cached dialogs. Cornering and the two input shaping tests create fresh
dialogs. Cached dialogs belong to a particular registration, not just its
identifier. Removed registrations' hidden dialogs are retired on the deferred
registry refresh; an open modal dialog is retired after dispatch returns.

Dialogs retain their input handling and pass settings through `Calib_Params`.
Preparation replaces the project with the test, including its prompts and
preset changes, sets calibration parameters on the active plate's print for
background slicing, and returns a refusal with its reason when it does not run.
`Plater` supplies shared operations such as filament selection, horizontal
cutting and pressure-advance pattern G-code regeneration. Flow-rate calibration
state lives on the plater and is cleared
with the rest of the calibration state.

Calibration geometry, settings and print-time behavior remain in their
existing implementations. `Calib_Params` and `CalibMode` carry runtime
parameters into `Print`, and `GCode.cpp` implements mode-specific behavior.
Assets live under `resources/calib/`.

## Printer-connected workflows

Printer-connected pressure advance and flow-rate calibrations have separate
registry entries from their desktop counterparts. `PrinterCalibration` extends
the common identity interface with a factory for a hosted `HostedCalibrationPage`.
The step-based `CalibrationWizard` derives from that base and retains its
printer selection, polling, job, result and preset workflows. Communication
stays behind the printer-agent boundary.

CalibrationPanel reads the hosted entries when it is built and creates each
hosted page through its registered workflow, using the registered panel label.
It subscribes to registry changes and reconciles hosted pages after the initial
staged build, without rebuilding surviving pages. It matches pages by their
registration handles, so removing and re-registering the same ID creates a new
page. Removed pages are detached and retained until the panel is destroyed.
To add a hosted calibration, implement `PrinterCalibration` and its page
(`CalibrationWizard` for a step-based workflow), then register the calibration
and panel label. The panel does not require a new page count or a
calibration-specific construction switch. A page that sends a calibration print
passes its `job_target_id()` in `CalibInfo`, so completion and errors return to
the originating page even if tabs change.

## Device dialogs

`DeviceCalibration` provides dialog construction, machine updates and
presentation. `device_dialogs()` enumerates registered device workflows.
`StatusPanel` keys its cached dialog slots by calibration identifier and
routes its existing hardware calibration button and AMS extrusion-calibration
event through `activate_calibration_session()` using their fixed registration
identifiers and the shared `activate_device` callback. Device registration
does not create a control, a Calibration menu item or a hosted wizard page.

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
retained provider; periodic machine updates refresh every active slot.
Removing or replacing a registration does not redirect an active dialog to
its replacement. Obsolete windows are retired outside their active modal
dispatch, and a window retains its registration through deferred wxWidgets
destruction. A replacement can be removed by its handle to reveal the previous
registration.

Plugin-supplied device calibration capabilities and dialogs are not
implemented; the registry and `StatusPanel` provide the generic foundation
for hosting device calibration entries and their dialogs.

## Extension boundary

Runtime providers register, replace and remove entries through the same
registry as the built-ins. They implement the workflow interface appropriate
to their host and may supply their own UI. The registry provides discovery
and dispatch, not a separate plugin workflow or plugin loader.

Registration handles retain workflow objects, not dynamically loaded code.
Removal or replacement does not wait for active dispatches, background work or
deferred window destruction. A plugin integration must keep its code loaded until
those operations and provider-owned windows have finished. The registry
does not provide plugin unload synchronization.

The calibration guide remains an external link outside the registry.
