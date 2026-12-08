# Calibration system

## Purpose

The calibration system discovers and runs Orca's built-in calibration
workflows. A calibration prepares a test for a printer and filament, may
change print behavior, and may help the user apply a result. Ordinary
projects do not require a calibration.

The registry identifies each calibration by a stable namespaced identifier
and provider, separately from its translated name. Duplicate identifiers and
wizard kinds are rejected. Desktop calibration dialogs and the
printer-connected pressure advance and flow-rate pages have distinct
descriptors. A short-lived session resolves a descriptor and delegates its
activation to the owning host. The existing dialog cache and hosted panel
retain their original lifetimes and user interface state.

## Desktop preparation

The Calibration menu is populated from registered desktop calibrations.
Dialogs validate their inputs and pass a typed request to the host preparation
pipeline. The automation command uses the same pipeline. The request
identifies the exact calibration and includes its test-specific parameters,
selected filament and extruder. VFA requests retain the requested end speed
and auto-adjust choice as well as the resolved test values.

The pipeline validates the request and invokes the existing `Plater`
preparation method. The method reports whether preparation succeeded, failed
or was cancelled. Project replacement uses the normal unsaved-change prompts.
Failures are reported; a partial project is not presented as a completed
calibration. The previous project is not recoverable through ordinary undo
after a project separator.

The existing calibration geometry, settings, and print-time implementations
remain authoritative. `Calib_Params` and `CalibMode` carry runtime parameters
into `Print`, and `GCode.cpp` implements mode-specific behavior, including
firmware and belt-printer cases. Flow-ratio calibration also uses object
settings and a preview flag; pressure-advance patterns and belt temperature
towers have their own preparation paths. Assets live under `resources/calib/`.

Input-shaper requests are restricted to known tokens supported by the
selected firmware. RepRapFirmware requests must use matching X and Y values
where the firmware cannot apply independent axis settings.

## Recipes and project files

After successful desktop preparation, the host records a versioned recipe
with the exact provider and calibration identifiers, requested parameters,
printer, process and filament context, selected slot and extruder, and roles
for generated objects. Object references include a versioned content
fingerprint. The recipe records its verification scope and whether every
object role was captured.

The BBS 3MF format stores the recipe as the optional opaque entry
`Metadata/orca_calibration_recipe.json`. The loader retains the bytes without
activating a calibration mode. Geometry-only imports, G-code-only exports and
minimal published exports do not carry the recipe. A project without the
entry is not interpreted as a calibration project. Recipe data participates
in model undo snapshots and is cleared when the project is reset.

Opening a project leaves it usable for ordinary slicing. It does not promise
that an ordinary slice reproduces the calibration: runtime calibration
behavior is not automatically restored. Previously exported G-code is
independent of recipe availability.

The loader and writer bound recipe size. A present recipe that cannot be
read, or exceeds the size limit, fails project loading rather than being
silently discarded on a later save. Unsupported recipe versions and unknown
providers remain opaque project data and are not executed as another
calibration.

## Resume

Resume is an explicit Calibration menu action. The host parses the recipe and
checks its version, exact provider and calibration, parameters, printer and
filament context, and recorded object roles. Missing, duplicate, modified or
unverifiable targets prevent resume rather than being matched by display
name. Object fingerprints are versioned and cover a defined subset of project
content; the UI explains that checks cannot prove every possible edit or
setting is unchanged.

Resume regenerates the test through the same preparation pipeline rather than
reactivating print-time state in the existing project. The user confirms the
regeneration, then the normal project replacement prompt applies. The host
does not replay settings from a recipe or automatically discard preset edits.
If the original settings are unavailable or cannot be verified, the user must
resolve the mismatch through the normal preset controls. In particular,
automatic portable resume is not guaranteed when a project is opened on
another machine. Applying or saving a calibration result remains a separate
user action.

## Printer-connected workflows

Printer-connected pressure advance and flow-rate calibrations are registered
separately from their desktop counterparts. Their sessions activate the
existing hosted wizard pages. A wizard also records the printer identity and
the lifecycle events it observes for a run. This record does not replace the
existing device state or change how jobs, cancellation and results are
routed. The pages retain their printer selection, polling, job, result and
preset workflows; communication stays behind the printer-agent boundary.
Registration does not send a printer job or save a preset.

## Plugin boundary

Calibration plugin capabilities are not implemented. A future capability
must define provider lifecycle, permissions, cancellation, thread ownership,
project operations and any permitted G-code or toolpath interface before it
can participate in this registry. Missing or unavailable providers must never
be replaced by another provider with a matching display name, and ordinary
slicing must not depend on a calibration recipe's provider.
