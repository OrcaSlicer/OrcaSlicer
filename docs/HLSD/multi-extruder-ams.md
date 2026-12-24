# Multi-extruder and multi-AMS device control

`DeviceManager`/`MachineObject` model the toolheads, AMS units, and filament slots of a connected
printer and drive the device-control UI from that model. The model represents the counts as
device-reported runtime values rather than compile-time caps, so a printer with an arbitrary number
of toolheads, several AMS units, and a non-uniform number of slots per unit is handled by the same
code paths. The printer agent is responsible for translating its printer's state into the shared
JSON dialect this model consumes; the agent boundary is described in
[printer-agent.md](printer-agent.md), and this document describes the dialect and the model.

## Model layout

`MachineObject` owns the device subsystems that this document covers:

- `DevExtderSystem` — the toolheads (extruders) and their per-toolhead filament/temperature state.
- `DevFilaSystem` — the AMS units (`DevAms`) and their trays (`DevAmsTray`).
- `DevNozzleSystem` — the nozzles and, on rack printers, `DevNozzleRack`.
- `DevFilaSwitch` — a filament switch that can feed several AMS units to more than one extruder.

Each subsystem exposes its own count — `DevExtderSystem::GetTotalExtderCount()`,
`DevFilaSystem::GetAmsCount()`, `DevAms::GetSlotCount()` — and the rest of the application derives
its layout from those values rather than from fixed assumptions.

## Wire dialect

The dialect is the Bambu-shaped JSON that `DeviceManager` and `MachineObject` already consume. An
agent whose printer speaks something else is expected to translate into it; the agent is not free
to invent a new shape. Two representations coexist for extruders, and one for AMS/slots.

### Extruders

The generic representation is `print.device.extruder`, parsed by
`ExtderSystemParser::ParseV2_0` (`DevExtruderSystem.cpp`). It has a packed `state` integer and an
`info` array with one object per toolhead:

```text
device.extruder.state           packed integer
  bits  0..3   total extruder count
  bits  4..7   current extruder id
  bits  8..11  target extruder id
  bits 12..14  switch state
  bits 15..18  currently loading extruder id
  bit   19     busy for loading

device.extruder.info[]          one entry per toolhead
  id          extruder id
  filam_bak   array of backup-group bits
  info        bit 1 has filament, bit 2 buffer has filament, bit 3 nozzle present
  temp        bits 0..15 current temperature, bits 16..31 target temperature
  spre        slot_id bits 0..7, ams_id bits 8..15 (previous)
  snow        same packing (current)
  star        same packing (target)
  stat        bit 0..15 AMS status, bits 16..31 RFID status
  hnow        current nozzle id
```

An OPCP Printer, one connected through the Orca agent (`MachineObject::is_opcp()`), sends this block as
OPCP's own tool status ([Tool status](../OPCP/opcp/04-status-reporting.md#tool-status)), with or without
Bambu's markers. `ExtderSystemParser::ParseOpcp` checks it before `ParseV2_0` reads it, because
`ParseV2_0` indexes it without checks and clears the pending tool selection: a count of 1–15, `info[]`
holding ids 0 to n − 1 in order, the packed fields as integers, `filam_bak` an integer array, and the
current, target and loading tools below the count. A block that fails is ignored. The block's
`device.nozzle` sibling lists every nozzle the Printer knows, spares in a rack included, under ids 0
to 63 that say nothing about where a nozzle is, and each tool's `hnow` names the one mounted on it
([Nozzle status](../OPCP/opcp/04-status-reporting.md#nozzle-status)). Bambu's nozzle id is a place
instead (`0x0n` on tool n, `0x1n` in the rack), so an OPCP id never reaches Bambu's parser: each tool
hands `ParseV2_0` its own number as `hnow` and keeps the real one aside, and
`DevNozzleSystemParser::ParseOpcp` keeps the checked list by OPCP id. On every report
`DevNozzleSystemParser::MountOpcp` files the nozzle each tool names as that tool's nozzle, n on tool
n, so the per-tool nozzle display, the nozzle sync and the pre-print diameter check work as for any
printer, and a swap that only moves nozzles shows from `device.extruder` alone. A tool without a
nozzle (bit 3 of `info` clear), or whose `hnow` names no listed nozzle, shows its nozzle as unknown.
Spares are not shown, since OPCP gives no place for them. A list that fails its checks is ignored,
and the tools keep reading the one before it. A full report that withdraws either block resets the
tools to one, or forgets the nozzles; so does a reconnect.

The legacy single/dual representation is the pair of scalar fields `nozzle_temper` /
`nozzle_target_temper`, plus the `print.ams.tray_tar` / `tray_now` tray pointer, parsed by
`ExtderSystemParser::ParseV1_0`. That parser is a fallback and only fills the main extruder when the
reported toolhead count is one. After an OPCP block, `ExtderSystemParser::ParseOpcpFlatTemps` instead
copies only tool 0's temperatures from the scalar fields, which carry decimals, and leaves the block's
slots and loading state alone.

Physical extruder ids are fixed (`MAIN_EXTRUDER_ID = 0`, `DEPUTY_EXTRUDER_ID = 1`). Bambu printers
present the two toolheads as a left/right pair and invert the physical-to-logical mapping; generic
printers use the toolhead id itself as the logical id. `DevNozzle::GetLogicExtruderId()` /
`GetExtruderId()` centralise that distinction.

### AMS units and slots

AMS units arrive as `print.ams.ams[]` and are parsed by `DevFilaSystemParser::ParseV1_0`, an OPCP
Printer's by `DevFilaSystemParser::ParseOpcp`. Each Bambu unit carries an `id` and an `info` bitfield:

```text
info bits  0..3    type: 0 dummy, 1 AMS, 2 AMS-Lite, 3 N3F, 4 N3S, 5 AMS-Lite-mixed (N9)
info bits  8..11   bound extruder id (0xE marks a switch-bound unit)
info bits 24..27   switch inlet when the unit is switch-bound
```

`DevAmsType` (`DevDefs.h`) enumerates the resulting unit kinds: `EXT_SPOOL`, `AMS`, `AMS_LITE`,
`N3F`, `N3S`, and the `AMS_LITE_MIXED` N9 variant. `AMS_LITE_MIXED` reports itself as `AMS_LITE` to
generic callers; code that needs the distinction uses `IsAmsLiteMixed()`.

An OPCP Printer sends no `info` and no masks: a unit or tray listed in status is present, and what the
unit is comes from the `material_units[]` of the manifest's `topology`, linked by `ams_id`
([Units](../OPCP/opcp/06-filament.md#units)). Its bound extruders are its `feeds` and `lane_feeds`, with
`DevAms::GetLaneTools()` giving the tools of one lane, its name is the entry's `unit_name` or `model`, and
a tray beyond its `lane_count` is ignored. A unit the topology does not describe yet is listed bound to no
extruder until a manifest describes it.

A unit whose bound-extruder nibble is `0xE` is switch-bound: it is kept only when a `DevFilaSwitch`
is installed, in which case its extruder id is pinned to the main extruder and its binding set
becomes `{0, 1}`; otherwise the unit is dropped from the AMS list.

Each unit owns a map of `DevAmsTray` keyed by the tray id from the payload. The slot count is a
property of the unit kind and the reported trays:

- `AMS`, `AMS_LITE`, and `N3F` report four slots on Bambu printers, matching the firmware contract;
- `N3S` reports one slot;
- `EXT_SPOOL` and any non-Bambu unit report the number of trays actually present.

The tray ids are the payload's slot indices; they are expected to be unique, 0-based, and contiguous
within a unit, because the generic tray-index mapping below is cumulative.

### External spool slots

External/manual spools are virtual trays in `MachineObject::vt_slot`, separate from the trays owned
by `DevFilaSystem`. Their stable id is `vt_id = VIRTUAL_TRAY_MAIN_ID - extruder_id`: 255 for
extruder 0, 254 for extruder 1, then 253, 252, and so on. The index in `vt_slot` is therefore
`VIRTUAL_TRAY_MAIN_ID - vt_id`, not the order in which a printer happens to report trays.

For non-Bambu printers, slot topology comes from the live `DevExtderSystem` extruder count, not from
external-spool telemetry. `MachineObject::ensure_external_virtual_tray_slots()` grows `vt_slot` to
one entry per extruder and enables virtual-tray support even when the agent reports no `vir_slot`,
`vt_tray`, or external-spool data. It only adds missing entries, so reported tray metadata is kept.
The shared ensure runs after push-status parsing has updated the extruder count and after the generic
AMS/agent-filament parsers. Thus agents may report external-spool metadata, but do not have to invent
empty slots just to make each toolhead's external-spool row visible.

When a payload does report virtual trays, `vir_slot` entries are placed by their id and missing
indices are filled with placeholders. Generic agent `external` entries are likewise placed by
extruder id, so sparse or out-of-order reports do not shift a spool onto another toolhead. An empty
placeholder represents the slot's existence, not a claim that the printer reported a loaded spool.
The slot 255 seeded when a machine is constructed or reset, and every slot grown from the extruder
topology, is such a synthetic placeholder until a report fills it. Bambu keeps its fixed 255/254
virtual-tray pair; the Bambu agent projects only the external holders its report carries, so it does
not synthesize a holder for an unreported tool. An agent whose full snapshots also carry external
holders (such as Moonraker's telemetry push) keeps its latest external-slot report in the snapshot so
a reported unknown or empty holder is not cleared to a placeholder by the next push.

An external spool holder is identified by its id and by what the printer reports about its contents.
A holder with no material data is an unknown external slot: the UI shows `?` and the slot stays
pickable and a mapping and validation candidate for every printer agent. An external slot the printer
confirms empty is an empty slot: the UI shows it empty, it is not pickable, and automatic mapping and
mapping validation exclude it. Automatic mapping and mapping validation also exclude a synthetic
placeholder, so an unreported main slot is not accepted until the printer reports it; placeholders
remain addressable for multi-machine mapping.

The sidebar's device-filament sync list is not the full device topology: a non-Bambu external
position is included only when the device reports filament data for it (a loaded flag, preset id, or
filament type). A synthetic external position stays in `vt_slot` for the Device tab but is omitted
from the sidebar list, as is a reported external position that carries no spool data. Empty AMS
placeholders remain in the list so tray order and sync mapping stay aligned with the AMS units.
An agent that reports no external-spool state therefore shows no external sidebar entry; the
position is still available on the Device tab.

## Mapping

Several subsystems relate AMS units, trays, and extruders, and more than one place derives a tray
index. Bambu mapping computes `ams_id * 4 + slot_id` for its fixed-width units; generic mapping in
`DevFilaSystem` and the sidebar matcher uses the count of lanes in preceding units plus the slot id.
The two agree for Bambu units and differ for a non-Bambu unit whose slot count is not four.

### AMS id to extruder id

`DevFilaSystem::GetExtruderIdByAmsId()` resolves an AMS id to the extruder it feeds:

- an AMS unit returns its bound extruder (`DevAms::GetExtruderId()`);
- a virtual tray returns `VIRTUAL_TRAY_MAIN_ID - vt_id`;
- Bambu's virtual AMS ids map to the main/deputy extruder.

A unit may be bound to more than one extruder when a `DevFilaSwitch` feeds it; the binding set
(`DevAms::m_binded_extruder_set`) and switch inlet are read by switch-aware code while the
single-extruder id stays pinned for legacy callers.

### Tray index

`DevFilaSystem::GetTrayIndexMap()` maps a global tray index to an `(ams_id, slot_id)` pair and is
used for backup-slot translation, calibration addressing, and the mapping popups.

- Bambu AMS: `ams_id * 4 + slot_id`; N3S: the AMS id; AMS-Lite-mixed (N9): `24 + slot_id`.
- OPCP: the pair, `(ams_id << 8) | slot_id` (`opcp_slot_key`), which never collides with a spool holder's
  id; the mapping, the popup and the sidebar sync key OPCP slots the same way, and offer a lane only for
  the tools it reaches.
- Generic (non-Bambu): a running lane index — the count of trays in preceding units plus the slot
  id. This depends on each unit's tray ids being 0-based and contiguous.

The sidebar sync matcher uses the same identities. Bambu retains its fixed left/right AMS and
external-spool choices. For a generic printer, a full sync considers AMS units according to their
bound extruder ids and considers every external slot by `255 - vt_id`; a split left/right request
still restricts itself to the corresponding legacy extruders 0 and 1. The send dialog maps a generic
printer one extruder at a time instead: it groups the used filaments by their mapped extruder,
resolved to the physical toolhead through `physical_extruder_map`, and each group is matched only
against the AMS units bound to that extruder and that extruder's external spool. As in the split
left/right request, an extruder that already offers AMS filament in the mapping does not also offer
its external spool. The per-extruder results are then combined into the single filament-to-slot
mapping the print job needs; a filament a group cannot map stays explicitly unmapped, so a partial
result is never reported as a complete mapping. A switch-bound AMS unit feeds several extruders, so
it is a candidate in each of their groups and the same lane can be chosen by more than one group.
The matcher already permits reusing a lane within one mapping (for an exact colour/type match, or as
a fallback when no unused lane matches), so this is a valid but suboptimal assignment rather than a
lost slot. Generic AMS lanes use the cumulative tray index above, while their `ams_id`/`slot_id`
pair remains the address used to update
the matching sidebar entry. The runtime filament-list configs also carry a transient device-extruder
association so generic entries are grouped under the correct toolhead after sync; that association
is removed before the configs enter the slicing pipeline. Bambu keeps the existing key-based
left/right grouping.

### Virtual-slot recognition

`devPrinterUtil::IsVirtualSlot()` decides whether an id denotes a virtual tray. On Bambu printers it
is the fixed pair `{255, 254}`. On generic printers it is the descending range
`[255 - count + 1, 255]`, where `count` is the selected printer preset's extruder count. Slot
topology is grown from the live device extruder count, while this recognition range still uses the
preset count; the preset is expected to match the connected device. A mismatch can therefore make
the recognized virtual-id range disagree with `vt_slot`, and is reported by the existing count
warning rather than silently accepted.

## Device-control UI

The device-control widgets follow the same device-reported counts.

- `AMSModel` (`AMSItem.hpp`) mirrors `DevAmsType` numerically: `EXT_AMS`, `GENERIC_AMS`, `AMS_LITE`,
  `N3F_AMS`, `N3S_AMS`. A plain `AMS` maps to `GENERIC_AMS`.
- On non-Bambu printers `use_generic_ams_layout()` routes `GENERIC_AMS` units through a variable-lane
  rendering that draws one lane per reported tray; Bambu keeps its fixed four-slot rendering.
- `AMSControl` uses one unified compact flow map for every printer, tool count and vendor: every
  present AMS unit is drawn at once as an `AmsItem` card with a header naming the unit, side by
  side in a horizontally scrollable row; `AMSFocusWires` draws an orthogonal L-shaped connector
  from each source card down to the tools it feeds, with a separate horizontal track per source;
  the selected route highlights in the brand colour, an AMS unit's connector to a tool is solid in
  the loaded lane's colour while that unit feeds the tool and neutral grey otherwise, and an
  external holder's connector uses the holder's filament colour, solid while loaded and dotted
  otherwise; and `AMSFocusToolRail` shows one compact tile per tool in device display order, each
  with a large toolhead icon and tool label, the wire meeting the top of the icon. In a mixed
  layout the row shows every external holder beside the AMS units, using the same full *Ext*
  filament card and filament-colour dotted or solid connector; a holder sharing its tool with an
  AMS unit sits left of that unit, while the unit stays the tool's aligned source. Units and
  holders are ordered by the first and then the last tool each source feeds in
  device display order, keeping shared multi-tool units beside the narrower feeders and avoiding
  crossed connectors; holder cards reach the row bottom so wires meet their bottom edge, offset
  below the unit header so their material tiles sit level with the unit lanes. An external holder
  sharing a tool with an AMS unit routes down beside the toolhead and enters its left side, while
  the unit keeps the top entry, so the two connectors never overlap; other wires feeding the same
  tool enter separate points on its top edge. Unit and holder cards are drawn as rounded bordered
  panels; unit headers carry the AMS unit badge and external holders carry the spool badge
  (`ams_unit_badge`, `ams_single_badge`, `external_spool_badge`). The wire band grows
  with the number of source tracks, and its tracks are ordered to avoid crossings among the source
  and target intervals. When every tool has a unique single-tool source and every wire drops
  straight, the wire band shrinks to a short gap and each tool tile is placed directly under its
  source card; otherwise the tool rail stays centered. The source row, wires and tool rail share
  one fixed-width horizontally scrollable map with a visible scrollbar, so sources stay aligned
  with the single-row tool rail and a wire touches both ends at every scroll position. Extra units,
  holders and toolheads scroll sideways instead of shrinking their cards. When a printer has no AMS
  unit, the same row shows all its external
  holders, each centered over its tool. There are no per-tool pages, copied shared boxes,
  focused-unit switching or tool-switch buttons above the panel.
- `AMSinfo` carries the unit's `lane_count`, per-lane reach (`lane_tools`, from `DevAms::GetLaneTools`
  or the manifest's `lane_feeds`/`feeds`), per-lane nozzle target (`lane_nozzles`, mirroring
  `MachineTopology::MaterialUnit::lane_nozzles`; from the manifest/`DevTopologyUnit` or, for a rack
  AMS, the nozzle bound to each lane by `DevNozzleSystem::GetBindAmsSlot` and the dock `addr_id`),
  `routed_tool`, `display_name` and whether the unit dries. A rack AMS uses the compact map too, its
  lanes tag the hotend they feed (`H1`, …) and its humidity/dryer chip opens `AMSDryCtrWin`; there is
  no separate H3C Filament view. Each unit and external
  holder is drawn once; every lane of every unit shows its material and reach state, and a shared
  unit's lane group fans its wire out to the tools it reaches. Selecting a lane sets the target tool
  when it reaches one tool, and a multi-tool lane keeps the selected target; clicking a tool tile
  focuses the lane currently loaded in that tool when one is loaded, otherwise the first source
  feeding it (or the external holder), and selects that lane. The tool rail
  marks the active tool with a small dot and highlights the target tool. An OPCP load names that
  target explicitly in `extruder_id`, while an unload resolves the tool holding the lane. External
  holder cards select their holder on click and open the spool editor from their edit icon. When a
  tool changes its loaded source, the previous source's road is cleared so only the source
  currently feeding the tool stays highlighted.
- A **Topology** button in the AMS options row opens `AMSTopologyDialog` for every connected
  printer. `build_ams_topology` in `AMSTopology.cpp` builds its read-only snapshot from the shared
  device model: tools from `DevExtderSystem`, units from the manifest topology plus `GetAmsList()`,
  per-lane reach from `DevAms`/`DevTopologyUnit`, rack nozzles from `DevNozzleSystem` (for a
  direct-connected rack, one tile per dock with its diameter, flow type and mounted state), and
  external holders from `vt_slot`. Every reported
  holder keeps its own slot id, including extra holders such as the H3C's 247..255; a holder whose id
  names no tool feeds the printer's only tool, and one that cannot be tied to a tool is drawn below
  the tools without a wire. OPCP supplies
  the extra lane and switch fields; Bambu and generic agents show the same map with what they report,
  including absent topology units and unconfigured lanes. The dialog draws units above feeding tools
  below, rack nozzles under the tools, and each external spool holder beside its tool with a dotted
  (solid while loaded) connector and arrowhead into it, using the AMS panel's card language: rounded
  bordered units with the AMS badge and a humidity/dryer pill, panel-sized material tiles with teal
  selection and loaded-lane wire colour, spool-badge external holder cards, nozzle tiles with the
  position number and mounted marker, and compact toolhead icon/label cells with the active-tool dot.
  Icons are rasterized supersampled and drawn through the canvas graphics context
  at their logical size, so zooming keeps them sharp. Opening the map selects the current tool's
  loaded lane (or the tool itself when nothing is loaded), and routes feeding other tools are dimmed
  while a tool is selected. Each source group gets its own horizontal
  wiring track and wires meeting the same tool enter at separate points, so routes stay readable
  when several sources feed one tool. The canvas opens at a larger default size and supports wheel
  zoom around the pointer, drag panning, and zoom in/out and reset view controls. Selecting a lane,
  tool or holder and choosing *Show in panel* focuses the matching unit or holder and selects that
  lane and target tool in the compact focus map.
- The status panel builds external-spool entries from `MachineObject::vt_slot`; generic slot
  synthesis keeps one empty entry available for each live toolhead even when the printer does not
  report external-spool state.
- The status panel uses the single or left/right nozzle presentation for one or two toolheads,
  and an indexed `ExtruderImage` and toolhead selector for three or more. Nozzle temperature
  controls are created on demand for generic printers and printers with more than two toolheads.
- Nozzle-diameter sync keeps the same split: a one- or two-toolhead printer uses the card's diameter
  controls and the existing preset-variant behavior, while a printer with three or more toolheads
  writes each reported diameter into the edited printer preset's logical extruder through the
  effective `physical_extruder_map`. The listing card itself stays read-only. A missing or unusable
  reported diameter is not written.

## Constraints

- **Single dialect.** The agent translates its protocol into this JSON; the model does not learn
  vendor protocols. Extending the model with a new unit kind or field means extending the dialect.
- **Runtime counts.** The agent reports toolhead count and AMS unit/tray data. The shared model derives
  generic external-spool slot count from the parsed live toolhead count; nothing caps the number of
  toolheads or generic slots except the id range and the Bambu contract described above.
- **Extruder dialect invariants.** `device.extruder.state`'s count field must equal the length of
  `info[]`, and `info[]` must be ordered by extruder id with `id` equal to the array index: the
  parser places toolheads by array position while `GetExtderById()` indexes by id.
- **One filament road per toolhead.** Each toolhead renders a single AMS filament road rather than an
  independent per-toolhead road state. A generic scaffold that allowed the latter was removed as
  unused; the one-extruder-per-toolhead road is the intended model.
- **Preset/device agreement.** The generic layout and virtual-slot range derive their count from the
  selected printer preset. A printer preset must therefore declare the same number of
  `nozzle_diameter` entries as the device has toolheads. A mismatch is surfaced only as a log warning
  (`StatusPanel::check_extruder_count_mismatch()`), deliberately log-only, because the sidebar and
  extruder logic would otherwise silently disagree.
- **Bambu compatibility.** The two-tool left/right presentation is shared across vendors.
  Bambu protocol details, including fixed 4-slot units, fixed virtual ids and physical/logical
  inversion, remain separate from generic paths.
- **Tray-index invariant.** The generic tray-index map is cumulative, so payload tray ids must be
  unique, 0-based, and contiguous per unit. A malformed id is a producer error.
- **Protocol markers.** The dialect has no neutral equivalent for some Bambu state, so agents that
  lack it send empty `print.cfg`, `print.fun`, `print.aux`, and `print.stat`. Their presence selects
  the new-protocol parse path; they are compatibility markers, not feature switches. An OPCP connection
  never takes that path: its tools come from `device.extruder` whatever markers a report carries.

## Main implementation locations

- [`DevExtruderSystem`](../../src/slic3r/GUI/DeviceCore/DevExtruderSystem.h) — toolhead model and the
  `device.extruder` parser
- [`DevFilaSystem`](../../src/slic3r/GUI/DeviceCore/DevFilaSystem.h) — AMS/tray model, the AMS parser,
  and the mapping helpers
- [`DevMapping.cpp`](../../src/slic3r/GUI/DeviceCore/DevMapping.cpp) — filament-to-device tray matching
  for Bambu and generic external/AMS slots
- [`PresetBundle.cpp`](../../src/libslic3r/PresetBundle.cpp) — per-extruder grouping of the transient
  device filament list
- [`DevDefs.h`](../../src/slic3r/GUI/DeviceCore/DevDefs.h) — `DevAmsType`, extruder ids, and virtual
  tray ids
- [`DeviceManager.cpp`](../../src/slic3r/GUI/DeviceManager.cpp) — message dispatch, `vir_slot`
  parsing, external-slot topology, and device state assembly
- [`AMSControl.cpp`](../../src/slic3r/GUI/Widgets/AMSControl.cpp) — the unified compact flow map,
  target-tool selection and the per-unit lane layout and wiring
- [`AMSItem.hpp`](../../src/slic3r/GUI/Widgets/AMSItem.hpp) — `AMSModel`, `AMSinfo` topology reach
  and the variable-lane AMS rendering
- [`AMSFocusMap.cpp`](../../src/slic3r/GUI/Widgets/AMSFocusMap.cpp) — the tool rail and wire band
  of the main panel
- [`AMSTopology.cpp`](../../src/slic3r/GUI/Widgets/AMSTopology.cpp) — the shared-model topology
  snapshot used by the dialog
- [`AMSTopologyDialog.cpp`](../../src/slic3r/GUI/Widgets/AMSTopologyDialog.cpp) — the Topology
  overview pop-up and its selection sync
- [`StatusPanel.cpp`](../../src/slic3r/GUI/StatusPanel.cpp) — `ExtruderImage`, the toolhead selector,
  and per-toolhead temperature controls
- [`MoonrakerPrinterAgent.cpp`](../../src/slic3r/Utils/MoonrakerPrinterAgent.cpp) — producer example
  (AMS payload and the `device.extruder` encoding)
