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

The registry contains the built-in calibrations. Python plugins register
`orca.calibration.CalibrationCapabilityBase` capabilities, which are not
registry entries and do not implement the built-in `Calibration` interface.
Each capability names a lowercase provider UUID and local calibration id,
provides defaults, validates JSON parameters against the selected presets and
returns a declarative geometry plan. The host validates the plan before
replacing a project and applies its meshes and permitted object flow-ratio
overrides. The host owns the picker, JSON parameter editor and project
replacement prompts. Plugin calls currently run synchronously; the HTML UI hook
is reserved and is not displayed. Plugin plans use filament slot 1 and cannot
supply print-time G-code or slicing hooks through this interface.

Plugin identity is separate from the display label and the installed filename.
A project does not record which plugin calibration prepared it, so a plugin
calibration cannot be resumed from a project file.

The Python capability is adapted separately from the built-in C++ `Calibration`
interface, whose typed `Calib_Params` and modes remain specific to built-ins.
The plugin runtime is in-process and is not an operating-system sandbox; the
plan restrictions do not prevent other plugin APIs from changing state when
their permissions allow it.
