# Calibration system

The calibration registry identifies Orca's built-in calibrations by stable
namespaced identifiers and providers, separately from their translated names.
It holds desktop calibration descriptors and the printer-connected pressure
advance and flow-rate pages. Entries can also be registered and removed at
runtime, so a future provider can extend the Calibration menu without
rebuilding the fixed table. Duplicate identifiers are rejected.

## Registration and change notification

`CalibrationRegistry` owns its entries and all of their metadata. Registration
copies the descriptor and its strings, so a caller can release the strings it
built the entry from. Registration order is menu order for desktop entries and
panel order for hosted pages. The registry holds each entry through a shared
handle and returns handles from `find()`, `entries()` and `hosted_pages()`; a
caller that retains a handle keeps the entry and its `Calibration` object alive
after the entry is removed. Removal only drops the registry's handle, and later lookups
fail. A calibration dispatch holds its own shared `Calibration` for the whole
call, so a nested event loop may remove the entry without destroying the object
whose method is running. `entries()` returns a snapshot, so a caller iterating
it is safe from reentrant changes.

`subscribe()` returns a move-only `CalibrationSubscription` that unsubscribes
when destroyed. The registry calls the callback after each successful add or
remove, on the mutating thread; a refused registration changes nothing and
notifies no one. The application registers, removes and notifies on the UI
thread, so the registry has no lock. `MainFrame` subscribes when it builds the
Calibration menu. A change schedules one idle refresh, which rebuilds that menu
from a fresh snapshot and is coalesced across several changes. The refresh is
deferred because a change can arrive from a Calibration menu event handler, and
destroying the menu inside its own dispatch is unsafe. The pending refresh is
dropped with the frame, and a closing guard covers destruction already under
way.

## Desktop calibrations

`Slic3r::GUI::Calibration` provides a shared interface for a desktop
calibration's identity, modes, defaults, parameter checks, preparation and UI
activation. `BuiltinCalibration` implements it using the existing dialog
factory and `Plater` preparation method. The registry associates each
calibration with its menu metadata and dialog lifetime.

The Calibration menu and automation resolve registered calibrations through
the same interface. Dialogs retain their own input validation and use
`Calib_Params` to pass settings to the selected calibration. Preparation
delegates to the existing `Plater` method, including its project replacement
prompts and preset changes. The library's defaults and `check_calib_params()`
remain the fallback when no registered calibration claims a mode.

Calibration geometry, settings and print-time behavior remain in their
existing implementations. `Calib_Params` and `CalibMode` carry runtime
parameters into `Print`, and `GCode.cpp` implements mode-specific behavior.
Assets live under `resources/calib/`.

## Printer-connected workflows

Printer-connected pressure advance and flow-rate calibrations have separate
registry entries from their desktop counterparts. Their sessions activate the
hosted wizard pages, which retain their printer selection, polling, job,
result and preset workflows. Communication stays behind the printer-agent
boundary.

CalibrationPanel reads the hosted entries when it is built and maps each one to
the wizard page it hosts. Changing the set of hosted pages at runtime is not a
supported path yet.

## Extension boundary

The registry accepts runtime registrations and removals, but plugin discovery
remains separate: no plugin registration path into the registry exists.
`CalibrationPluginCapability` implements the shared `Calibration` interface and
the plugin capability interface. Enabled plugin calibrations appear in the
Calibration menu; plugin and capability lifecycle notifications refresh it, and
the registry's change subscription does the same for runtime entries. A plugin
capability and its lifetime remain the PluginManager's responsibility; the
registry stores only a descriptor and the `Calibration` interface it activates.
The calibration guide remains an external link outside the registry.

Python plugins supply defaults, parameter validation, preparation and HTML
content. The host owns the wxWidgets dialog and passes submitted parameters to
the same preparation path used by automation. `Calib_Params` is exposed to
Python; a scoped calibration host exposes existing `Plater` operations and
project and model preparation. Those operations run on the UI thread and retain
the host's project replacement and import checks. Plugin preparation runs on a
worker; the scoped host is usable only from that preparation thread and becomes
invalid afterward. An active preparation prevents its capability from being
disabled or its plugin from being unloaded.

Preparation does not require a calibration-specific slicing or print-time hook.
A plugin may independently provide other capabilities, such as a slicing
pipeline capability, when those are needed.

See [Calibration plugins](calibration-plugins.md) for the plugin capability,
host dialog, preparation and lifecycle boundaries.
