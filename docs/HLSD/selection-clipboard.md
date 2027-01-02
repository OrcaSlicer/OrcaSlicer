# Selection clipboard

Objects, parts, process overrides, height ranges and parameter table cells can be copied between OrcaSlicer windows and processes on the same desktop. Each copy advertises OrcaSlicer formats on the system clipboard. Replacing the system clipboard also replaces the current OrcaSlicer offer.

## Core and platform code

The clipboard Core owns the wire format, the source and received snapshots, and the model and configuration rules for paste. Core prepares the publication and reads and decodes offers through its backend interface. Core builds with libslic3r, cereal, Boost and the shared JSON library. Its headers and build target are independent of wxWidgets.

The Platform code defines and selects the native clipboard format names, implements system clipboard reads and publication, and handles table interaction and filament mapping dialogs. The same Core target is linked by the GUI and the headless tests.

## Publishing and reading

The copy command captures the selected data at the time of the copy. Geometry snapshots share immutable triangle meshes. Closing or changing the source project does not change the copied selection while its process is still serving the clipboard. Cloning an object uses a temporary snapshot and leaves the clipboard alone.

OrcaSlicer publishes a small format identifier and selection description separately from the payload. Checking the clipboard for an applicable selection reads the description only. The publishing process builds the data on the first request and caches the resulting bytes for repeated reads. For geometry, process overrides, and height ranges, the source process can paste from its snapshot while the system clipboard still advertises its offer. A recipient can reuse its last decoded snapshot in memory while the current clipboard still advertises the same offer. System clipboard managers may request the data before a person pastes it.

Windows and Linux publish through wxWidgets. On macOS, wxWidgets' `wxClipboard::SetData()` calls `AddData()`, which calls `wxDataObject::WriteToSink()` synchronously. For OrcaSlicer's custom formats, `WriteToSink()` calls `GetDataSize()` and then `GetDataHere()` before `SetData()` returns. OrcaSlicer's `ClipboardBytes::GetDataSize()` invokes the cached payload producer, so publishing through this path would serialize the selection during Copy. See the wxWidgets fork's [clipboard implementation](https://github.com/OrcaSlicer/Orca-deps-wxWidgets/blob/89844cb1f80b17a5916d5274cd88317cac3e2a3c/src/osx/carbon/clipbrd.cpp#L84-L116) and [data object implementation](https://github.com/OrcaSlicer/Orca-deps-wxWidgets/blob/89844cb1f80b17a5916d5274cd88317cac3e2a3c/src/osx/carbon/dataobj.cpp#L298-L368).

To defer serialization on macOS, OrcaSlicer writes the metadata directly to an AppKit `NSPasteboardItem` and registers an `NSPasteboardItemDataProvider` for the payload. The provider invokes the payload producer when AppKit requests that format. All three platforms use wxWidgets to read the advertised formats. On macOS, wxWidgets reads through AppKit's `dataForType:`, which requests the payload from the provider. Clipboard contents are only guaranteed while the original process remains open.

## Selection payload

The metadata contains the `ORCA_SELECTION_1` prefix, a selection kind, a UUID and the source build commit. The payload starts with the same UUID, the source filament catalog in JSON and a newline. The remaining bytes contain the `ORCASLC` signature, a version byte (`1`) and a cereal archive of the selection variant. The recipient checks the UUID and selection kind before accepting a snapshot. Table cells use a separate format.

`SelectionClipboard.cpp` defines the cereal archives and the fields that travel for each selection. The recipient checks the build commit before requesting a remote payload and prompts the user to copy again when the commit is different or unavailable. It uses native scalar representations, variant order and the print configuration's option ordinals. The reader resolves each ordinal against the local definitions and reads the option in its native type, preserving empty vectors and nullable values.

The archive stores each mesh on first use. Later volumes can reuse its index across the entire selection. A painted modifier refers to a volume index within its own object. After creating all volumes with fresh IDs, the reader resolves the host and checks that it is a model part sharing the modifier's mesh. This also handles modifiers that precede their hosts. Process-local IDs, the original part source ID and undo history stay in the source process. Embedded editing assets travel with the selection.

The complete payload is limited to 256 MiB. The reader checks lengths against the remaining input before allocating strings and vectors. It applies a cumulative 512 MiB budget to estimated storage for containers, model records and hull vertices. This budget does not measure total process memory. The reader also checks mesh indices, painting trees, transformations and object references, and rejects incomplete records or trailing bytes before applying the selection.

## Applying a selection

An object paste preserves relative positions within the copied group and looks for space on the current plate. If no space fits, OrcaSlicer offsets the pasted group for manual placement. A part paste requires a selection that belongs to a single FFF instance and adds the parts to that instance's object. Process overrides and height ranges use the same application paths inside and between instances. When copied settings are applied, a target's extruder override is preserved. Height ranges with identical endpoints retain the target configuration. When pasting process settings into a range, an explicit source layer height replaces its height. Otherwise the range retains its own height. Pasting unchanged settings or ranges leaves undo history alone.

Both the in-memory snapshot and the encoded payload carry the source filament assignments. A local paste keeps the original slot numbers when the source and target slot lists match in the same order. For a paste from another process, or when the local slot list has changed, OrcaSlicer maps the referenced slots on a separate copy. When a local reference has no unique match, it keeps its original slot if that slot still exists and is eligible. Pasting parts only requires slots used by the parts themselves.

Mixed filament matches use the mapped physical components and compare either the fixed ratios or the gradient settings. If OrcaSlicer cannot find a unique match, it asks the recipient to choose from eligible target slots. It reports an error if the copied slot is unavailable or no eligible target slots exist. Canceling leaves the target project unchanged. A paste that changes the project creates one project undo step.

The parameter table uses the setting key as the column identifier. Its clipboard accepts a single source cell and one or more editable target cells in that column. Even within one process, the table reads the cell value from the system clipboard. Pasting skips cells that already contain the same value and preserves numeric precision. Text controls in the table continue to handle their own clipboard shortcuts.
