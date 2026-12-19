# Calibration system

The calibration registry identifies Orca's built-in calibrations by stable
namespaced identifiers and providers, separately from their translated names.
It holds project calibration descriptors and printer-connected workflow
descriptors. Entries can also be registered and removed at
runtime, so a future provider can extend the Calibration menu without
rebuilding the fixed table. Duplicate identifiers are rejected.

## Registration and change notification

`CalibrationRegistry` owns its entries and all of their metadata. Registration
copies the descriptor and its strings, so a caller can release the strings it
built the entry from. The metadata also says whether a label is a translation
key or literal provider text, and which menu group the entry belongs to.
Registration order is menu order for desktop entries and panel order for hosted
pages. The registry holds each entry through a shared
handle and returns handles from `find()`, `entries()` and `hosted_pages()`; a
caller that retains a handle keeps the entry and its workflow object alive
after the entry is removed. Removal only drops the registry's handle, and later lookups
fail. A project calibration dispatch holds its own shared `ProjectCalibration` for the whole
call, so a nested event loop may remove the entry without destroying the object
whose method is running. `entries()` returns a snapshot, so a caller iterating
it is safe from reentrant changes.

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

`Slic3r::GUI::Calibration` provides the shared identity interface.
`ProjectCalibration` extends it with a desktop calibration's modes, defaults,
parameter checks, preparation and UI activation. Each built-in is a concrete
`ProjectCalibration` class that owns its preparation logic and selects its
dialog. A small built-in base supplies the
shared identity, mode lookup, library defaults and cached or fresh dialog
lifetime. The registry associates each calibration with its menu metadata.
Cached dialogs are associated with a particular registration, not just its ID,
so removing and registering that ID again cannot reuse the old dialog. Removed
registrations' hidden dialogs are destroyed on the deferred registry refresh;
an open modal dialog is retired after its dispatch returns.

The Calibration menu and automation resolve registered calibrations through
the same interface. Dialogs retain their own input validation and use
`Calib_Params` to pass settings to the selected calibration. Preparation
replaces the project with the test, including its prompts and preset changes,
and sets calibration parameters on the active plate's print for the
background slicing process. `Plater` keeps only the narrow shared operations
the built-ins need, such as filament selection, horizontal cutting and
pressure-advance pattern G-code regeneration; the flow-rate calibration state
lives on the plater and is cleared with the rest of the calibration state.
The library's defaults and `check_calib_params()` remain the fallback when no
registered calibration claims a mode.

Calibration geometry, settings and print-time behavior remain in their
existing implementations. `Calib_Params` and `CalibMode` carry runtime
parameters into `Print`, and `GCode.cpp` implements mode-specific behavior.
Assets live under `resources/calib/`.

## Printer-connected workflows

Printer-connected pressure advance and flow-rate calibrations have separate
registry entries from their desktop counterparts. `PrinterCalibration` extends
the common identity interface with a factory for a hosted `CalibrationWizard`.
The wizard retains its printer selection, polling, job, result and preset
workflows. Communication stays behind the printer-agent boundary.

CalibrationPanel reads the hosted entries when it is built and creates each
wizard page through its registered workflow, using the registered panel label.
It subscribes to registry changes and reconciles hosted pages after the initial
staged build, without rebuilding surviving wizards. It matches pages by their
registration handles, so removing and re-registering the same ID creates a new
page. Removed pages are detached and retained until the panel is destroyed.
To add a hosted calibration, implement `PrinterCalibration` and its wizard,
then register the calibration and panel label. The panel does not require a
new page count or a calibration-specific construction switch. A wizard that
sends a calibration print passes its `job_target_id()` in `CalibInfo`, so
completion and errors return to the originating wizard even if tabs change.

## Extension boundary

The registry accepts runtime registrations and removals and stores a
descriptor with either a `ProjectCalibration` or a connected
`PrinterCalibration` interface; an entry cannot currently carry both.
Registry removal does not wait for active dispatches or deferred window
destruction. A future plugin unload must keep its code loaded until those
operations and any provider-owned windows have finished. The calibration guide
remains an external link outside the registry.
