# Slicing extensions

A slicing extension adds slicing steps that only some printers need, such as those of a second print process in the
same machine. Continuous fiber is an example: strands are planned after the walls, laid by a separate head at the end
of each layer, and the finished file has to pass a safety check.

The printer option `slicing_extension` holds the id of the extension. It is set by the printer profile and is empty for
every printer that needs nothing special, in which case no hook runs and the output does not change. A profile naming an
extension the build does not have is refused by `Print::validate()`. Slicing it as an ordinary printer could damage the
machine.

## Relation to the slicing pipeline plugins

Python plugins with the slicing pipeline capability edit geometry after a slicing step, are chosen by the process preset,
and are dispatched by the GUI layer through `Print::set_slicing_pipeline_hook_fn()`. An extension is C++ in `libslic3r` and
covers what those plugins cannot:

- it writes G-code at the end of each layer;
- its data lives on the layers, so it survives when a step is not recomputed;
- its settings are ordinary settings, with presets, overrides per object and invalidation;
- its check of the finished file runs in the GUI, on the command line and in tests alike, and cannot be skipped;
- it belongs to the printer, not to the process.

Both can be active in the same print. The pipeline plugins see the result of the extension.

## Hooks

`SlicingExtension` (`src/libslic3r/SlicingExtension.hpp`) declares the hooks, all optional.

| Hook | Called |
|---|---|
| `validate` | from `Print::validate()`, for every registered extension, told whether it is the printer's |
| `after_perimeters` | for each layer after `PrintObject::make_perimeters()`, in parallel |
| `gcode_before_first_tool` | after the start G-code |
| `layer_gcode` | at the end of `GCode::process_layer()` |
| `finish_gcode` | on the finished temporary file in `GCode::do_export()`, before it gets its final name |
| `option_keys`, `hidden_option_reason` | when the settings tabs decide which lines to show |

`validate` also runs for inactive extensions so that a setting the printer would silently ignore, for example a
reinforcement of a part, can be refused.

Extensions have no state. One instance serves all prints and is called from several threads. What an extension plans for a
layer is stored on the layer.

## G-code of a layer

After `process_layer()` the text of a layer passes through the pressure equalizer, the cooling buffer, the fan mover and the
pressure advance processor. They parse moves and change speeds and fans, and they do not know the axes and tools of an
extension. `hide_extension_gcode()` turns the lines of the extension into comments before the filters and
`reveal_extension_gcode()` restores them when the layer is written. The filters track the feed rate, so the reveal step also
repeats the last feed rate for the moves that follow.

The rest of the generator does not notice the G-code of the extension. It therefore has to end with the tool, the position
and the preview tags it started with, which `SlicingExtensionGCodeState` provides.

## The finished file

`finish_gcode` runs after `GCodeProcessor` has made the preview and the estimates. `state.statistics` has the time and the
material of the print. It may replace the text, for example to
translate it into the dialect of the printer. It reports where each line went, and `GCode::finish_with_slicing_extension()`
uses that to keep the line numbers of the preview in step with the file. If the hook throws, or the file cannot be read or
written, the temporary file is removed and the export fails.

## Adding an extension

Derive from `SlicingExtension` and add the instance to the list in `SlicingExtension.cpp`. Its settings are declared in
`PrintConfig` and placed on a settings page like any other. `option_keys()` lists them so that the pages show them only
where they apply.
