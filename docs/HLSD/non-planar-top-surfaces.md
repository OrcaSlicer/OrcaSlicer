# Non-planar top surfaces

**Non-planar top surfaces** is off by default. Set it in **Plate Settings**, or edit it for the active independent plate under **Process → Quality**. An object's Quality override can enable or disable the feature for that object. The plate choice and object overrides travel with the project in its 3MF settings.

For eligible shallow slopes, the slicer projects the configured top shells onto the object's surface. The default limits are 12° and 5 mm of height change. Each eligible shell retains its own projected heights through fill generation, seam placement, and G-code export.

The deposition planner can move material between nominal layers to keep the modeled hotend clear. It uses the source patch's simplified A1 mini hotend geometry for all machines. A plan the slicer cannot resolve produces a slicing error. Per-printer toolhead geometry and physical print qualification are separate from offline slicing checks. Belt printers, spiral vase mode, parallel printing, and mixed color sublayers are incompatible with the feature. Z contouring and non-planar top surfaces cannot both control the same object.

The implementation derives from the AGPL-3.0 [OrcaSlicer Nonplanar patch](https://github.com/fich-l/orcaslicer-nonplanar/blob/main/orca-nonplanar.patch) for OrcaSlicer 2.4.2. The patch credits Daniel Ahlers's non-planar slicing research and Teaching Tech's PrusaSlicer Nonplanar build.

The `nonplanar` offline verification group runs actual slicing and project round-trip checks through `fff_print_tests`.
