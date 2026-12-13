# Calibration system

The calibration registry identifies Orca's built-in calibrations by stable
namespaced identifiers and providers, separately from their translated names.
It holds desktop calibration descriptors and the printer-connected pressure
advance and flow-rate pages. Duplicate identifiers are rejected.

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

## Extension boundary

The built-in registry remains separate from plugin discovery.
`CalibrationPluginCapability` implements the shared `Calibration` interface
and the plugin capability interface. Enabled plugin calibrations appear in the
Calibration menu; plugin and capability lifecycle notifications refresh it.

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
