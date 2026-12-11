# Calibration system

The calibration registry identifies Orca's built-in calibrations by stable
namespaced identifiers and providers, separately from their translated names.
It holds desktop calibration descriptors and the printer-connected pressure
advance and flow-rate pages. Duplicate identifiers and wizard kinds are
rejected.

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

The registry contains built-in calibrations. A plugin registration path,
provider lifecycle and Python bridge are not implemented. A future provider
would need those facilities in addition to an implementation of the
calibration interface.
