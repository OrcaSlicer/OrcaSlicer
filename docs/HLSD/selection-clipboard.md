# Selection clipboard

Objects, parts, process overrides, height ranges and parameter table cells can be copied between OrcaSlicer windows and processes on the same desktop. Each copy advertises OrcaSlicer formats on the system clipboard. Replacing the system clipboard also replaces the current OrcaSlicer offer.

## Publishing and reading

The copy command captures the selected data at the time of the copy. Geometry snapshots share immutable triangle meshes. Closing or changing the source project does not change the copied selection while its process is still serving the clipboard. Cloning an object uses a temporary snapshot and leaves the clipboard alone.

OrcaSlicer publishes a small format identifier and selection description separately from the payload. Checking the clipboard for an applicable selection reads the description only. The publishing process builds the data on the first request and caches the resulting bytes for repeated reads. The original process can paste from its snapshot when its offer still owns the clipboard. A recipient can reuse its last decoded snapshot in memory while the current clipboard still advertises the same offer. System clipboard managers may request the data before a person pastes it.

Windows and Linux publish through wxWidgets. On macOS, an AppKit pasteboard item provides the deferred data. All three use wxWidgets to read the advertised formats. Clipboard contents are only guaranteed while the original process remains open.

## Applying a selection

The binary format carries a version and uses indices owned by each payload for its mesh and painted modifier references. The decoder creates fresh model IDs and accepts data only after checking the version, structure and lengths. A clipboard payload has a bounded size. OrcaSlicer does not need the original project file to paste the captured geometry or embedded editing assets.

A geometry paste preserves relative positions within the copied group. Process overrides and height ranges use the same application paths inside and between instances. When copied settings are applied, a target's extruder override is preserved. Height ranges with identical endpoints retain the target configuration. When pasting process settings into a range, an explicit source layer height replaces its height. Otherwise the range retains its own height. Pasting unchanged settings or ranges leaves undo history alone.

Both the in-memory snapshot and the encoded payload carry the source filament assignments. A local paste reuses the snapshot directly while these assignments are unchanged. After a project switch or slot change the receiving project resolves the referenced slots against its own assignments on a separate copy. Pasting parts only requires slots used by the parts themselves. Mixed filament matches use the blends' physical components and ratio settings. When there is no unique match, the recipient chooses an existing slot. Canceling leaves the target project unchanged. A successful paste is one project undo step.

The parameter table uses the setting key as the column identifier. Its clipboard accepts a single source cell and one or more editable target cells in that column. Pasting skips cells that already contain the same value and preserves numeric precision. Text controls in the table continue to handle their own clipboard shortcuts.
