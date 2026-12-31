# Multi-extruder and multi-AMS device control

`DeviceManager`/`MachineObject` model the toolheads, AMS units, and filament slots of a connected
printer and drive the device-control UI from that model. The model represents the counts as
device-reported runtime values rather than compile-time caps, so a printer with an arbitrary number
of toolheads, several AMS units, and a non-uniform number of slots per unit is handled by the same
code paths. The model reads one format, OPCP, whatever the printer is; the printer agent is
responsible for translating its printer's state into it. The agent boundary is described in
[printer-agent.md](printer-agent.md), and this document describes what the model reads and how it
holds it.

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

The dialect is OPCP, in which every agent reports and which is all that `DeviceManager` and
`MachineObject` read ([Message and command flow](printer-agent.md#message-and-command-flow)). An
agent whose printer speaks something else is expected to translate into it; the agent is not free
to invent a new shape. There is one representation for extruders and one for AMS/slots.

### Extruders

The extruders arrive as `print.device.extruder`, OPCP's
[tool status](../OPCP/opcp/04-status-reporting.md#tool-status), and are parsed by
`ExtderSystemParser::ParseOpcp` (`DevExtruderSystem.cpp`). It has a packed `state` integer and an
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
  filam_bak   empty or absent
  info        bit 1 has filament, bit 3 nozzle present
  temp        bits 0..15 current temperature, bits 16..31 target temperature
  spre        slot_id bits 0..7, ams_id bits 8..15 (previous)
  snow        same packing (current)
  star        same packing (target)
  hnow        current nozzle id
```

The parser checks the whole block before it changes anything: a count of 1–15, `info[]` holding ids 0 to
n − 1 in order, the packed fields as integers, `filam_bak` empty or absent, and the current, target and
loading tools below the count. A block that fails is ignored. The block's `device.nozzle` sibling lists
every nozzle the Printer knows, spares in a rack included, under ids 0 to 63 that say nothing about
where a nozzle is, and each tool's `hnow` names the one mounted on it
([Nozzle status](../OPCP/opcp/04-status-reporting.md#nozzle-status)). The model numbers a mounted nozzle
by its tool instead, so each tool takes its own number as its nozzle id and keeps the reported one aside, and
`DevNozzleSystemParser::ParseOpcp` keeps the checked list by OPCP id. On every report
`DevNozzleSystemParser::MountOpcp` files the nozzle each tool names as that tool's nozzle, n on tool n,
so the per-tool nozzle display, the nozzle sync and the pre-print diameter check work as for any
printer, and a swap that only moves nozzles shows from `device.extruder` alone. A tool without a nozzle
(bit 3 of `info` clear), or whose `hnow` names no listed nozzle, shows its nozzle as unknown. The
nozzles that no tool names are the spares. A list that fails its checks is ignored, and the tools keep
reading the one before it. A full report that withdraws either block resets the tools to one, or forgets
the nozzles; so does a reconnect.

On a printer with a nozzle rack, the manifest's `topology` describes the racks
(`DevNozzleSystemParser::ParseOpcpRackTopology`) and `device.nozzle.racks[]` says which nozzle is in each
position. `MountOpcp` files those nozzles by rack and position; an occupied position whose nozzle the
printer has not identified shows as unknown.

The flat fields `nozzle_temper` / `nozzle_target_temper` are tool 0's temperatures.
`ExtderSystemParser::ParseOpcpFlatTemps` copies them after the block, because they carry decimals and
the block has whole degrees, and leaves the block's slots and loading state alone. In a report without
the block they are all that describes the one tool.

A toolhead's id is its tool number, 0 being `MAIN_EXTRUDER_ID` and 1 `DEPUTY_EXTRUDER_ID`. A printer
preset numbers its extruders on its own, and only a two-tool preset can order them apart from the tools:
`MachineObject::get_preset_extruder_index()` resolves a tool through the preset's
`physical_extruder_map`. For a mounted nozzle, `DevNozzle::GetExtruderId()` is the tool and
`DevNozzle::GetLogicExtruderId()` the preset's extruder; a nozzle in the rack counts as tool 0's.

### AMS units and slots

AMS units arrive as `print.ams.ams[]` and are parsed by `DevFilaSystemParser::ParseOpcp`. A report has no
unit type and no masks: a unit or tray listed in status is present, and what the unit is comes from the
`material_units[]` of the manifest's `topology`, linked by `ams_id`
([Units](../OPCP/opcp/06-filament.md#units)). Its bound extruders are its `feeds` and `lane_feeds`, with
`DevAms::GetLaneTools()` giving the tools of one lane, its name is the entry's `unit_name` or `model`, and
a tray beyond its `lane_count` is ignored. A unit the topology does not describe yet is listed bound to no
extruder until a manifest describes it.

`DevAmsType` (`DevDefs.h`) enumerates the unit kinds, which come from the entry's `model`:

```text
AMS 2 Pro     N3F
AMS HT        N3S
AMS Lite      AMS_LITE
AMS-3H        ZMULTI_A
AMS-3P        ZMULTI_B
anything else AMS
```

`EXT_SPOOL` is the kind of a spool holder, which is not a unit.

A switch-bound unit names both extruders in its `feeds`, so its binding set is `{0, 1}`. The extruder id
of a unit that is bound to several is the one it is routed to now, when status names it (`tool_now`), and
the lowest otherwise. The switch itself, its calibration and its routes are read from
`device.filament_switches[]` by `DevFilaSwitch::ParseFilamentSwitches`.

Each unit owns a map of `DevAmsTray` keyed by the tray id from the payload. `DevAms::GetSlotCount()` gives
the slots to draw:

- `N3S` has one slot;
- `AMS`, `AMS_LITE` and `N3F` have four while a Bambu printer preset is selected;
- every other unit has as many as trays were reported, and one when none was.

Tray ids are unique within a unit and need not be contiguous: a unit that lists only trays 0, 2 and 5
keeps those ids everywhere.

### External spool slots

External/manual spools are virtual trays in `MachineObject::vt_slot`, separate from the trays owned
by `DevFilaSystem`. Their stable id is `vt_id = VIRTUAL_TRAY_MAIN_ID - extruder_id`: 255 for
extruder 0, 254 for extruder 1, then 253, 252, and so on. The index in `vt_slot` is therefore
`VIRTUAL_TRAY_MAIN_ID - vt_id`, not the order in which a printer happens to report trays.

Slot topology comes from the live `DevExtderSystem` extruder count, not from external-spool telemetry.
`MachineObject::ensure_external_virtual_tray_slots()` grows `vt_slot` to one entry per extruder and
enables virtual-tray support even when the agent reports no `vir_slot`. It only adds missing entries, so
reported tray metadata is kept. It runs after the report's extruders, units and spool holders are read.
Thus agents may report external-spool metadata, but do not have to invent empty slots just to make each
toolhead's external-spool row visible.

A report's `vir_slot` replaces the holders as a whole. Entries are placed by id, omitted holders are dropped,
and missing indices are filled with placeholders, so sparse or out-of-order reports do not shift a spool onto
another toolhead. Slot 255, seeded at construction or reset, and slots grown from the live tool count are
synthetic until a report fills them.

The Bambu agent projects only the external holders its report carries. The Moonraker-family agents keep the
latest filament read in their printer state and include it in each full status report. They send one holder per
reported tool, and a holder whose spool the printer does not name has its `id` alone.

A reported external holder without material data has unknown contents. The UI shows `?`, and the holder
remains pickable and eligible for mapping and validation. A confirmed empty external holder is shown empty and
cannot be picked, mapped or validated. Synthetic placeholders are excluded from automatic mapping and
validation but remain addressable for multi-machine mapping.

The sidebar's device-filament sync list is not the full device topology: unless the selected printer
preset is a Bambu one, an external position is included only when the device reports filament data for
it (a loaded flag, preset id, or filament type). A synthetic external position stays in `vt_slot` for
the Device tab but is omitted from the sidebar list, as is a reported external position that carries no
spool data. Empty AMS slots remain in the list so tray order and sync mapping stay aligned with the AMS
units. Unless the selected printer preset is a Bambu one, a sync keeps the project's filament for such a
slot, and also for a loaded one whose spool names neither a material nor a preset
(`DevAmsTray::keeps_project_filament()`). An agent that reports no external-spool state therefore shows no
external sidebar entry; the position is still available on the Device tab.

## Mapping

Several subsystems relate AMS units, trays, and extruders. All of them name a slot by its pair, the unit's
`ams_id` and the tray's `slot_id`; where a single number is needed they use the same key for it.

### AMS id to extruder id

`DevFilaSystem::GetExtruderIdByAmsId()` resolves an AMS id to the extruder it feeds:

- an AMS unit returns its bound extruder (`DevAms::GetExtruderId()`);
- a virtual tray returns `VIRTUAL_TRAY_MAIN_ID - vt_id`.

A unit may be bound to more than one extruder, for example when a `DevFilaSwitch` feeds it. Code that
offers slots reads the binding set (`DevAms::GetBindedExtruderSet()`) or the tools of one lane
(`DevAms::GetLaneTools()`); the single id is for callers that need one tool.

### Tray index

`DevFilaSystem::GetTrayIndexMap()` maps a slot's key to its `(ams_id, slot_id)` pair and is used for
backup-slot translation, calibration addressing, and the mapping popups. A unit's slot has the key
`(ams_id << 8) | slot_id` (`opcp_slot_key`), which never collides with a spool holder's: that is the
holder's virtual tray id. The key says nothing about position, so it does not depend on how many slots
another unit has or on the order of the units.

`DevMappingUtil::ams_filament_mapping()`, the mapping popups and the sidebar sync use the same keys and
offer a lane only for the tools it reaches. A spool holder feeds tool `255 - vt_id`; automatic matching
takes it only when the printer reported it and it is not empty.

The send dialog maps by tool. With a preset that is not Bambu's and more than two tools it groups the used
filaments by their mapped extruder, resolved to the physical toolhead through `physical_extruder_map`,
and matches each group only against the lanes and the spool holder that feed that tool. The per-tool
results are then combined into the single filament-to-slot mapping the print job needs; a filament a group
cannot map stays explicitly unmapped, so a partial result is never reported as a complete mapping. With
two tools it does the same for the left and the right one, and with a single tool every filament draws
from one pool. A tool's spool holder is always offered beside its units, since a printer feeds a filament
from any slot that reaches its tool. A unit that feeds several tools is a candidate for each of them, so
the same lane can be chosen by more than one group. The matcher already permits reusing a lane within one
mapping (for an exact colour/type match, or as a fallback when no unused lane matches), so this is a valid
but suboptimal assignment rather than a lost slot. The slot picker a user opens from the dialog likewise
offers only the slots that reach the filament's tool.

Each slot in the sidebar list carries a transient `device_tray_extruder_id`, the device tool it feeds, with
every preset. `PresetBundle::get_ams_slot_extruders()` resolves it through `physical_extruder_map`, for the
filament grouping and for the left and right headings of a Bambu preset's filament picker. The association
is removed before the configs enter the slicing pipeline.

The list's keys identify the slots and set the order the sync follows; they don't say which side a slot is
on. They are those of `GetTrayIndexMap()`, with 0x10000 added for the first spool holder; on a multi-extruder
printer the sidebar then orders the spool holders by toolhead. With a Bambu preset 0x10000 is added for all
of the main extruder's slots, so the left extruder's come first, and a spool holder is keyed by its pair, so
it sorts after the units of its side.

### Virtual-slot recognition

`devPrinterUtil::IsVirtualSlot()` decides whether an id denotes a virtual tray, from the selected printer
preset. With a Bambu preset, or none, it is the fixed pair `{255, 254}`. With any other it is the
descending range `[255 - count + 1, 255]`, where `count` is the preset's extruder count. Slot
topology is grown from the live device extruder count, while this recognition range still uses the
preset count; the preset is expected to match the connected device. A mismatch can therefore make
the recognized virtual-id range disagree with `vt_slot`, and is reported by the existing count
warning rather than silently accepted.

## Device-control UI

The device-control widgets follow the same device-reported counts.

- `AMSModel` (`AMSItem.hpp`) mirrors `DevAmsType` numerically: `EXT_AMS`, `GENERIC_AMS`, `AMS_LITE`,
  `N3F_AMS`, `N3S_AMS`, `ZMULTI_A_AMS`, `ZMULTI_B_AMS`. A plain `AMS` maps to `GENERIC_AMS`.
- `use_generic_ams_layout()` routes `GENERIC_AMS` units through a variable-lane rendering that draws one
  lane per slot.
- `AMSControl` uses one unified compact flow map for every printer, tool count and vendor: every
  present AMS unit is drawn at once as an `AmsItem` card with a header naming the unit, side by
  side in a horizontally scrollable row; `AMSFocusWires` draws an orthogonal L-shaped connector
  from each source card down to the tools it feeds, with a separate horizontal track per source;
  the selected route highlights in the brand colour, an AMS unit's connector to a tool is solid in
  the loaded lane's colour while that unit feeds the tool and neutral grey otherwise, and an
  external holder's connector uses the holder's filament colour, solid while loaded and dotted
  otherwise; and `AMSFocusToolRail` shows one compact tile per tool in device display order, each
  with a large toolhead icon and tool label, the wire meeting the top of the icon. In a mixed
  layout the row shows the AMS units first and every external holder to their right, using the same
  full *Ext* filament card and filament-colour dotted or solid connector; a holder sharing its tool
  with an AMS unit still leaves the unit as the tool's aligned source. Within each group, units and
  holders are ordered by the first and then the last tool each source feeds in device display order,
  keeping shared multi-tool units beside the narrower feeders; holder cards reach the row bottom so
  wires meet their bottom edge, offset below the unit header so their material tiles sit level with
  the unit lanes. Wires feeding the same tool enter separate points on its top edge, whether they
  come from an AMS unit or an external holder. Unit and holder cards are drawn as rounded bordered
  panels; unit headers carry the AMS unit badge and external holders carry the spool badge
  (`ams_unit_badge`, `ams_single_badge`, `external_spool_badge`). The wire band grows
  with the number of source tracks, and its tracks are ordered to avoid crossings among the source
  and target intervals. When every tool has a unique single-tool source in tool display order, the
  wire band shrinks to a short gap and each tool tile is placed directly under its source card;
  otherwise the tool rail stays centered. The source row, wires and tool rail share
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
  per-lane reach and hotend target from `DevAms`/`DevTopologyUnit`, rack nozzles from `DevNozzleSystem`
  (for a direct-connected rack, one tile per dock with its diameter, flow type and mounted state), and
  external holders from `vt_slot`. Every reported holder keeps its own slot id, including extra
  holders such as the H3C's 247..255; a holder whose id names no tool feeds the printer's only tool,
  and one that cannot be tied to a tool is drawn below the tools without a wire. A printer whose
  manifest has no topology shows the same map with what its status reports, and a unit the topology
  lists that status leaves out shows as absent. The dialog draws units and connected external spool
  holders in the source row above the feeding tools below, with a rack's hotend tiles beside its
  toolhead instead of in a separate row. Units are ordered by the first and then the last tool they
  feed in device display order, matching the AMS panel, and external holders follow them. An
  external holder connects down to its tool with the same dotted (solid while loaded) wire style as
  the AMS panel. It uses the AMS panel's card language:
  rounded bordered units with the AMS badge and a humidity/dryer pill, panel-sized material tiles
  with teal selection and loaded-lane wire colour, spool-badge external holder cards, nozzle tiles
  with the position number and mounted marker, and compact vertical toolhead cards with the
  connected-lane count and the active-tool dot. Icons keep their aspect ratio and are rasterized
  supersampled and drawn through the canvas graphics context at their logical size, so zooming keeps
  them sharp. Opening the map selects the current tool's loaded lane (or the tool itself when nothing
  is loaded), and routes feeding other tools are dimmed while a tool is selected; selecting a tool
  highlights its connected routes, and a lane also emphasises sibling routes to the same tool. Wires
  use `ConnectionLines`: a lane naming a hotend ends on that hotend's tile, a lane for any hotend
  ends on its toolhead card, and wires meeting the same target enter at separate points so routes
  stay readable when several sources feed one tool. A fixed legend in the top-left corner explains
  the solid, dotted and selected wire styles and the current-tool dot; it stays in place and keeps
  its size while zooming and panning. The map reserves the legend's height at the top so it does not
  cover the cards at the default zoom. The selection summary sits in the top bar. The canvas opens at a larger
  default size and supports wheel zoom around the pointer,
  drag panning, and zoom in/out and reset view controls. Selecting a lane, tool or holder and choosing
  *Show in panel* focuses the matching unit or holder and selects that lane and target tool in the
  compact focus map.
- The status panel builds external-spool entries from `MachineObject::vt_slot`; slot synthesis keeps one
  empty entry available for each live toolhead even when the printer does not report external-spool
  state.
- The status panel uses the single or left/right nozzle presentation for one or two toolheads,
  and an indexed `ExtruderImage` and toolhead selector for three or more. It creates a nozzle
  temperature control for each toolhead; two are marked left and right, and three or more are numbered
  from `T1`.
- Nozzle-diameter sync keeps the same split: a one- or two-toolhead printer uses the card's diameter
  controls and the existing preset-variant behavior, while a printer with three or more toolheads
  writes each reported diameter into the edited printer preset's logical extruder through the
  effective `physical_extruder_map`. The listing card itself stays read-only. A missing or unusable
  reported diameter is not written.

## Constraints

- **Single dialect.** The agent translates its protocol into this JSON; the model does not learn
  vendor protocols. Extending the model with a new unit kind or field means extending the dialect.
- **Runtime counts.** The agent reports toolhead count and AMS unit/tray data. The shared model derives
  external-spool slot count from the parsed live toolhead count; nothing caps the number of toolheads or
  slots except the ranges OPCP gives their ids and the slot counts described above.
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
- **One reading for every printer.** The model reads tools, nozzles, units and slots the same way whatever
  agent or vendor a printer has. What differs between printers is in the report and the manifest, or in the
  selected printer preset: the virtual-slot range, the four-slot units and the left/right grouping of the
  sidebar list follow the preset.
- **Slot key.** Every place that names a slot by one number uses `opcp_slot_key(ams_id, slot_id)`, or the
  virtual tray id for a spool holder. A slot's position in a list is never its identity.
- **Protocol markers.** `print.cfg`, `print.fun`, `print.aux` and `print.stat` belong to Bambu's
  protocol. Only the Bambu agent reads them, and they mean nothing in an OPCP report: the tools come
  from `device.extruder` whatever markers a report carries.

## Main implementation locations

- [`DevExtruderSystem`](../../src/slic3r/GUI/DeviceCore/DevExtruderSystem.h) — toolhead model and the
  `device.extruder` parser
- [`DevFilaSystem`](../../src/slic3r/GUI/DeviceCore/DevFilaSystem.h) — AMS/tray model, the AMS parser,
  and the mapping helpers
- [`DevMapping.cpp`](../../src/slic3r/GUI/DeviceCore/DevMapping.cpp) — filament-to-device tray matching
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
- [`MoonrakerOpcp.cpp`](../../src/slic3r/Utils/MoonrakerOpcp.cpp) — producer example (units, slots, the
  topology and the `device.extruder` encoding)
