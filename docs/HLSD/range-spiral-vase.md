# Spiral vase mode in height ranges

A height range can print a continuous single wall while the rest of the same object retains its normal wall, infill and shell settings. The implementation extends the C++ slicing and G-code pipeline; Python plugins, including printer/cloud integrations, remain available independently.

## Configuration and interface

Select an object's height range modifier and use Others > Special mode > Spiral vase. Global Spiral vase takes precedence over the height range settings.

The modifier stores five region configuration keys:

| Key | Purpose |
| --- | --- |
| `range_spiral_mode` | Enable spiral slicing in the band |
| `range_spiral_mode_smooth` | Smooth XY between spiral loops |
| `range_spiral_max_xy_smoothing` | Maximum XY smoothing displacement, in mm or percent of nozzle diameter |
| `range_spiral_starting_flow_ratio` | Initial flow fraction for a spiral entry |
| `range_spiral_finishing_flow_ratio` | Final flow fraction for a spiral exit |

An active range resolves to one wall, zero sparse infill, zero top/bottom shell layers and no alternating extra wall. Normal regions below and above the band retain their own settings. The keys are included in the print preset key list and serialized with the height range in Orca 3MF projects.

## Slicing and transitions

`Print::has_spiral_mode()` detects the global setting or an explicitly enabled height range. `LayerRegion::is_spiral_vase_active()` determines activity for the current layer. Height ranges use a lower-inclusive, upper-exclusive interval at the slicing plane (`slice_z`), with the same epsilon comparison used by their slicing helper. The top extrusion height (`print_z`) is half a layer higher and is not the selection coordinate. A region is active only if it belongs to the selected band, so an empty region belonging to another band cannot provide its flow settings.

Active bands use positive-largest-contour mesh slicing. Like the ordinary vase mode, this closes holes and keeps the largest contour; a range is a whole Z band, not an arbitrary spatial region of an object.

Surface classification marks the final normal layer before a band as a top surface, allowing the configured normal top shells to cap infill. The first normal layer after a band is classified as a bottom surface. Normal bottom shells above the band do not accumulate through the hollow spiral region. These are toolpath rules; a closed floor above a hollow band still needs physically printable bridging geometry.

## G-code generation

Each LayerResult carries its spiral parameters and the last-layer marker for its band. The serial spiral postprocessor receives every layer so its position reader stays current. Disabled layers reset the previous spiral geometry, allowing a later band to start a new transition.

Active spiral layers suppress seam placement, loop clipping, arc fitting and layer-change retraction. The last loop split position is retained across range layers. Entry and exit flow tapering requires relative E coordinates; absolute E can spiralize Z but does not apply these flow ramps. Generated moves retain the selected XYZ and extrusion precision.

The SpiralVase constructor continues to initialize the global smoothing and flow settings for direct callers. Per-layer parameters override those defaults only when supplied by the export pipeline. New LayerResult fields are appended after the existing aggregate fields to preserve existing initialization semantics.

Multiple copies require the By object print sequence. Regions sharing a spiral band must have compatible perimeter/material settings. Global vase mode additionally retains the release's mixed-filament validation.

## Verification

`tests/fff_print/test_spiral_vase.cpp` owns the pipeline tests, including the existing precision regression, band boundaries, configuration detection, multiple bands, contour retention, normal infill outside bands and emitted rising extrusions with relative/absolute E.

`tests/libslic3r/test_3mf.cpp` covers persistence of two height ranges and all five range options through an Orca 3MF round trip.
